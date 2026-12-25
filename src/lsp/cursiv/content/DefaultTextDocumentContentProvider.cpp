#include "cursiv/content/DefaultTextDocumentContentProvider.hpp"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "cursiv/content/TextDocumentContentProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"

namespace cursiv {

DefaultTextDocumentContentProvider::DefaultTextDocumentContentProvider(
    const SharedCoreServices& shared, std::vector<std::string> schemes)
    : _shared(shared), _schemes(std::move(schemes)) {}

std::span<const std::string> DefaultTextDocumentContentProvider::schemes()
    const noexcept {
  return _schemes;
}

std::optional<lsp::TextDocumentContentResult>
DefaultTextDocumentContentProvider::provideTextDocumentContent(
    const lsp::TextDocumentContentParams& params,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!detail::isServed(this, params.uri)) return std::nullopt;
  const std::shared_ptr<Document> document =
      _shared.documents->getDocument(params.uri);
  if (document == nullptr) return std::nullopt;
  return lsp::TextDocumentContentResult{
      std::string(document->textDocument().getText())};
}

}  // namespace cursiv
