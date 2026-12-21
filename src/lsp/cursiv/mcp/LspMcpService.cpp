#include "cursiv/mcp/LspMcpService.hpp"

#include <lsp/json/json.h>
#include <lsp/types.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/McpServer.hpp"
#include "cursiv/McpToolKit.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/navigation/ReferencesProvider.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/text/FiledEdits.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace json = lsp::json;

namespace {

// Appends `uri:line:column-line:column 'text'`, 1-based.
void append_edit(std::string& out, const detail::FiledEdit& row) {
  out += row.uri;
  out += ':';
  detail::append_position(out, fromLsp(row.edit->range.start));
  out += '-';
  detail::append_position(out, fromLsp(row.edit->range.end));
  out += " '";
  out += row.edit->newText;
  out += "'\n";
}

// Appends `uri:line:column`, 1-based, the uri as the workspace names it.
void append_location(std::string& out, const lsp::DocumentUri& uri,
                     const lsp::Position& at) {
  out += normalizeUri(uri.toString());
  out += ':';
  detail::append_position(out, fromLsp(at));
}

// How many symbols `symbols` holds, at every depth.
[[nodiscard]] std::size_t nested_count(
    const std::vector<lsp::DocumentSymbol>& symbols,
    const CancellationToken& token) {
  std::size_t count = symbols.size();
  for (const lsp::DocumentSymbol& symbol : symbols) {
    throwIfCancelled(token);
    if (symbol.children) count += nested_count(*symbol.children, token);
  }
  return count;
}

// `routeDocumentTool` that hands `body` the language and its provider in
// `slot`: a language without one answers `missing` as an error.
template <class Provider, class Body>
[[nodiscard]] McpToolResult route_provider_tool(
    SharedCoreServices& shared, const std::string& uri,
    ServiceRequirement requirement, const CancellationToken& token,
    std::unique_ptr<const Provider> LspServices::* slot,
    std::string_view missing, Body body) {
  return routeDocumentTool(
      shared, uri, requirement, token,
      [&](const Document& document, const CoreServices& language,
          std::string& out) {
        const auto* const lspLanguage =
            dynamic_cast<const LspServices*>(&language);
        const Provider* const provider =
            lspLanguage == nullptr ? nullptr : (lspLanguage->*slot).get();
        if (provider == nullptr) throw std::runtime_error(std::string(missing));
        body(document, *lspLanguage, *provider, out);
      });
}

}  // namespace

LspMcpService::LspMcpService(SharedLspServices& shared,
                             McpServiceOptions options)
    : DefaultMcpService(shared, std::move(options)) {}

std::unique_ptr<McpServer> LspMcpService::createServer() const {
  std::unique_ptr<McpServer> server = DefaultMcpService::createServer();
  registerFormatTool(*server);
  server->addInstructions(
      "'format' answers the whole document brought to the language's shape.");
  return server;
}

void LspMcpService::registerDocumentSymbolsTool(McpServer& server) const {
  json::Object properties;
  properties["file"] =
      toolProperty("string", "path or file:// uri of the document");
  json::Array required;
  required.emplace_back(json::String("file"));
  server.registerTool(
      {.name = "document-symbols",
       .title = "Document Symbols",
       .description =
           "The outline of one document as the editor shows it: each symbol "
           "with the detail the language gives it and its position, down to "
           "16 levels below the top.",
       .inputSchema =
           toolObjectSchema(std::move(properties), std::move(required))},
      [&shared = sharedServices](const json::Value& arguments,
                                 const CancellationToken& token) {
        const json::Value* const file = toolArgument(arguments, "file");
        if (file == nullptr || !file->isString())
          throw std::invalid_argument("'file' names the document");
        return route_provider_tool(
            shared, toolFileUri(file->string()), DocumentState::Parsed, token,
            &LspServices::documentSymbolProvider,
            "this language installs no document symbol provider",
            [&](const Document& document, const LspServices&,
                const DocumentSymbolProvider& provider, std::string& out) {
              const auto print =
                  [&](auto&& self,
                      const std::vector<lsp::DocumentSymbol>& level,
                      std::size_t depth) -> void {
                for (const lsp::DocumentSymbol& symbol : level) {
                  throwIfCancelled(token);
                  detail::append_outline_row(
                      out, depth, symbol.name,
                      symbol.detail ? std::string_view(*symbol.detail)
                                    : std::string_view{},
                      fromLsp(symbol.range.start));
                  if (!symbol.children || symbol.children->empty()) continue;
                  if (depth == detail::kMaxOutlineDepth)
                    detail::append_outline_cut(
                        out, depth, nested_count(*symbol.children, token));
                  else
                    self(self, *symbol.children, depth + 1);
                }
              };
              print(print, provider.getSymbols(document, token), 0);
              if (out.empty()) out = "this document declares no symbol";
            });
      });
}

