#include "cursiv/workspace/LocalSymbols.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

void LocalSymbols::Builder::add(const AstNode* container,
                                AstNodeDescription description) {
  assert(container != nullptr && "a local symbol needs a container");
  if (_open.runs.empty() || _open.runs.back().container != container)
    _open.runs.push_back(
        {container, static_cast<std::uint32_t>(_open.entries.size())});
  _open.entries.push_back(std::move(description));
}

std::string_view LocalSymbols::Builder::keepParts(
    std::span<const std::string_view> parts) {
  if (_texts.empty()) _texts.push_back(std::make_unique<detail::BlockArena>());
  return detail::keepJoined(*_texts.back(), parts, &_last);
}

void LocalSymbols::Builder::append(Builder&& next) {
  if (!_open.entries.empty()) _parts.push_back(std::exchange(_open, {}));
  for (auto& part : next._parts) _parts.push_back(std::move(part));
  if (!next._open.entries.empty()) _parts.push_back(std::move(next._open));
  for (auto& texts : next._texts) _texts.push_back(std::move(texts));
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
  std::size_t count = 0;
  for (const Part& part : parts) count += part.entries.size();
  if (count == 0) return;
  if (count > (std::size_t{1} << 31u) || count > _names.max_size())
    throw std::length_error("cursiv: too many local symbols in one document");

  {
    // Every run in order, each linked to the next run of its container.
    struct Span {
      const AstNode* container;
      const AstNodeDescription* from;
      std::uint32_t size;
      std::uint32_t next;
    };
    std::vector<Span> runs;
    for (const Part& part : parts)
      for (std::size_t i = 0; i < part.runs.size(); ++i) {
        const std::size_t end = i + 1 < part.runs.size()
                                    ? part.runs[i + 1].begin
                                    : part.entries.size();
        runs.push_back(
            {part.runs[i].container, part.entries.data() + part.runs[i].begin,
             static_cast<std::uint32_t>(end - part.runs[i].begin), kNone});
      }
    std::vector<std::uint32_t> first(detail::table_size(runs.size()), kNone);
    std::size_t scopes = 0;
    for (auto i = static_cast<std::uint32_t>(runs.size()); i-- > 0;) {
      auto& run = runs[i];
      std::size_t at = mix(run.container) & (first.size() - 1);
      while (first[at] != kNone && runs[first[at]].container != run.container)
        at = (at + 1) & (first.size() - 1);
      run.next = std::exchange(first[at], i);
      if (run.next == kNone) ++scopes;
    }

    _groups.assign(detail::table_size(scopes), {});
    const auto mask = _groups.size() - 1;
    const auto words = _groups.size() / 2;
    _held = std::make_unique<std::uint64_t[]>(1 + words);
    _held[0] = words * 64 - 1;
    // One part holding one run per container is grouped already.
    const bool grouped = parts.size() == 1 && scopes == runs.size();
    if (grouped)
      _entries = std::move(parts.front().entries);
    else
      _entries.reserve(count);
    for (const auto start : first) {
      if (start == kNone) continue;
      const auto* container = runs[start].container;
      std::size_t at = mix(container) & mask;
      while (_groups[at].container) at = (at + 1) & mask;
      Group& scope = _groups[at];
      scope.container = container;
      const auto bit = heldBit(container, _held[0]);
      _held[1 + (bit >> 6u)] |= std::uint64_t{1} << (bit & 63u);
      scope.begin = static_cast<std::uint32_t>(
          grouped ? runs[start].from - _entries.data() : _entries.size());
      for (auto i = start; i != kNone; i = runs[i].next) {
        scope.count += runs[i].size;
        if (!grouped)
          _entries.insert(_entries.end(), runs[i].from,
                          runs[i].from + runs[i].size);
      }
    }
  }

  _shortcuts = std::make_unique<Shortcuts>();
  _names.resize(count);
  for (const auto& scope : _groups) {
    if (!scope.container) continue;
    if (ast_cast<Document>(scope.container->parent))
      _shortcuts->root = scope.container;
    else
      _shortcuts->lastNested =
          std::max(_shortcuts->lastNested, scope.container->cstNodeId);
    // Prepend backwards so the first declaration wins, even on collisions.
    for (auto i = scope.begin + scope.count; i-- > scope.begin;) {
      const auto hash = foldedHash(_entries[i].name);
      _names[i].key = nameKey(scope.container, hash);
      auto& head = _names[bucket(scope.container, hash)].first;
      _names[i].next = std::exchange(head, i);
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

std::span<const AstNodeDescription> LocalSymbols::forContainer(
    const AstNode* container) const noexcept {
  const Group* g = group(container);
  return g == nullptr ? std::span<const AstNodeDescription>{}
                      : std::span<const AstNodeDescription>(
                            _entries.data() + g->begin, g->count);
}

}  // namespace cursiv
