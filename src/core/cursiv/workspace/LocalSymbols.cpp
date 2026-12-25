#include "cursiv/workspace/LocalSymbols.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

std::string_view LocalSymbols::Builder::keepParts(
    std::span<const std::string_view> parts) {
  if (_texts.empty()) {
    _texts.push_back(std::make_unique<detail::BlockArena>());
    _last = {};
  }
  return detail::keepJoined(*_texts.back(), parts, &_last);
}

void LocalSymbols::Builder::append(Builder&& next) {
  if (!_open.entries.empty()) _parts.push_back(std::exchange(_open, {}));
  for (auto& part : next._parts) _parts.push_back(std::move(part));
  if (!next._open.entries.empty()) _parts.push_back(std::move(next._open));
  for (auto& texts : next._texts) _texts.push_back(std::move(texts));
  _last = {};
  next = {};
}

LocalSymbols LocalSymbols::Builder::build() {
  if (!_open.entries.empty()) _parts.push_back(std::move(_open));
  LocalSymbols table;
  table.index(std::move(_parts));
  table._texts = std::move(_texts);
  *this = {};
  return table;
}

void LocalSymbols::index(std::vector<Part> parts) {
  std::size_t count = 0, runs = 0;
  for (const Part& part : parts) {
    count += part.entries.size();
    runs += part.runs.size();
  }
  if (count == 0) return;
  if (count > (std::size_t{1} << 31u) || count > _chains.max_size() / 2)
    throw std::length_error("cursiv: too many local symbols in one document");

  std::vector<Run*> first(detail::table_size(runs));
  // The slots of `first` in use, the document's last scope first.
  std::vector<std::uint32_t> used(runs);
  std::size_t scopes = 0;
  for (auto& part : parts | std::views::reverse) {
    auto* end = part.entries.data() + part.entries.size();
    for (auto& run : part.runs | std::views::reverse) {
      if (!run.count) continue;
      end -= run.count;
      run.from = end;
      std::size_t at = mix(run.container) & (first.size() - 1);
      while (first[at] && first[at]->container != run.container)
        at = (at + 1) & (first.size() - 1);
      run.next = std::exchange(first[at], &run);
      used[scopes] = static_cast<std::uint32_t>(at);
      scopes += run.next == nullptr;
    }
  }

  _groups.assign(first.size(), {});
  _entries.reserve(count);
  _chains.assign(count * 2, kNone);
  _next.resize(count);
  _shortcuts = std::make_unique<Shortcuts>();
  while (scopes-- != 0) {
    const auto* start = first[used[scopes]];
    Group& scope = _groups[used[scopes]];
    scope.container = start->container;
    scope.begin = static_cast<std::uint32_t>(_entries.size());
    for (const auto* run = start; run; run = run->next) {
      scope.count += run->count;
      _entries.insert(_entries.end(), run->from, run->from + run->count);
    }
    _shortcuts->types |= typeBit(scope.container);
    if (ast_cast<Document>(scope.container->parent))
      _shortcuts->root = &scope;
    else
      _shortcuts->lastNested =
          std::max(_shortcuts->lastNested, scope.container->cstNodeId);
    // Prepend backwards so the first declaration wins, even on collisions.
    for (auto i = scope.begin + scope.count; i-- > scope.begin;) {
      auto& head = scope.chain(_chains, foldedHash(_entries[i].name));
      _next[i] = std::exchange(head, i);
    }
  }
}

const AstNode* LocalSymbols::shortcut(const AstNode* node,
                                      const AstNode* document) const {
  const auto* tree = ast_cast<Document>(document);
  if (!tree) return node;
  auto& cache = *_shortcuts;
  std::call_once(cache.once, [&] {
    try {
      // Read postorder backwards. Record a shortcut only when a descendant
      // reaches it from at least one stride below.
      struct Step {
        const AstNode* node;
        const AstNode* holder;
      };
      std::vector<Step> path;
      const auto nodes = tree->parseResult.nodes();
      for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
        const auto* current = *it;
        while (!path.empty() && path.back().node != current->parent)
          path.pop_back();
        if (path.empty() && current->parent && current->parent != document)
          return;
        const auto depth = path.size();
        if (depth && depth % kStride == 0) {
          const auto& above = path[depth - kStride];
          cache.holders.try_emplace(above.node, above.holder);
        }
        const auto* parent = path.empty() ? nullptr : path.back().holder;
        path.push_back({current, group(current) ? current : parent});
      }
      cache.top = document;
    } catch (const std::bad_alloc&) {
      // An incomplete map stays unused. The walk follows parent links.
      cache.holders.clear();
    }
  });
  if (cache.top != document) return node;
  const auto found = cache.holders.find(node);
  return found == cache.holders.end() ? node : found->second;
}

void LocalSymbols::visitHomonyms(
    const AstNode* container, const CancellationToken& token,
    FunctionRef<void(std::span<const AstNodeDescription* const>)> visit) const {
  const auto* scope = group(container);
  if (!scope) return;
  std::vector<const AstNodeDescription*> chain;
  for (std::uint32_t at = 0; at != scope->count; ++at) {
    if ((at & 0x3ff) == 0) throwIfCancelled(token);
    const auto head = scope->begin + at;
    if (_next[head] == kNone ||
        scope->chain(_chains, foldedHash(_entries[head].name)) != head)
      continue;
    chain.clear();
    for (auto i = head; i != kNone; i = _next[i]) chain.push_back(&_entries[i]);
    std::ranges::sort(chain, {},
                      [](const auto* e) { return std::pair(e->name, e); });
    for (auto from = chain.begin(); from != chain.end();) {
      const auto end = std::find_if(from, chain.end(), [&](const auto* e) {
        return e->name != (*from)->name;
      });
      if (end - from > 1) {
        throwIfCancelled(token);
        visit({from, end});
      }
      from = end;
    }
  }
}

std::span<const AstNodeDescription> LocalSymbols::forContainer(
    const AstNode* container) const noexcept {
  const Group* g = group(container);
  return g == nullptr ? std::span<const AstNodeDescription>{}
                      : std::span<const AstNodeDescription>(
                            _entries.data() + g->begin, g->count);
}

}  // namespace cursiv
