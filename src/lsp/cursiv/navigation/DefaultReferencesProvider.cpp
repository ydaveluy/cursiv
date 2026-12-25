#include "cursiv/navigation/DefaultReferencesProvider.hpp"

#include <memory>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

std::vector<lsp::Location> DefaultReferencesProvider::findReferences(
    const Document& document, Position position, bool includeDeclaration,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  const References& references = *services.references;

  const Declaration found = references.findDeclarations(
      document, document.textDocument().offsetAt(position, token), token);
  const FindReferencesOptions options{includeDeclaration, kNoDocument};
  const auto rows = references.findReferences(found.targets, options, token);
  std::vector<lsp::Location> locations;
  locations.reserve(rows.size());
  // The rows of a document follow one another.
  DocumentId held = kNoDocument;
  std::shared_ptr<const Document> source;
  std::string uri;
  for (const ReferenceDescription& row : rows) {
    throwIfCancelled(token);
    if (row.sourceDocumentId != held) {
      held = row.sourceDocumentId;
      source = shared.documents->getDocument(held);
      if (source) uri = source->uri;
    }
    if (!source) continue;
    lsp::Location& location = locations.emplace_back();
    location.uri = uri;
    location.range =
        source->textDocument().rangeAt(row.sourceBegin, row.sourceEnd, token);
  }
  return locations;
}

}  // namespace cursiv
