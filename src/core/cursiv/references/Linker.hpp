#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"

// What a name points at: `link` and `unlink` walk a document's references,
// `getCandidate` and `getCandidates` answer one site, and `buildErrorMessage`
// says why a site failed.

namespace cursiv {

struct Document;

class Linker {
 public:
  virtual ~Linker() noexcept = default;

  // Resolves every reference of a document whose scopes a build computed, each
  // through the linker of the document's language. Checks cancellation inside
  // the loop.
  virtual void link(Document& document,
                    const CancellationToken& cancelToken) const = 0;

  // Clears every resolution, errors included, of a tree that stays: a tree
  // that is dropped takes its resolutions with it.
  virtual void unlink(Document& document) const = 0;

  // What the site spells resolves to, or null; an empty `referenceText`
  // resolves to nothing.
  [[nodiscard]] virtual const AstNodeDescription* getCandidate(
      const ReferenceInfo& reference) const = 0;

  // Every visible candidate, for a reference that names several; empty when
  // none.
  [[nodiscard]] virtual std::vector<const AstNodeDescription*> getCandidates(
      const ReferenceInfo& reference) const = 0;

  // The message of a failed reference's diagnostic. Override it to reword it.
  [[nodiscard]] virtual std::string buildErrorMessage(
      const ReferenceInfo& reference,
      LinkingErrorKind why = LinkingErrorKind::NotFound) const = 0;
};

}  // namespace cursiv
