#include "cursiv/mcp/LspMcpService.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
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
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/RequestStates.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/text/FiledEdits.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace {

// Appends `uri:line:column-line:column 'text'`, 1-based.
void append_edit(std::string& out, const detail::FiledEdit& row) {
  out += row.uri;
  out += ':';
  detail::append_position(out, row.edit.range.start);
  out += '-';
  detail::append_position(out, row.edit.range.end);
  out += " '";
  out += row.edit.newText;
  out += "'\n";
}

// Appends `uri:line:column`, 1-based, the uri as the workspace names it.
void append_location(std::string& out, const std::string& uri,
                     const Position& at) {
  out += normalizeUri(uri);
  out += ':';
  detail::append_position(out, at);
}

// An outline prints this many levels below its top, then counts the rest.
constexpr std::size_t kMaxOutlineDepth = 16;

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

// Appends one outline row, two spaces a level: `name (detail)  line:column`,
// without the parentheses for no detail.
void append_symbol(std::string& out, std::size_t depth,
                   const lsp::DocumentSymbol& symbol) {
  out.append(2 * depth, ' ');
  out += symbol.name;
  if (symbol.detail && !symbol.detail->empty()) {
    out += " (";
    out += *symbol.detail;
    out += ')';
  }
  out += "  ";
  detail::append_position(out, symbol.selectionRange.start);
  out += '\n';
}

// `routeDocumentTool` that hands `body` the language and its provider in
// `slot`: a language without one answers `missing` as an error.
template <class Provider, class Body>
[[nodiscard]] McpToolResult route_provider_tool(
    SharedCoreServices& shared, const std::string& uri,
    ServiceRequirement RequestStates::* state, const CancellationToken& token,
    std::unique_ptr<const Provider> LspServices::* slot,
    std::string_view missing, Body body) {
  const auto text = [&](const Document& document) {
    const auto* const language =
        dynamic_cast<const LspServices*>(document.language);
    const Provider* const provider =
        language == nullptr ? nullptr : (language->*slot).get();
    if (provider == nullptr) throw std::runtime_error(std::string(missing));
    std::string out;
    body(document, *language, *provider, out);
    return out;
  };
  const RequestStates& states =
      dynamic_cast<const SharedLspServices&>(shared).requestStates;
  return routeDocumentTool(shared, uri, states.*state, text, token);
}

}  // namespace

LspMcpService::LspMcpService(SharedLspServices& shared,
                             McpServiceOptions options)
    : DefaultMcpService(shared, std::move(options)) {}

std::unique_ptr<McpServer> LspMcpService::createServer() const {
  std::unique_ptr<McpServer> server = DefaultMcpService::createServer();
  registerDocumentSymbolsTool(*server);
  registerReferencesTool(*server);
  registerHoverTool(*server);
  registerRenameTool(*server);
  registerFormatTool(*server);
  server->addInstructions(
      "Read a document's outline with 'document-symbols'; navigate with "
      "'references' and 'hover'; 'format' answers the whole document brought "
      "to the language's shape.");
  return server;
}

