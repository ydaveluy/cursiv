#include "cursiv/workspace/DefaultIndexManager.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/ConcurrentTable.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/LazyIndex.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/LanguageServiceError.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"

namespace cursiv {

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
  // Count each bucket, then fill it backwards to keep URI and declaration
  // order.
  first.assign(count + 1, 0);
  slots.resize(count);
  for (const auto& row : used)
    for (auto k = row->start[at]; k != row->start[at + 1]; ++k)
      ++first[bucket(static_cast<std::uint32_t>(row->hashes[row->byShard[k]]))];
  std::partial_sum(first.begin(), first.end(), first.begin());
  for (const auto& row : used | std::views::reverse)
    for (auto k = row->start[at + 1]; k-- != row->start[at];) {
      const auto i = row->byShard[k];
      const auto key = static_cast<std::uint32_t>(row->hashes[i]);
      slots[--first[bucket(key)]] = {&row->elements[i], key};
    }
  rows.swap(used);
  all.reset();
}

void DefaultIndexManager::updateContent(const Document& document,
                                        const CancellationToken& cancelToken) {
  // Computed here, off the lock and with the token: this walk is the phase's
  // whole cost.
  std::vector<AstNodeDescription> exported =
      detail::language_call("Exporting symbols", [&] {
        return document.language->scopeComputation->collectExportedSymbols(
            document, cancelToken);
      });

  if (exported.size() > std::numeric_limits<std::uint32_t>::max())
    throw std::length_error("cursiv: too many exported names in one document");
  auto fresh = std::make_shared<Exported>(document.id);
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
  // Opened before the lock: the shards taken out are freed after it.
  const detail::TableEpochs::Guard shards;
  const std::scoped_lock lock(_mutex);
  if (const auto old = _exported.find(document.id); old != _exported.end())
    invalidate(*old->second);
  invalidate(*fresh);
  _exported.insert_or_assign(document.id, std::move(fresh));
}

void DefaultIndexManager::updateReferences(
    const Document& document, const CancellationToken& cancelToken) {
  throwIfCancelled(cancelToken);
  // Collected off the lock, as the exports are.
  auto descriptions = detail::language_call("Collecting references", [&] {
    return document.language->referenceDescriptionProvider->createDescriptions(
        document, cancelToken);
  });
  std::vector<DocumentId> targets;
  IncomingView groups;
  targets.reserve(descriptions.targets().size());
  groups.reserve(descriptions.targets().size());
  std::move(descriptions)
      .consume([&](DocumentId target, ReferenceBatches batches) {
        throwIfCancelled(cancelToken);
        auto group = std::make_shared<Incoming>();
        group->source = document.id;
        group->batches = std::move(batches);
        targets.push_back(target);
        groups.push_back(std::move(group));
      });
  const auto* references = document.parseResult.references.get();
  auto names = references == nullptr
                   ? std::vector<std::uint64_t>{}
                   : references->importedNames.snapshot(cancelToken);

  const bool unresolved = document.hasLinkingErrors();
  throwIfCancelled(cancelToken);

  const std::scoped_lock lock(_mutex);
  markImporters();
  dropReferences(document.id);
  try {
    if (!names.empty())
      _importedNames.try_emplace(document.id, std::move(names));
    const auto& ids =
        _references.try_emplace(document.id, std::move(targets)).first->second;
    if (unresolved) _unresolved.insert(document.id);
    for (std::size_t i = 0; i < ids.size(); ++i)
      _incoming[ids[i]].try_emplace(document.id, std::move(groups[i]));
  } catch (...) {
    dropReferences(document.id);
    throw;
  }
  _affected.erase(document.id);
  // The export view stays: the linker is reading it while this phase runs, and
  // dropping it here would rebuild it once per document.
}

bool DefaultIndexManager::removeContent(DocumentId document) {
  const detail::TableEpochs::Guard shards;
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
  const detail::TableEpochs::Guard shards;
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
  for (const auto target : old->second) {
    const auto at = _incoming.find(target);
    if (at == _incoming.end()) continue;
    at->second.erase(document);
    if (at->second.empty()) _incoming.erase(at);
  }
  _unresolved.erase(document);
  _references.erase(old);
  return true;
}

