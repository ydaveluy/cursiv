// Document highlight: the occurrences of a symbol in this document only.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class DocumentHighlightProvider {
 public:
  virtual ~DocumentHighlightProvider() noexcept = default;

  // Called under the workspace read lock. A reference declared elsewhere still
  // answers, with the references in this document.
  [[nodiscard]] virtual std::vector<lsp::DocumentHighlight>
  getDocumentHighlight(const Document& document, Position position,
                       const CancellationToken&) const = 0;
};

}  // namespace cursiv
