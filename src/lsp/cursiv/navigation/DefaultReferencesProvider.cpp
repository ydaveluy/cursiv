#include "cursiv/navigation/DefaultReferencesProvider.hpp"

#include <lsp/types.h>

#include <algorithm>
#include <cstddef>
#include <vector>

#include "cursiv/references/References.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "lsp/uri.h"

namespace cursiv {

std::vector<lsp::Location> DefaultReferencesProvider::findReferences(
    const Document& document, lsp::Position position, bool includeDeclaration,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  const References& references = *services.references;

  const Declaration found = references.findDeclarations(
      document, document.textDocument().offsetAt(fromLsp(position), token),
      token);
  const FindReferencesOptions options{includeDeclaration, kNoDocument};
  const auto rows = references.findReferences(found.targets, options, token);
  std::vector<lsp::Location> locations;
  locations.reserve(rows.size());
  for (std::size_t i = 0; i < rows.size();) {
    throwIfCancelled(token);
    const auto id = rows[i].sourceDocumentId;
    const auto source = shared.documents->getDocument(id);
    if (!source) {
      ++i;
      continue;
    }
    const auto uri = lsp::Uri::parse(source->uri);
    TextDocument::Cursor cursor(source->textDocument(), rows[i].sourceBegin,
                                token);
    do {
      throwIfCancelled(token);
      const auto& row = rows[i++];
      // Starts are ordered. Ends can overlap the next site.
      const auto start = cursor.positionAt(row.sourceBegin);
      auto end = cursor;
      const auto stop =
          end.positionAt(std::max(row.sourceBegin, row.sourceEnd));
      auto& location = locations.emplace_back();
      location.uri = uri;
      location.range = {toLsp(start), toLsp(stop)};
    } while (i < rows.size() && rows[i].sourceDocumentId == id);
  }
  return locations;
}

}  // namespace cursiv
