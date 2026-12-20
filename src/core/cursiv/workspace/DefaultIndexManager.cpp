#include "cursiv/workspace/DefaultIndexManager.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/AtomicWait.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/LanguageServiceError.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"

namespace cursiv {

bool DefaultIndexManager::Names::tryFill(std::size_t at) const {
  auto expected = kEmpty;
  if (state.load(std::memory_order_relaxed) != kEmpty ||
      !state.compare_exchange_strong(expected, kFilling,
                                     std::memory_order_acquire))
    return false;
  try {
    fill(at);
  } catch (...) {
    state.store(kEmpty, std::memory_order_release);
    detail::wake_all(state);
    throw;
  }
  state.store(kReady, std::memory_order_release);
  detail::wake_all(state);
  return true;
}

void DefaultIndexManager::Names::fill(std::size_t at) const {
  ExportRows used;
  std::size_t count = 0;
  for (const auto& row : *all)
    if (const auto size = row->start[at + 1] - row->start[at]) {
      used.push_back(row);
      count += size;
    }
  if (count > std::numeric_limits<std::uint32_t>::max())
    throw std::length_error("cursiv: too many exported names in one shard");
  // Prepend in reverse order to visit by URI, then by declaration.
  slots.resize(count);
  std::uint32_t n = 0;
  for (const auto& row : used | std::views::reverse)
    for (auto k = row->start[at + 1]; k != row->start[at];) {
      const auto i = row->byShard[--k];
      auto& slot = slots[n];
      slot.entry = &row->elements[i];
      slot.next = std::exchange(slots[bucket(row->hashes[i])].first, ++n);
    }
  rows.swap(used);
  all.reset();
}

void DefaultIndexManager::updateContent(const Document& document,
                                        const CancellationToken& cancelToken) {
  const CoreServices* const language = document.language;
  if (language == nullptr) return;
  // Computed here, off the lock and with the token: this walk is the phase's
  // whole cost.
  std::vector<AstNodeDescription> exported =
      detail::language_call("Exporting symbols", [&] {
        return language->scopeComputation->collectExportedSymbols(document,
                                                                  cancelToken);
      });

  if (exported.size() > std::numeric_limits<std::uint32_t>::max())
    throw std::length_error("cursiv: too many exported names in one document");
  auto fresh = std::make_shared<Exported>();
  if (!exported.empty()) {
    fresh->uri = document.uri;
    fresh->elements = std::move(exported);
    auto& hashes = fresh->hashes;
    auto& start = fresh->start;
    hashes.reserve(fresh->elements.size());
    for (const auto& element : fresh->elements) {
      hashes.push_back(foldedHash(element.name));
      ++start[shardOf(hashes.back()) + 1];
    }
    for (std::size_t at = 0; at < kShards; ++at) start[at + 1] += start[at];
    auto next = start;
    fresh->byShard.resize(hashes.size());
    for (std::uint32_t i = 0; i < hashes.size(); ++i)
      fresh->byShard[next[shardOf(hashes[i])]++] = i;
  }
  const std::scoped_lock lock(_mutex);
  if (const auto old = _exported.find(document.id); old != _exported.end())
    invalidate(*old->second);
  invalidate(*fresh);
  _exported.insert_or_assign(document.id, std::move(fresh));
}

void DefaultIndexManager::updateReferences(
    const Document& document, const CancellationToken& cancelToken) {
  throwIfCancelled(cancelToken);
  // The language's own provider says what the document points at.
  const CoreServices* const language = document.language;
  if (language == nullptr) return;

  // Collected off the lock, as the exports are.
  auto row = std::make_shared<Referenced>();
  row->descriptions = detail::language_call("Collecting references", [&] {
    return language->referenceDescriptionProvider->createDescriptions(
        document, cancelToken);
  });
  for (const auto& reference : row->descriptions)
    if (row->targets.empty() ||
        row->targets.back() != reference.targetDocumentId)
      row->targets.push_back(reference.targetDocumentId);
  std::ranges::sort(row->targets);
  row->targets.erase(std::ranges::unique(row->targets).begin(),
                     row->targets.end());
  const auto* references = document.parseResult.references.get();
  auto names = references == nullptr ? std::vector<std::uint64_t>{}
                                     : references->importedNames.snapshot();

  const bool unresolved = document.hasLinkingErrors();

  const std::scoped_lock lock(_mutex);
  markImporters();
  dropReferences(document.id);
  try {
    if (!names.empty())
      _importedNames.try_emplace(document.id, std::move(names));
    _references.try_emplace(document.id, row);
    if (unresolved) _unresolved.insert(document.id);
    for (const auto target : row->targets) {
      auto& block = _incoming[target][blockOf(document.id)];
      block.sources.try_emplace(document.id, row);
      block.view.reset();
    }
  } catch (...) {
    dropReferences(document.id);
    throw;
  }
  _affected.erase(document.id);
  // The export view stays: the linker is reading it while this phase runs, and
  // dropping it here would rebuild it once per document.
}

bool DefaultIndexManager::removeContent(DocumentId document) {
  const std::scoped_lock lock(_mutex);
  return dropContent(document);
}

bool DefaultIndexManager::removeReferences(DocumentId document) {
  const std::scoped_lock lock(_mutex);
  return dropReferences(document);
}

// One lock for both halves, dropped through the unlocked forms: `std::mutex`
// is not recursive.
bool DefaultIndexManager::remove(DocumentId document) {
  const std::scoped_lock lock(_mutex);
  const bool content = dropContent(document);
  const bool references = dropReferences(document);
  return content || references;
}

bool DefaultIndexManager::dropContent(DocumentId document) {
  const auto old = _exported.find(document);
  if (old != _exported.end()) invalidate(*old->second);
  _affected.erase(document);
  if (old == _exported.end()) return false;
  _exported.erase(old);
  return true;
}

bool DefaultIndexManager::dropReferences(DocumentId document) {
  _importedNames.erase(document);
  const auto old = _references.find(document);
  if (old == _references.end()) return false;
  for (const auto target : old->second->targets) {
    const auto at = _incoming.find(target);
    if (at == _incoming.end()) continue;
    const auto block = at->second.find(blockOf(document));
    if (block != at->second.end()) {
      block->second.view.reset();
      block->second.sources.erase(document);
      if (block->second.sources.empty()) at->second.erase(block);
    }
    if (at->second.empty()) _incoming.erase(at);
  }
  _unresolved.erase(document);
  _references.erase(old);
  return true;
}

void DefaultIndexManager::invalidate(const Exported& exports) {
  _all.reset();
  for (auto bits = _active; bits; bits &= bits - 1) {
    const auto at = std::countr_zero(bits);
    if (exports.start[at] != exports.start[at + 1]) {
      _shards.clear(at);
      _active &= ~(std::uint64_t{1} << at);
    }
  }
  if (!_importedNames.empty())
    _changedNames.insert(_changedNames.end(), exports.hashes.begin(),
                         exports.hashes.end());
}

void DefaultIndexManager::markImporters() const {
  if (_changedNames.empty()) return;
  std::ranges::sort(_changedNames);
  _changedNames.erase(std::ranges::unique(_changedNames).begin(),
                      _changedNames.end());
  const std::span<const std::uint64_t> changed = _changedNames;
  // One bit per changed name, 64 bits per name, rules most names out unsought.
  std::vector<std::uint64_t> bits(std::bit_ceil(changed.size()));
  const std::uint64_t mask = bits.size() * 64 - 1;
  const auto seen = [&](std::uint64_t name) {
    return (bits[(name & mask) >> 6] >> (name & 63)) & 1;
  };
  for (const auto name : changed)
    bits[(name & mask) >> 6] |= 1ULL << (name & 63);
  for (const auto& [document, names] : _importedNames)
    if (std::ranges::any_of(names, [&](const std::uint64_t name) {
          return seen(name) && std::ranges::binary_search(changed, name);
        }))
      _affected.insert(document);
  _changedNames.clear();
}

std::size_t DefaultIndexManager::indexedDocumentCount() const {
  const std::scoped_lock lock(_mutex);
  return _references.size();
}

std::unordered_set<DocumentId> DefaultIndexManager::affectedDocuments(
    const std::unordered_set<DocumentId>& changed) const {
  const std::scoped_lock lock(_mutex);
  markImporters();
  auto result = _affected;
  for (const auto target : changed)
    if (const auto at = _incoming.find(target); at != _incoming.end())
      for (const auto& block : at->second | std::views::values)
        for (const auto id : block.sources | std::views::keys)
          if (id != target) result.insert(id);
  return result;
}

void DefaultIndexManager::collectUnresolved(
    const std::unordered_set<DocumentId>&,
    std::unordered_set<DocumentId>& sources) const {
  const std::scoped_lock lock(_mutex);
  sources.insert(_unresolved.begin(), _unresolved.end());
}

// No lock across the visitor: it is the caller's code and it reaches back into
// this index, which a held lock would deadlock on.
bool DefaultIndexManager::visitElements(
    const AstTypeTag* type, std::span<const DocumentId> documents,
    cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor) const {
  const auto visit = [&](const auto& row) {
    for (const AstNodeDescription& element : row->elements) {
      if (type != nullptr &&
          (element.type == nullptr || !element.type->derivesFrom(type)))
        continue;
      if (!visitor(element)) return false;
    }
    return true;
  };
  ExportRows selected;
  std::shared_ptr<const ExportRows> all;
  {
    const std::scoped_lock lock(_mutex);
    if (documents.empty())
      all = allExports();
    else
      selected = exportRows(documents);
  }
  return std::ranges::all_of(all ? *all : selected, visit);
}

const AstNodeDescription* DefaultIndexManager::findByName(
    const NameQuery& query) const {
  const AstNodeDescription* found = nullptr;
  (void)visitByName(query, [&](const AstNodeDescription& entry) {
    found = &entry;
    return false;
  });
  return found;
}

bool DefaultIndexManager::visitByName(
    const NameQuery& query,
    cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor) const {
  if (query.name.empty()) return true;
  const auto at = shardOf(query.hash);
  const auto view = namesView(at);
  if (!view->ready()) fillShard(at, *view);
  const auto& slots = view->slots;
  if (slots.empty()) return true;
  for (auto i = slots[view->bucket(query.hash)].first; i;
       i = slots[i - 1].next) {
    const auto& entry = *slots[i - 1].entry;
    if (query.matches(entry.name) && !visitor(entry)) return false;
  }
  return true;
}

bool DefaultIndexManager::visitReferences(
    DocumentId targetDocument, NodeId targetSymbol,
    cursiv::FunctionRef<bool(const ReferenceDescription&)> visitor) const {
  if (targetDocument == kNoDocument || targetSymbol == kNoNode) return true;
  for (const auto& block : incomingView(targetDocument))
    if (!std::ranges::all_of(block->references(targetDocument, targetSymbol),
                             visitor))
      return false;
  return true;
}

std::shared_ptr<const DefaultIndexManager::ExportRows>
DefaultIndexManager::allExports() const {
  if (!_all) _all = std::make_shared<ExportRows>(exportRows({}));
  return _all;
}

DefaultIndexManager::ExportRows DefaultIndexManager::exportRows(
    std::span<const DocumentId> documents) const {
  ExportRows rows;
  if (documents.empty()) {
    const auto values = _exported | std::views::values;
    rows.assign(values.begin(), values.end());
  } else {
    rows.reserve(documents.size());
    for (const DocumentId id : documents)
      if (const auto at = _exported.find(id); at != _exported.end())
        rows.push_back(at->second);
  }
  std::ranges::sort(rows, {}, &Exported::uri);
  if (!documents.empty())
    rows.erase(std::ranges::unique(rows).begin(), rows.end());
  return rows;
}

// Linking needs every shard at once: a lookup whose shard another thread fills
// fills the empty ones meanwhile, then waits.
void DefaultIndexManager::fillShard(std::size_t at, const Names& names) const {
  for (auto next = at; !names.tryFill(at) && !names.ready();) {
    next = (next + 1) % kShards;
    if (next != at)
      (void)namesView(next)->tryFill(next);
    else
      detail::wait_while_equal(names.state, Names::kFilling,
                               std::memory_order_acquire);
  }
}

DefaultIndexManager::Shards::Read DefaultIndexManager::namesView(
    std::size_t at) const {
  if (auto live = _shards.read(at); live) return live;

  const std::scoped_lock lock(_mutex);
  if (auto live = _shards.read(at); live) return live;
  auto fresh = std::make_shared<Names>();
  fresh->all = allExports();
  _shards.publish(at, std::move(fresh));
  _active |= std::uint64_t{1} << at;
  return _shards.read(at);
}

std::span<const ReferenceDescription> DefaultIndexManager::Incoming::references(
    DocumentId document, NodeId symbol) const {
  std::call_once(grouped, [&] {
    Symbols built;
    for (const auto& source : sources)
      for (const auto& row : source->descriptions)
        if (row.targetDocumentId == document)
          built[row.targetSymbolId].push_back(row);
    // A source lists its rows in the order of its references, not of its text.
    const auto site = [](const ReferenceDescription& r) {
      return std::tuple{r.sourceDocumentId, r.sourceBegin, r.sourceEnd};
    };
    for (auto& rows : built | std::views::values)
      if (!std::ranges::is_sorted(rows, {}, site))
        std::ranges::sort(rows, {}, site);
    symbols.swap(built);
  });
  const auto at = symbols.find(symbol);
  if (at == symbols.cend()) return {};
  return at->second;
}

DefaultIndexManager::IncomingView DefaultIndexManager::incomingView(
    DocumentId target) const {
  const std::scoped_lock lock(_mutex);
  IncomingView blocks;
  if (const auto at = _incoming.find(target); at != _incoming.end()) {
    blocks.reserve(at->second.size());
    for (const auto& block : at->second | std::views::values) {
      if (!block.view) {
        auto fresh = std::make_shared<Incoming>();
        const auto sources = block.sources | std::views::values;
        fresh->sources.assign(sources.begin(), sources.end());
        block.view = std::move(fresh);
      }
      blocks.push_back(block.view);
    }
  }
  return blocks;
}

}  // namespace cursiv
