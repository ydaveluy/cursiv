#include "cursiv/symbols/DefaultWorkspaceSymbolProvider.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/completion/FuzzyMatcher.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/symbols/NodeKindProvider.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/Nearest.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"

namespace cursiv {

namespace {

// More symbols than a client can show; the nearest to the query are kept.
constexpr std::size_t kMaxSymbols = 1000;

}  // namespace

std::vector<lsp::WorkspaceSymbol> DefaultWorkspaceSymbolProvider::getSymbols(
    std::string_view query, const CancellationToken& cancelToken) const {
  throwIfCancelled(cancelToken);
  // Folded as the matcher folds, ASCII alone: a name written exactly matches.
  std::string normalized(query);
  for (char& c : normalized)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  detail::Nearest<lsp::WorkspaceSymbol> nearest(kMaxSymbols);
  (void)_shared.indexManager->visitElements(
      nullptr, {}, [&](const AstNodeDescription& description) {
        throwIfCancelled(cancelToken);
        const std::optional<std::uint64_t> distance =
            _shared.fuzzyMatcher->match(normalized, description.name);
        if (!distance.has_value() || !nearest.wants(*distance)) return true;
        if (std::optional<lsp::WorkspaceSymbol> symbol =
                getWorkspaceSymbol(description, cancelToken))
          nearest.add(*distance, std::move(*symbol));
        return nearest.wants(0);
      });
  return nearest.take();
}

std::optional<lsp::WorkspaceSymbol>
DefaultWorkspaceSymbolProvider::getWorkspaceSymbol(
    const AstNodeDescription& astDescription,
    const CancellationToken& cancelToken) const {
  const std::shared_ptr<Document> document =
      _shared.documents->getDocument(astDescription.documentId);
  if (document == nullptr || astDescription.node == nullptr)
    return std::nullopt;
  // The name's own record is asked for here, per hit, never per description.
  const CstNodeView nameNode = document->language->nameProvider->getNameNode(
      *astDescription.node, document.get(), cancelToken);
  if (!nameNode) return std::nullopt;
  lsp::WorkspaceSymbol symbol;
  symbol.name = std::string(astDescription.name);
  symbol.kind = _shared.nodeKindProvider->getSymbolKind(*astDescription.node);
  lsp::Location location;
  location.uri = document->uri;
  location.range = document->textDocument().rangeAt(
      nameNode.begin(), nameNode.end(), cancelToken);
  symbol.location = std::move(location);
  return symbol;
}

}  // namespace cursiv