void LspMcpService::registerReferencesTool(McpServer& server) const {
  server.registerTool(
      {.name = "references",
       .title = "Find References",
       .description =
           "Every place the language's find references lists for the name at "
           "a position, declaration included, as the editor answers it.",
       .inputSchema = toolPositionSchema()},
      [&shared = sharedServices](const json::Value& arguments,
                                 const CancellationToken& token) {
        const McpToolPosition at = toolPosition(arguments);
        return route_provider_tool(
            shared, at.uri, WorkspaceState::kIndexedReferences, token,
            &LspServices::referencesProvider,
            "this language installs no references provider",
            [&](const Document& document, const LspServices&,
                const ReferencesProvider& provider, std::string& out) {
              const std::vector<lsp::Location> locations =
                  provider.findReferences(document, {at.line, at.column},
                                          /*includeDeclaration=*/true, token);
              if (locations.empty()) {
                out = "nothing at this position resolves to a declaration";
                return;
              }
              out = "references, declaration included:\n";
              for (const lsp::Location& location : locations) {
                throwIfCancelled(token);
                append_location(out, location.uri, location.range.start);
                out += '\n';
              }
            });
      });
}

void LspMcpService::registerHoverTool(McpServer& server) const {
  server.registerTool(
      {.name = "hover",
       .title = "Hover",
       .description =
           "Where the editor's go to definition leads from a position, then "
           "the hover the language shows there: the documentation, and a "
           "type when the language writes one.",
       .inputSchema = toolPositionSchema()},
      [&shared = sharedServices](const json::Value& arguments,
                                 const CancellationToken& token) {
        const McpToolPosition at = toolPosition(arguments);
        return route_provider_tool(
            shared, at.uri, DocumentState::Linked, token,
            &LspServices::hoverProvider,
            "this language installs no hover provider",
            [&](const Document& document, const LspServices& language,
                const HoverProvider& provider, std::string& out) {
              const lsp::Position position{at.line, at.column};
              // The declaration is go to definition's, when the language has
              // it.
              if (language.definitionProvider != nullptr)
                if (const auto links =
                        language.definitionProvider->getDefinition(
                            document, position, token))
                  for (const lsp::LocationLink& link : *links) {
                    throwIfCancelled(token);
                    out += "declared at ";
                    append_location(out, link.targetUri,
                                    link.targetRange.start);
                    out += '\n';
                  }
              if (const std::optional<lsp::Hover> hover =
                      provider.getHoverContent(document, position, token)) {
                const auto* const markup =
                    std::get_if<lsp::MarkupContent>(&hover->contents);
                if (markup == nullptr)
                  throw std::runtime_error(
                      "the hover is a deprecated MarkedString, which this "
                      "tool cannot read");
                out += markup->value;
                out += '\n';
              }
              if (out.empty())
                out = "the language shows nothing at this position";
            });
      });
}

