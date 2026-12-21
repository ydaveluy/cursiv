#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/MultiRefItems.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"

// Each handle identifies a reference in the document's current tree.

namespace cursiv {

struct DefaultDocumentReferences : DocumentReferences {
  DefaultDocumentReferences(const detail::AstMetaData& meta,
                            const Cst& cst) noexcept
      : _f(meta), _cst(cst) {}

  [[nodiscard]] RefState resolve(const detail::RefAccess& ref) const override;

  // Defined in `ReferenceResolution.cpp`, with the resolution frames.
  void force(std::span<const detail::RefHandle> which,
             const CancellationToken& cancelToken) override;

  void forceAt(TextOffset offset,
               const CancellationToken& cancelToken) override;

  void visitResolved(std::span<const detail::RefHandle> which,
                     const CancellationToken& token,
                     ResolvedReferenceVisitor visitor) const override;

  [[nodiscard]] bool anyUnresolved() const noexcept override;

  void visitUnresolved(const CancellationToken& token,
                       UnresolvedReferenceVisitor visitor) const override;

  void visitIn(TextOffset begin, TextOffset end, const CancellationToken& token,
               ResolvedReferenceVisitor resolved,
               UnresolvedReferenceVisitor unresolved) const override;

  void reset() noexcept override;

 private:
  // One reference's share of `visitResolved` and `visitUnresolved`.
  void forEachResolved(const detail::RefHandle& h,
                       const CancellationToken& token,
                       const ResolvedReferenceVisitor& visitor) const;
  CURSIV_ALWAYS_INLINE inline void forEachUnresolved(
      const detail::RefHandle& h,
      const UnresolvedReferenceVisitor& visitor) const;

  // In start order, reach is the furthest end so far.
  struct NameAt {
    TextOffset begin;
    TextOffset reach;
    std::uint32_t rank;
  };
  [[nodiscard]] std::span<const NameAt> namesIn(
      TextOffset begin, TextOffset end, const CancellationToken& token,
      std::vector<NameAt>& sorted) const;
  void indexNames(const CancellationToken& token) const;

  const detail::AstMetaData& _f;
  const Cst& _cst;
  mutable std::vector<NameAt> _names;
  // A tree can bind one translation, changing the offsets of its names.
  mutable std::timed_mutex _indexMutex;
  mutable std::atomic<bool> _indexed[2]{};
  // One bit per contiguous block of ranks, cleared together on unlink.
  mutable std::atomic<std::uint64_t> _failedBlocks{0};
  [[nodiscard]] std::size_t blockSize() const noexcept {
    return (handles.size() + 63) / 64;
  }
  void markFailed(std::uint32_t rank) const noexcept;
  void keepFailure(std::uint32_t rank, const Document* document,
                   std::string_view name) const;
  // What each lookup that threw said, by rank, until `reset`; a refused
  // allocation leaves it unsaid.
  mutable std::mutex _failuresLock;
  mutable std::unordered_map<std::uint32_t, std::string> _failures;
};

}  // namespace cursiv
