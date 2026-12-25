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

#include "cursiv/references/ImportedNames.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/macros.hpp"

// One parse result's cross-references. Each reference keeps this resolver's
// address and its rank in the work list.

namespace cursiv {

namespace detail {
// The run of a work list that one thread links or describes.
inline constexpr std::size_t kReferenceRun = 1024;
}  // namespace detail

struct Document;

// Every reference that failed: why, where its name is written, and the site as
// the linker saw it -- what a lookup for a near miss asks again.
using UnresolvedReferenceVisitor =
    cursiv::FunctionRef<void(LinkingErrorKind why, TextOffset begin,
                             TextOffset end, const ReferenceInfo& site)>;

struct DocumentReferences final : detail::RefResolver {
  DocumentReferences(const detail::AstMetaData& meta, const Cst& cst) noexcept
      : _f(meta), _cst(cst) {}

  // Asks the linker of the document's language.
  [[nodiscard]] RefState resolve(const detail::RefAccess& ref) const override;

  // The work list, in the order the builder wrote it: the rank a reference
  // carries indexes this.
  std::vector<detail::RefHandle> handles;

  ImportedNames importedNames;

  // Null until the document's scopes are computed. A reference read before is a
  // warning to the sink, stays unresolved and can be read again.
  std::atomic<const Document*> document{nullptr};

  // Links the references `which`, all or a run of them: each gets its target or
  // an error. Cancellation propagates; any other exception from a provider
  // fails that one reference.
  void force(std::span<const detail::RefHandle> which,
             const CancellationToken& cancelToken) {
    resolveAll(which, cancelToken, true);
  }

  // Resolves the references whose name holds `offset` or ends there: a caret
  // asks for its own reference, not for the whole document's.
  void forceAt(TextOffset offset, const CancellationToken& cancelToken);

  // What each reference of `which`, all or a run of them, holds a target for,
  // with the span of the text that named it. A reference with no target or no
  // name node is skipped; nothing is resolved.
  void visitResolved(std::span<const detail::RefHandle> which,
                     const CancellationToken& token,
                     ResolvedReferenceVisitor visitor) const;

  // Back to `Unresolved`, answers included: `unlink` is the one caller.
  void reset() noexcept;

  // Whether any reference failed -- an error state, not merely "not resolved
  // yet": before a link, everything is unresolved and nothing has failed.
  [[nodiscard]] bool anyUnresolved() const noexcept;

  // Every reference that failed. A failure whose name node is gone is
  // visited with an empty span (begin == end == 0): the verdict survives the
  // place it would be underlined at.
  void visitUnresolved(const CancellationToken& token,
                       UnresolvedReferenceVisitor visitor) const;

  // The two visits above, in rank order, kept to the references whose name
  // touches `[begin, end]`. A caret is `[offset, offset]`.
  void visitIn(TextOffset begin, TextOffset end, const CancellationToken& token,
               ResolvedReferenceVisitor resolved,
               UnresolvedReferenceVisitor unresolved) const;

  // The targets of the first reference named exactly at `name` that holds
  // `target`, or none. A source translation can give several references the
  // same name.
  [[nodiscard]] std::vector<const AstNode*> targetsWith(
      const AstNode& target, TextRange name, bool multi,
      const CancellationToken& token) const;

 private:
  // `settles` keeps as an error a miss that depended on an unavailable scope.
  void resolveAll(std::span<const detail::RefHandle> which,
                  const CancellationToken& cancelToken, bool settles);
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
  RefState lookupFailure(std::uint32_t rank, RefState why) const noexcept;
  void keepFailure(std::uint32_t rank, const Document* document,
                   std::string_view name) const;
  // What each lookup that threw said, by rank, until `reset`; a refused
  // allocation leaves it unsaid.
  mutable std::mutex _failuresLock;
  mutable std::unordered_map<std::uint32_t, std::string> _failures;
};

}  // namespace cursiv
