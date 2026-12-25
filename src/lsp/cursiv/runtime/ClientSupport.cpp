#include "cursiv/runtime/ClientSupport.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/protocol/Types.hpp"

namespace cursiv::detail {
namespace {

// Whether a client's `resolveSupport` lets it ask for `property` later.
bool resolves_later(const auto& support, std::string_view property) {
  return support.has_value() &&
         std::ranges::find(support->properties, property) !=
             support->properties.end();
}

// The first format the protocol knows is the one the client prefers.
bool prefers_markdown(const std::optional<std::vector<std::string>>& formats) {
  if (formats)
    for (const std::string& format : *formats)
      if (std::ranges::find(lsp::MarkupKind::kValues, format) !=
          lsp::MarkupKind::kValues.end())
        return format == lsp::MarkupKind::Markdown;
  return false;
}

}  // namespace

ClientSupport client_support(const lsp::InitializeParams& params) {
  ClientSupport client;
  if (const auto& workspace = params.capabilities.workspace) {
    client.versionedEdits =
        workspace->workspaceEdit &&
        workspace->workspaceEdit->documentChanges.value_or(false);
    client.resolvesSymbolRanges =
        workspace->symbol &&
        resolves_later(workspace->symbol->resolveSupport, "location.range");
  }
  if (!params.capabilities.textDocument.has_value()) return client;
  const auto& text = *params.capabilities.textDocument;
  const auto links = [](const auto& navigation) {
    return navigation && navigation->linkSupport.value_or(false);
  };
  client.definitionLinks = links(text.definition);
  client.declarationLinks = links(text.declaration);
  client.typeDefinitionLinks = links(text.typeDefinition);
  client.implementationLinks = links(text.implementation);
  client.hierarchicalSymbols =
      text.documentSymbol &&
      text.documentSymbol->hierarchicalDocumentSymbolSupport.value_or(false);
  client.markdownHover =
      text.hover && prefers_markdown(text.hover->contentFormat);
  client.markdownCompletion =
      text.completion && text.completion->completionItem &&
      prefers_markdown(text.completion->completionItem->documentationFormat);
  if (text.codeAction) {
    client.codeActionLiterals =
        text.codeAction->codeActionLiteralSupport.has_value();
    // An edit is deferred only to a client that gives `data` back.
    client.resolvesActionEdits =
        text.codeAction->dataSupport.value_or(false) &&
        resolves_later(text.codeAction->resolveSupport, "edit");
  }
  client.resolvesLensCommands =
      text.codeLens && resolves_later(text.codeLens->resolveSupport, "command");
  return client;
}

}  // namespace cursiv::detail
