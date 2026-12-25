#include "cursiv/actions/LspDiagnostic.hpp"

#include <memory>
#include <string>
#include <utility>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

lsp::Diagnostic toLsp(const Diagnostic& diagnostic, const Document& document,
                      const Documents& documents) {
  const auto rangeIn = [](const Document& target, TextRange range) {
    return target.textDocument().rangeAt(range.begin, range.end, kNoCancel);
  };
  lsp::Diagnostic published;
  published.range = rangeIn(document, diagnostic.range);
  published.message = diagnostic.message;
  published.severity = diagnostic.severity;
  if (!diagnostic.source.empty())
    published.source = std::string(diagnostic.source);
  if (diagnostic.code) published.code = diagnostic.code->value;
  const auto& details = diagnostic.details.read();
  published.data = details.data;
  if (details.codeDescription.has_value())
    published.codeDescription = {.href = *details.codeDescription};
  if (!details.tags.empty()) published.tags = details.tags;
  // An empty uri means the document of the diagnostic.
  for (const DiagnosticRelatedInformation& row : details.relatedInformation) {
    const std::shared_ptr<Document> held =
        row.uri.empty() ? nullptr : documents.getDocument(row.uri);
    const Document* const target = row.uri.empty() ? &document : held.get();
    if (target == nullptr) continue;
    if (!published.relatedInformation) published.relatedInformation.emplace();
    published.relatedInformation->push_back(
        {.location = {target->uri, rangeIn(*target, row.range)},
         .message = row.message});
  }
  return published;
}

}  // namespace cursiv
