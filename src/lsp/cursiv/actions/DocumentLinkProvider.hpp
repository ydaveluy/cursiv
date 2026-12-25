#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

// The clickable paths of a document: an include, an import, a URL in a
// comment. No default: only the language knows which text is a path and what
// it resolves against.

namespace cursiv {

class DocumentLinkProvider {
 public:
  virtual ~DocumentLinkProvider() noexcept = default;

  // Precondition: called under the workspace read lock.
  [[nodiscard]] virtual std::vector<lsp::DocumentLink> getDocumentLinks(
      const Document& document, const CancellationToken&) const = 0;
};

}  // namespace cursiv
