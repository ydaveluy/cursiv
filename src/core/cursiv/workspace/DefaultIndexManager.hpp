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
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/Published.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"

// Each source owns its reference row and the list of targets it points into.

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
      DocumentId targetDocument, NodeId targetSymbol,
      cursiv::FunctionRef<bool(const ReferenceDescription&)> visitor)
      const override;

  ~DefaultIndexManager() noexcept override = default;

 private:
  static constexpr unsigned kShardBits = 6;
  static constexpr std::size_t kShards = std::size_t{1} << kShardBits;
  static_assert(kShards <= 64);  // One bit per published shard.
  [[nodiscard]] static constexpr std::size_t shardOf(
      std::uint64_t hash) noexcept {
    return static_cast<std::size_t>(hash >> (64 - kShardBits));
  }
  struct Exported {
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
    // Each slot holds a bucket head and one entry in a one-based chain.
    struct Slot {
      const AstNodeDescription* entry = nullptr;
      std::uint32_t first = 0;
      std::uint32_t next = 0;
    };
    // Empty, then filling by the one thread that claimed it, then ready.
    static constexpr std::uint32_t kEmpty = 0;
    static constexpr std::uint32_t kFilling = 1;
    static constexpr std::uint32_t kReady = 2;
    mutable std::atomic<std::uint32_t> state{kEmpty};
    mutable std::vector<Slot> slots;
    [[nodiscard]] std::size_t bucket(std::uint64_t hash) const noexcept {
      const auto low = static_cast<std::uint32_t>(hash);
      return (low * std::uint64_t{slots.size()}) >> 32;
    }
    [[nodiscard]] bool ready() const noexcept {
      return state.load(std::memory_order_acquire) == kReady;
    }
    // Fills the table unless another thread claimed it. A failed fill leaves
    // it empty.
    bool tryFill(std::size_t at) const;
    void fill(std::size_t at) const;
  };

  struct Referenced {
    std::vector<DocumentId> targets;
    ReferenceDescriptions descriptions;
  };
  using Source = std::shared_ptr<const Referenced>;

  // A visit pins the sources before grouping their references outside the lock.
  struct Incoming {
    std::vector<Source> sources;
    mutable std::once_flag grouped;
    using Symbols =
        std::unordered_map<NodeId, std::vector<ReferenceDescription>>;
    mutable Symbols symbols;

    [[nodiscard]] std::span<const ReferenceDescription> references(
        DocumentId document, NodeId symbol) const;
  };
  using IncomingView = std::vector<std::shared_ptr<const Incoming>>;

  // A write invalidates only its block of sources in each target document.
  struct SourceBlock {
    std::map<DocumentId, Source> sources;
    mutable std::shared_ptr<const Incoming> view;
  };
  static constexpr std::uint32_t blockOf(DocumentId id) noexcept {
    constexpr std::uint32_t kBlockSize = 64;
    return static_cast<std::uint32_t>(id) / kBlockSize;
  }

  // The write side, guarding the tables only: two workers of a phase insert at
  // once. Exports and references are computed before it is taken.
  mutable std::mutex _mutex;

  // The two halves are separate because two phases fill them, and a change may
  // invalidate one without the other.
  std::unordered_map<DocumentId, std::shared_ptr<Exported>> _exported;
  std::unordered_map<DocumentId, Source> _references;
  std::unordered_map<DocumentId, std::map<std::uint32_t, SourceBlock>>
      _incoming;

  // The sorted hashes each document looked up, and the exported hashes changed
  // since they were last matched against them.
  std::unordered_map<DocumentId, std::vector<std::uint64_t>> _importedNames;
  mutable std::vector<std::uint64_t> _changedNames;
  // Documents a changed export may have retargeted. A mark survives
  // `dropReferences`: only a successful `updateReferences` or the document's
  // own content drop clears it, or a cancelled relink would be forgotten.
  mutable std::unordered_set<DocumentId> _affected;
  std::unordered_set<DocumentId> _unresolved;

  mutable std::shared_ptr<const ExportRows> _all;
  using Shards = detail::Published<Names, kShards>;
  mutable Shards _shards;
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
  [[nodiscard]] Shards::Read namesView(std::size_t at) const;
  void fillShard(std::size_t at, const Names& names) const;
  [[nodiscard]] IncomingView incomingView(DocumentId target) const;
};

}  // namespace cursiv
