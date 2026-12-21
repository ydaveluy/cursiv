#pragma once

#include <atomic>
#include <cstddef>
#include <span>
#include <vector>

#include "cursiv/references/ImportedNames.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"

// One parse result's cross-references. Each reference keeps this resolver's
// address and its rank in the work list.

namespace cursiv {

namespace detail {
// The run of a work list that one thread links or describes.
inline constexpr std::size_t kReferenceRun = 1024;
}  // namespace detail

struct Document;

class Linker;

// Every reference that failed: why, where its name is written, and the site as
// the linker saw it -- what a lookup for a near miss asks again.
using UnresolvedReferenceVisitor =
    cursiv::FunctionRef<void(LinkingErrorKind why, TextOffset begin,
                             TextOffset end, const ReferenceInfo& site)>;

struct DocumentReferences : detail::RefResolver {
  // The work list, in the order the builder wrote it: the rank a reference
  // carries indexes this.
  std::vector<detail::RefHandle> handles;

  ImportedNames importedNames;

  // Without a linker, references stay unresolved. A lookup that starts
  // before the document reaches ComputedScopes can be retried on failure.
  std::atomic<const Linker*> linker{nullptr};

  // The document of these references, set with `linker`. Kept here so a scope
  // provider does not walk up to the root for each reference.
  std::atomic<const Document*> document{nullptr};

  // Resolves the references `which`, all or a run of them. Cancellation
  // propagates; any other exception from a provider fails that one reference.
  virtual void force(std::span<const detail::RefHandle> which,
                     const CancellationToken& cancelToken) = 0;

  // Resolves the references whose name holds `offset` or ends there: a caret
  // asks for its own reference, not for the whole document's.
  virtual void forceAt(TextOffset offset,
                       const CancellationToken& cancelToken) = 0;

  // What each reference of `which`, all or a run of them, holds a target for,
  // with the span of the text that named it. A reference with no target or no
  // name node is skipped; nothing is resolved.
  virtual void visitResolved(std::span<const detail::RefHandle> which,
                             const CancellationToken& token,
                             ResolvedReferenceVisitor visitor) const = 0;

  // Back to `Unresolved`, answers included: `unlink` is the one caller.
  virtual void reset() noexcept = 0;

  // Whether any reference failed -- an error state, not merely "not resolved
  // yet": before a link, everything is unresolved and nothing has failed.
  [[nodiscard]] virtual bool anyUnresolved() const noexcept = 0;

  // Every reference that failed. A failure whose name node is gone is
  // visited with an empty span (begin == end == 0): the verdict survives the
  // place it would be underlined at.
  virtual void visitUnresolved(const CancellationToken& token,
                               UnresolvedReferenceVisitor visitor) const = 0;

  // The two visits above, in rank order, kept to the references whose name
  // touches `[begin, end]`. A caret is `[offset, offset]`.
  virtual void visitIn(TextOffset begin, TextOffset end,
                       const CancellationToken& token,
                       ResolvedReferenceVisitor resolved,
                       UnresolvedReferenceVisitor unresolved) const = 0;
};

}  // namespace cursiv