void LspMcpService::registerRenameTool(McpServer& server) const {
  json::Value schema = toolPositionSchema();
  schema.object().get("properties").object()["newName"] =
      toolProperty("string", "the replacement name");
  schema.object().get("required").array().emplace_back("newName");
  server.registerTool(
      {.name = "rename",
       .title = "Rename",
       .description =
           "The text edits the language's rename makes for the name at a "
           "position, each with its own new text, as the editor's rename "
           "answers them. Nothing is applied: apply the edits yourself. A "
           "name the language refuses gives no edit.",
       .inputSchema = std::move(schema)},
      [&shared = sharedServices](const json::Value& arguments,
                                 const CancellationToken& token) {
        const McpToolPosition at = toolPosition(arguments);
        const json::Value* const newName = toolArgument(arguments, "newName");
        if (newName == nullptr || !newName->isString())
          throw std::invalid_argument("'newName' is the replacement");
        return route_provider_tool(
            shared, at.uri, WorkspaceState::kIndexedReferences, token,
            &LspServices::renameProvider,
            "this language installs no rename provider",
            [&](const Document& document, const LspServices&,
                const RenameProvider& provider, std::string& out) {
              const std::optional<lsp::WorkspaceEdit> edit = provider.rename(
                  document, {at.line, at.column}, newName->string(), token);
              const detail::FiledEdits filed =
                  edit ? detail::filed_edits(*edit, token)
                       : detail::FiledEdits{};
              if (filed.skipped)
                throw std::runtime_error(
                    "the rename holds a snippet or a file operation, which "
                    "this tool cannot list");
              if (filed.rows.empty()) {
                out =
                    "nothing to rename at this position, or the language "
                    "refuses the new name";
                return;
              }
              out =
                  "edits, at positions in the current text (1-based, "
                  "end-exclusive):\n";
              for (const detail::FiledEdit& row : filed.rows) {
                throwIfCancelled(token);
                append_edit(out, row);
              }
            });
      });
}

void LspMcpService::registerFormatTool(McpServer& server) const {
  json::Object properties;
  properties["file"] =
      toolProperty("string", "path or file:// uri of the document");
  properties["tabSize"] =
      detail::positive_integer_property("spaces per level (default 2)");
  properties["insertSpaces"] =
      toolProperty("boolean", "spaces rather than tabs (default true)");
  json::Array required;
  required.emplace_back(json::String("file"));
  server.registerTool(
      {.name = "format",
       .title = "Format Document",
       .description =
           "The whole document reformatted to the language's shape, answered "
           "as the FULL new text -- nothing is applied to the workspace. "
           "A language without a formatter refuses.",
       .inputSchema =
           toolObjectSchema(std::move(properties), std::move(required))},
      [&shared = sharedServices](const json::Value& arguments,
                                 const CancellationToken& token) {
        const json::Value* const file = toolArgument(arguments, "file");
        if (file == nullptr || !file->isString())
          throw std::invalid_argument("'file' names the document");
        const json::Value* tabSize = toolArgument(arguments, "tabSize");
        const auto width = tabSize ? detail::tool_integer(tabSize, 1) : 2;
        if (!width.has_value())
          throw std::invalid_argument(
              "'tabSize' must be a positive 32-bit integer");
        const json::Value* spaces = toolArgument(arguments, "insertSpaces");
        if (spaces && !spaces->isBoolean())
          throw std::invalid_argument("'insertSpaces' must be a boolean");
        return route_provider_tool(
            shared, toolFileUri(file->string()), DocumentState::Parsed, token,
            &LspServices::formatter, "this language installs no formatter",
            [&](const Document& document, const LspServices&,
                const Formatter& formatter, std::string& out) {
              lsp::DocumentFormattingParams params;
              params.textDocument.uri = lsp::DocumentUri::parse(document.uri);
              params.options.tabSize = static_cast<lsp::Uint>(*width);
              params.options.insertSpaces = !spaces || spaces->boolean();
              auto edits = formatter.formatDocument(document, params, token);
              std::vector<TextEdit> converted;
              converted.reserve(edits.size());
              for (lsp::TextEdit& edit : edits) {
                throwIfCancelled(token);
                converted.emplace_back(fromLsp(edit.range),
                                       std::move(edit.newText));
              }
              out = TextDocument::applyEdits(document.textDocument(), converted,
                                             token);
            });
      });
}

}  // namespace cursiv
