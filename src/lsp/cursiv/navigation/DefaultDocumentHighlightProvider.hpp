// Find-references restricted to one open document. `includeDeclaration` is
// computed, not asked -- the protocol's request carries no such flag.
#pragma once

#include <vector>

#include "cursiv/navigation/DocumentHighlightProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"

namespace cursiv {

class DefaultDocumentHighlightProvider : public DocumentHighlightProvider,
                                         protected DefaultCoreService {
 public:
  explicit DefaultDocumentHighlightProvider(const CoreServices& core) noexcept
      : DefaultCoreService(core) {}

  [[nodiscard]] std::vector<lsp::DocumentHighlight> getDocumentHighlight(
      const Document& document, Position position,
      const CancellationToken& token) const override;

 protected:
  // One highlight per site, using the first target's row. Workers may call
  // this concurrently for different sites in the same document.
  [[nodiscard]] virtual lsp::DocumentHighlight createDocumentHighlight(
      const Document& document, const ReferenceDescription& reference,
      const CancellationToken& token) const;
};

}  // namespace cursiv
