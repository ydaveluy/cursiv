#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/services/DefaultSharedCoreService.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/utils/ConcurrentValue.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"

// References are grouped by target and source. Each source lists its targets.

namespace cursiv {

class DefaultIndexManager : public IndexManager,
                            protected DefaultSharedCoreService {
 public:
  using DefaultSharedCoreService::DefaultSharedCoreService;

  void updateContent(const Document& document,
                     const CancellationToken& cancelToken) override;
  void updateReferences(const Document& document,
                        const CancellationToken& cancelToken) override;

  bool removeContent(DocumentId document) override;
  bool removeReferences(DocumentId document) override;
  bool remove(DocumentId document) override;

  [[nodiscard]] std::size_t indexedDocumentCount() const final;
  [[nodiscard]] std::unordered_set<DocumentId> affectedDocuments(
      const std::unordered_set<DocumentId>& changed) const override;

  void collectUnresolved(
      const std::unordered_set<DocumentId>& changed,
      std::unordered_set<DocumentId>& sources) const override;

  [[nodiscard]] bool visitElements(
      const AstTypeTag* type, std::span<const DocumentId> documents,
      cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor)
      const override;

  [[nodiscard]] const AstNodeDescription* findByName(
      const NameQuery& query) const override;

  [[nodiscard]] bool visitByName(
      const NameQuery& query,
      cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor)
      const override;

  [[nodiscard]] bool visitReferences(
      const ReferenceQuery& query, const CancellationToken& token,
      cursiv::FunctionRef<bool(const ReferenceDescription&)> visitor)
      const override;

  ~DefaultIndexManager() noexcept override = default;

 private:
  static constexpr unsigned kShardBits = 6;
  static constexpr std::size_t kShards = std::size_t{1} << kShardBits;
  static_assert(kShards <= 64);  // One bit per shard.
  [[nodiscard]] static constexpr std::size_t shardOf(
      std::uint64_t hash) noexcept {
    return static_cast<std::size_t>(hash >> (64 - kShardBits));
  }
  struct Exported {
    DocumentId document;
    std::string uri;
    std::vector<AstNodeDescription> elements;
    std::vector<std::uint64_t> hashes;
    // Element indices grouped by shard, each group in declaration order. Shard
    // `at` owns the entries from `start[at]` up to, not including, the next.
    std::vector<std::uint32_t> byShard;
    std::array<std::uint32_t, kShards + 1> start{};
  };
  using ExportRows = std::vector<std::shared_ptr<const Exported>>;
  // A shard's table, filled on its first lookup from every document's group.
  // Filled, it keeps only the documents it names: a change elsewhere keeps it.
  struct Names {
    mutable std::shared_ptr<const ExportRows> all;
    mutable ExportRows rows;
    struct Slot {
      const AstNodeDescription* entry = nullptr;
      std::uint32_t key = 0;
    };
    mutable std::timed_mutex mutex;
    mutable std::atomic<bool> filled = false;
    mutable std::vector<Slot> slots;
    // Where each bucket starts in `slots`, then the end of the last one.
    mutable std::vector<std::uint32_t> first;
    [[nodiscard]] std::size_t bucket(std::uint32_t key) const noexcept {
      return (key * std::uint64_t{slots.size()}) >> 32;
    }
    void fill(std::size_t at) const;
    [[nodiscard]] bool visit(
        const NameQuery& query,
        FunctionRef<bool(const AstNodeDescription&)> visitor) const;
  };

  // One source and target file per group. Readers keep the group alive
  // while a concurrent update replaces it.
  struct Incoming {
    DocumentId source;
    mutable ReferenceBatches batches;
    mutable std::timed_mutex mutex;
    mutable std::atomic<bool> ordered = false;

    void order(const CancellationToken& token) const;
    [[nodiscard]] bool visit(
        const ReferenceQuery& query, const CancellationToken& token,
        FunctionRef<bool(const ReferenceDescription&)> visitor) const;
  };
  using Group = std::shared_ptr<const Incoming>;
  using IncomingView = std::vector<Group>;

  // The write side, guarding the tables only: two workers of a phase insert at
  // once. Exports and references are computed before it is taken.
  mutable std::mutex _mutex;

  // The two halves are separate because two phases fill them, and a change may
  // invalidate one without the other.
  std::unordered_map<DocumentId, std::shared_ptr<Exported>> _exported;
  std::unordered_map<DocumentId, std::vector<DocumentId>> _references;
  std::unordered_map<DocumentId, std::map<DocumentId, Group>> _incoming;

  // The hashes each document looked up, and the exported hashes changed
  // since they were last matched against them.
  std::unordered_map<DocumentId, std::vector<std::uint64_t>> _importedNames;
  mutable std::vector<std::uint64_t> _changedNames;
  // Documents a changed export may have retargeted. A mark survives
  // `dropReferences`: only a successful `updateReferences` or the document's
  // own content drop clears it, or a cancelled relink would be forgotten.
  mutable std::unordered_set<DocumentId> _affected;
  std::unordered_set<DocumentId> _unresolved;

  // Every row in URI order, and the documents whose row changed since.
  mutable std::shared_ptr<const ExportRows> _all;
  mutable std::vector<DocumentId> _moved;
  mutable std::array<detail::ConcurrentValue<std::shared_ptr<const Names>>,
                     kShards>
      _shards;
  mutable std::uint64_t _active = 0;

  // `_mutex` held by the caller.
  bool dropContent(DocumentId document);
  bool dropReferences(DocumentId document);
  void invalidate(const Exported& exports);
  // Mark the importers of the changed names, before new imports are stored.
  void markImporters() const;
  [[nodiscard]] std::shared_ptr<const ExportRows> allExports() const;
  [[nodiscard]] ExportRows exportRows(
      std::span<const DocumentId> documents) const;
  // These take `_mutex` themselves.
  [[nodiscard]] std::shared_ptr<const Names> emptyShard(std::size_t at) const;
};

}  // namespace cursiv