void DefaultIndexManager::invalidate(const Exported& exports) {
  if (_all) _moved.push_back(exports.document);
  for (auto bits = _active; bits; bits &= bits - 1) {
    const auto at = std::countr_zero(bits);
    if (exports.start[at] != exports.start[at + 1]) {
      _shards[at].clear();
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
  // One bit per changed name, 64 bits per name, rules most names out unsought.
  std::vector<std::uint64_t> bits(std::bit_ceil(_changedNames.size()));
  const std::uint64_t mask = bits.size() * 64 - 1;
  for (const auto name : _changedNames)
    bits[(name & mask) >> 6] |= 1ULL << (name & 63);
  const auto changed = [&](std::uint64_t name) {
    return ((bits[(name & mask) >> 6] >> (name & 63)) & 1) &&
           std::ranges::binary_search(_changedNames, name);
  };
  for (const auto& [document, names] : _importedNames)
    if (std::ranges::any_of(names, changed)) _affected.insert(document);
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
      for (const auto id : at->second | std::views::keys)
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
  bool all = true;
  _shards[at].withValue([&] { return emptyShard(at); },
                        [&](const auto& names) {
                          detail::ensure_index(names->filled, names->mutex,
                                               kNoCancel,
                                               [&] { names->fill(at); });
                          all = names->visit(query, visitor);
                        });
  return all;
}

bool DefaultIndexManager::Names::visit(
    const NameQuery& query,
    FunctionRef<bool(const AstNodeDescription&)> visitor) const {
  if (slots.empty()) return true;
  const auto key = static_cast<std::uint32_t>(query.hash);
  const auto at = bucket(key);
  for (auto i = first[at]; i != first[at + 1]; ++i) {
    const auto& slot = slots[i];
    if (slot.key == key && query.matches(slot.entry->name) &&
        !visitor(*slot.entry))
      return false;
  }
  return true;
}

bool DefaultIndexManager::visitReferences(
    const ReferenceQuery& query, const CancellationToken& token,
    cursiv::FunctionRef<bool(const ReferenceDescription&)> visitor) const {
  throwIfCancelled(token);
  if (query.targetDocument == kNoDocument || query.targetSymbol == kNoNode)
    return true;
  std::unique_lock lock(_mutex);
  const auto at = _incoming.find(query.targetDocument);
  if (at == _incoming.end()) return true;
  const auto& sources = at->second;
  // Pin a requested source directly. Workspace queries keep every source
  // alive in document order. Visitors can update the index in either case.
  if (query.sourceDocument != kNoDocument) {
    const auto found = sources.find(query.sourceDocument);
    if (found == sources.end()) return true;
    const auto group = found->second;
    lock.unlock();
    return group->visit(query, token, visitor);
  }

  IncomingView groups;
  groups.reserve(sources.size());
  for (const auto& [id, group] : sources) {
    if ((groups.size() & 0x3ff) == 0) throwIfCancelled(token);
    groups.push_back(group);
  }
  lock.unlock();
  for (const auto& group : groups) {
    if (!group->visit(query, token, visitor)) return false;
  }
  return true;
}

std::shared_ptr<const DefaultIndexManager::ExportRows>
DefaultIndexManager::allExports() const {
  if (!_all) _all = std::make_shared<ExportRows>(exportRows({}));
  if (_moved.empty()) return _all;
  // Only the changed rows are sorted, then merged with the others.
  std::ranges::sort(_moved);
  const auto changed = exportRows(_moved);
  auto rows = std::make_shared<ExportRows>();
  rows->reserve(_all->size() + changed.size());
  std::ranges::copy_if(*_all, std::back_inserter(*rows), [&](const auto& row) {
    return !std::ranges::binary_search(_moved, row->document);
  });
  const auto kept = static_cast<std::ptrdiff_t>(rows->size());
  rows->insert(rows->end(), changed.begin(), changed.end());
  std::ranges::inplace_merge(*rows, rows->begin() + kept, {}, &Exported::uri);
  _all = std::move(rows);
  _moved.clear();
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

std::shared_ptr<const DefaultIndexManager::Names>
DefaultIndexManager::emptyShard(std::size_t at) const {
  auto names = std::make_shared<Names>();
  const std::scoped_lock lock(_mutex);
  names->all = allExports();
  _active |= std::uint64_t{1} << at;
  return names;
}

void DefaultIndexManager::Incoming::order(
    const CancellationToken& token) const {
  detail::ensure_index(ordered, mutex, token, [&] {
    unsigned steps = 0;
    const auto key = [](const ReferenceSite& site) {
      return std::tie(site.targetSymbolId, site.sourceBegin, site.sourceEnd,
                      site.multiReference);
    };
    const auto less = [&](const ReferenceSite& a, const ReferenceSite& b) {
      if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
      return key(a) < key(b);
    };
    std::size_t count = 0;
    bool inOrder = true;
    const ReferenceSite* previous = nullptr;
    for (const auto& batch : batches) {
      throwIfCancelled(token);
      count += batch.size();
      for (const auto& site : batch) {
        inOrder = inOrder && (!previous || less(*previous, site));
        previous = &site;
      }
    }
    if (inOrder) return;

    // Sort a copy so cancellation leaves every original batch available.
    ReferenceBatches merged;
    auto& sorted = merged.emplace_back();
    sorted.reserve(count);
    for (const auto& batch : batches) {
      throwIfCancelled(token);
      sorted.insert(sorted.end(), batch.begin(), batch.end());
    }
    std::ranges::stable_sort(sorted, less);
    // The provider may describe a site twice: keep one row.
    sorted.erase(std::ranges::unique(sorted).begin(), sorted.end());
    batches = std::move(merged);
  });
}

bool DefaultIndexManager::Incoming::visit(
    const ReferenceQuery& query, const CancellationToken& token,
    FunctionRef<bool(const ReferenceDescription&)> visitor) const {
  throwIfCancelled(token);
  order(token);
  const auto symbol = query.targetSymbol;
  const auto first = std::ranges::lower_bound(
      batches, symbol, {},
      [](const auto& batch) { return batch.back().targetSymbolId; });
  unsigned visited = 0;
  for (const auto& batch : std::ranges::subrange(first, batches.end())) {
    if (batch.front().targetSymbolId > symbol) break;
    for (const auto& site : std::ranges::equal_range(
             batch, symbol, {}, &ReferenceSite::targetSymbolId)) {
      if (!visitor({source, site.sourceBegin, site.sourceEnd,
                    query.targetDocument, symbol, site.multiReference}))
        return false;
      if ((++visited & 0x3f) == 0) throwIfCancelled(token);
    }
  }
  return true;
}

}  // namespace cursiv