void LspMcpService::registerDocumentSymbolsTool(McpServer& server) const {
  server.registerTool(
      {.name = "document-symbols",
       .title = "Document Symbols",
       .description =
           "The outline of one document as the editor shows it: each symbol "
           "with the detail the language gives it and the position of its "
           "name, down to 16 levels below the top.",
       .inputSchema = toolObjectSchema(
           {{"file", "string", "absolute path or uri of the document"}})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        return route_provider_tool(
            shared, toolFileUri(arguments.object().at("file").string()),
            &RequestStates::documentSymbol, token,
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
                  append_symbol(out, depth, symbol);
                  if (!symbol.children || symbol.children->empty()) continue;
                  if (depth < kMaxOutlineDepth) {
                    self(self, *symbol.children, depth + 1);
                    continue;
                  }
                  out.append(2 * depth + 2, ' ');
                  out += "... ";
                  out += std::to_string(nested_count(*symbol.children, token));
                  out += " nested declaration(s) not shown\n";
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
           "Where the name at a position is used, its declaration included, "
           "as the editor's find references answers it: the first 200 places.",
       .inputSchema = toolPositionSchema()},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const McpToolPosition at = toolPosition(arguments);
        return route_provider_tool(
            shared, at.uri, &RequestStates::references, token,
            &LspServices::referencesProvider,
            "this language installs no references provider",
            [&](const Document& document, const LspServices&,
                const ReferencesProvider& provider, std::string& out) {
              const std::vector<lsp::Location> locations =
                  provider.findReferences(document, at.position,
                                          /*includeDeclaration=*/true, token);
              if (locations.empty()) {
                out = "nothing at this position resolves to a declaration";
                return;
              }
              out = "references, declaration included:\n";
              const std::size_t listed =
                  std::min(locations.size(), detail::kMaxToolLines);
              for (const auto& location : std::span(locations).first(listed)) {
                throwIfCancelled(token);
                append_location(out, location.uri, location.range.start);
                out += '\n';
              }
              detail::append_elided(out, locations.size() - listed,
                                    "reference(s)");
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
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const McpToolPosition at = toolPosition(arguments);
        return route_provider_tool(
            shared, at.uri, &RequestStates::hover, token,
            &LspServices::hoverProvider,
            "this language installs no hover provider",
            [&](const Document& document, const LspServices& language,
                const HoverProvider& provider, std::string& out) {
              const Position& position = at.position;
              // The declaration is go to definition's, when the language has
              // it.
              if (language.definitionProvider != nullptr)
                for (const lsp::LocationLink& link :
                     language.definitionProvider->getDefinition(
                         document, position, token)) {
                  throwIfCancelled(token);
                  out += "declared at ";
                  append_location(out, link.targetUri,
                                  link.targetSelectionRange.start);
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
  server.registerTool(
      {.name = "rename",
       .title = "Rename",
       .description =
           "The text edits the language's rename makes for the name at a "
           "position, each with its own new text, as the editor's rename "
           "answers them. Nothing is applied: apply the edits yourself. A "
           "name the language refuses is an error that says why.",
       .inputSchema =
           toolPositionSchema({{"newName", "string", "the replacement name"}})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const McpToolPosition at = toolPosition(arguments);
        const std::string& newName = arguments.object().at("newName").string();
        return route_provider_tool(
            shared, at.uri, &RequestStates::rename, token,
            &LspServices::renameProvider,
            "this language installs no rename provider",
            [&](const Document& document, const LspServices&,
                const RenameProvider& provider, std::string& out) {
              const std::optional<lsp::WorkspaceEdit> edit =
                  provider.rename(document, at.position, newName, token);
              const detail::FiledEdits filed =
                  edit ? detail::filed_edits(*edit, token)
                       : detail::FiledEdits{};
              if (filed.skipped)
                throw std::runtime_error(
                    "the rename holds a snippet or a file operation, which "
                    "this tool cannot list");
              if (filed.rows.empty()) {
                out = "nothing to rename at this position";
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
  server.registerTool(
      {.name = "format",
       .title = "Format Document",
       .description =
           "The whole document reformatted to the language's shape, or as it "
           "is when it has a syntax error, answered as the FULL new text -- "
           "nothing is applied to the workspace. A language without a "
           "formatter refuses.",
       .inputSchema = toolObjectSchema(
           {{"file", "string", "absolute path or uri of the document"},
            {"tabSize", "integer", "spaces per level (default 2)", false, 1},
            {"insertSpaces", "boolean",
             "spaces rather than tabs (default true)", false}})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const JsonValue* const tabSize = arguments.field("tabSize");
        const JsonValue* const spaces = arguments.field("insertSpaces");
        return route_provider_tool(
            shared, toolFileUri(arguments.object().at("file").string()),
            &RequestStates::formatting, token, &LspServices::formatter,
            "this language installs no formatter",
            [&](const Document& document, const LspServices&,
                const Formatter& formatter, std::string& out) {
              lsp::DocumentFormattingParams params;
              params.textDocument.uri = document.uri;
              params.options.tabSize =
                  tabSize ? static_cast<std::uint32_t>(tabSize->number()) : 2;
              params.options.insertSpaces = !spaces || spaces->boolean();
              out = TextDocument::applyEdits(
                  document.textDocument(),
                  formatter.formatDocument(document, params, token), token);
            });
      });
}

}  // namespace cursiv
