// The LSP MCP service over the workspace fixture: the tools the language's
// editor providers answer, and format.

#include "cursiv/mcp/LspMcpService.hpp"

#include <cstddef>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/DefaultMcpService.hpp"
#include "cursiv/McpServer.hpp"
#include "cursiv/McpToolKit.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/navigation/ReferencesProvider.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/runtime/RequestStates.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "docg/generated/DocG/Module.hpp"
#include "support/Mcp.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/lsp/LspModule.hpp"

namespace lsp = cursiv::lsp;

namespace {

using support::Answer;
using support::at;
using support::call_tool;
using support::contains;
using support::fails;
using support::result_of;
using support::says;

}  // namespace

namespace {

constexpr std::string_view kUri = "file:///w/messy.ws";
constexpr std::string_view kFile = R"({"file":"file:///w/messy.ws"})";
using support::kMessy;

struct World {
  ws::WorkspaceLanguage services = ws::create_lsp_services();
  cursiv::LspMcpService service{*services.shared, {"test-lsp-mcp", "0"}};

  World() { support::build(*services.shared, {{kUri, kMessy}}); }

  cursiv::McpServer server() const {
    return std::move(*service.createServer());
  }
};

World& world() {
  static World w;
  return w;
}

void the_lsp_service_extends_the_default_set() {
  const auto server = world().server();
  const std::string tools =
      cursiv::JsonValue(result_of(server, "tools/list")).toJsonString();
  for (const std::string_view tool : {"document-symbols", "references", "hover",
                                      "rename", "format", "get-diagnostics"})
    CHECK(contains(tools, '"' + std::string(tool) + '"'));
  const std::string instructions =
      result_of(server, "server/discover").at("instructions").string();
  CHECK(contains(instructions, "'format'"));
  CHECK(contains(instructions, "'validate'"));
}

void format_answers_the_shaped_text() {
  const auto server = world().server();
  const Answer shaped = call_tool(server, "format", kFile);
  CHECK(says(shaped, "entity Person {\n  name: String\n  age: String\n}"));
  CHECK(!contains(shaped.text, "name   :"));
  CHECK(call_tool(server, "format", R"({"file":"file:///w/none.ws"})").isError);
}

// The formatter is asked as the editor asks it: the parameters name the
// document they format, and carry the indentation the call asked for.
void format_names_the_document_to_the_formatter() {
  struct Recording final : cursiv::Formatter {
    std::string* seen;
    std::uint32_t* tabSize;
    Recording(std::string* into, std::uint32_t* tabInto)
        : seen(into), tabSize(tabInto) {}
    [[nodiscard]] std::vector<cursiv::TextEdit> formatDocument(
        const cursiv::Document&, const lsp::DocumentFormattingParams& params,
        const cursiv::CancellationToken&) const override {
      *seen = params.textDocument.uri;
      *tabSize = params.options.tabSize;
      return {};
    }
    [[nodiscard]] std::vector<cursiv::TextEdit> formatDocumentRange(
        const cursiv::Document&, const lsp::DocumentRangeFormattingParams&,
        const cursiv::CancellationToken&) const override {
      return {};
    }
  };
  World own;
  std::string seen;
  std::uint32_t tabSize = 0;
  own.services.language.formatter =
      std::make_unique<Recording>(&seen, &tabSize);
  const auto server = own.server();
  CHECK(!call_tool(server, "format", kFile).isError);
  CHECK(seen == kUri);
  CHECK(tabSize == 2);
  const auto formatted = [&](const std::string& option) {
    return call_tool(server, "format",
                     R"({"file":"file:///w/messy.ws",)" + option + "}");
  };
  CHECK(!formatted(R"("tabSize":4.0)").isError);
  CHECK(tabSize == 4);
  for (const std::string option :
       {R"("tabSize":0)", R"("tabSize":2.5)", R"("insertSpaces":"yes")"}) {
    seen.clear();
    CHECK(formatted(option).isError);
    CHECK(seen.empty());
  }
}

// The rename tool lists the edits of the language's rename provider, as an
// editor reads them.
void rename_answers_the_language_rename_provider() {
  struct Recording final : cursiv::RenameProvider {
    cursiv::Position* seen;
    explicit Recording(cursiv::Position* into) : seen(into) {}
    [[nodiscard]] std::optional<cursiv::Range> prepareRename(
        const cursiv::Document&, cursiv::Position,
        const cursiv::CancellationToken&) const override {
      return std::nullopt;
    }
    [[nodiscard]] std::optional<lsp::WorkspaceEdit> rename(
        const cursiv::Document& document, cursiv::Position position,
        std::string_view newName,
        const cursiv::CancellationToken&) const override {
      *seen = position;
      if (newName == "nothing") return std::nullopt;
      if (newName == "refused") throw cursiv::RequestError("not a name here");
      const auto uri = document.uri;
      cursiv::TextEdit qualified{{{4, 13}, {4, 19}},
                                 "pkg." + std::string(newName)};
      lsp::AnnotatedTextEdit declaration;
      declaration.range = {{0, 9}, {0, 15}};
      declaration.newText = std::string(newName);
      lsp::WorkspaceEdit edit;
      if (newName == "Created") {
        lsp::CreateFile create;
        create.uri = uri;
        edit.documentChanges.emplace().emplace_back(std::move(create));
      } else if (newName == "Snippet") {
        lsp::TextDocumentEdit rows;
        rows.textDocument.uri = uri;
        rows.edits.emplace_back(
            lsp::SnippetTextEdit{.range = declaration.range});
        edit.documentChanges.emplace().emplace_back(std::move(rows));
      } else if (newName == "Inserted") {
        auto& rows = edit.changes.emplace()[uri];
        for (int i = 0; i < 32; ++i)
          rows.push_back({{{0, 0}, {0, 0}}, "i" + std::to_string(i) + ";"});
      } else if (newName == "Versioned") {
        lsp::TextDocumentEdit rows;
        rows.textDocument.uri = uri;
        rows.edits.emplace_back(std::move(qualified));
        rows.edits.emplace_back(std::move(declaration));
        lsp::TextDocumentEdit other;
        other.textDocument.uri = "file:///w/a~b.ws";
        other.edits.emplace_back(cursiv::TextEdit{{{2, 0}, {2, 1}}, "other"});
        auto& changes = edit.documentChanges.emplace();
        changes.emplace_back(std::move(rows));
        changes.emplace_back(std::move(other));
        edit.changes.emplace()[uri].push_back({{{2, 0}, {2, 1}}, "ignored"});
      } else {
        auto& rows = edit.changes.emplace()[uri];
        rows.push_back(std::move(qualified));
        rows.push_back({declaration.range, declaration.newText});
      }
      return edit;
    }
  };
  World own;
  cursiv::Position seen{};
  own.services.language.renameProvider = std::make_unique<Recording>(&seen);
  const auto server = own.server();
  const auto rename = [&](std::string_view newName) {
    return call_tool(
        server, "rename",
        R"({"file":"file:///w/messy.ws","line":1,"column":10,"newName":")" +
            std::string(newName) + R"("})");
  };
  for (const std::string_view newName : {"Human", "Versioned"}) {
    const Answer answer = rename(newName);
    CHECK(seen.line == 0 && seen.character == 9);
    CHECK(says(answer, "file:///w/messy.ws:1:10-1:16 '" + std::string(newName) +
                           "'\nfile:///w/messy.ws:5:14-5:20 'pkg." +
                           std::string(newName) + "'\n"));
    CHECK(!contains(answer.text, "ignored"));
  }
  // Sorted by document first, each named as the workspace names it.
  CHECK(says(rename("Versioned"),
             "file:///w/a~b.ws:3:1-3:2 'other'\nfile:///w/messy.ws"));
  std::string inserted;
  for (int i = 0; i < 32; ++i)
    inserted += "file:///w/messy.ws:1:1-1:1 'i" + std::to_string(i) + ";'\n";
  CHECK(says(rename("Inserted"), inserted));
  CHECK(rename("nothing") == Answer{"nothing to rename at this position"});
  CHECK(rename("refused") == Answer{"not a name here", true});
  CHECK(fails(rename("Created"), "file operation"));
  CHECK(fails(rename("Snippet"), "snippet"));
  own.services.language.renameProvider.reset();
  CHECK(fails(rename("Human"), "installs no rename provider"));
}

// The references tool lists the places the language's references provider
// gives, declaration included, as the editor lists them.
void references_answer_the_language_references_provider() {
  struct Recording final : cursiv::ReferencesProvider {
    cursiv::Position* seen;
    bool* declaration;
    Recording(cursiv::Position* at, bool* included)
        : seen(at), declaration(included) {}
    [[nodiscard]] std::vector<lsp::Location> findReferences(
        const cursiv::Document& document, cursiv::Position position,
        bool includeDeclaration,
        const cursiv::CancellationToken&) const override {
      *seen = position;
      *declaration = includeDeclaration;
      if (position.line != 0) return {};
      return {{document.uri, {{0, 9}, {0, 15}}},
              {"file:///w/a~b.ws", {{2, 0}, {2, 1}}}};
    }
  };
  World own;
  cursiv::Position seen{};
  bool declaration = false;
  own.services.language.referencesProvider =
      std::make_unique<Recording>(&seen, &declaration);
  const auto server = own.server();
  CHECK(call_tool(server, "references", at(kUri, 1, 10)) ==
        Answer{"references, declaration included:\nfile:///w/messy.ws:1:10\n"
               "file:///w/a~b.ws:3:1\n"});
  CHECK(seen.line == 0 && seen.character == 9);
  CHECK(declaration);
  CHECK(says(call_tool(server, "references", at(kUri, 3, 1)), "resolves to"));
  own.services.language.referencesProvider.reset();
  CHECK(fails(call_tool(server, "references", at(kUri, 1, 10)),
              "installs no references provider"));
}

// The hover tool shows where the language's go to definition leads, then the
// language's hover text.
void hover_answers_the_language_hover_and_definition() {
  struct Hovering final : cursiv::HoverProvider {
    cursiv::Position* seen;
    explicit Hovering(cursiv::Position* into) : seen(into) {}
    [[nodiscard]] std::optional<lsp::Hover> getHoverContent(
        const cursiv::Document&, cursiv::Position position,
        const cursiv::CancellationToken&) const override {
      *seen = position;
      lsp::Hover hover;
      if (position.line == 0)
        hover.contents = lsp::MarkupContent{.value = "the **Person** entity"};
      else if (position.line == 1)
        hover.contents = lsp::MarkedString(std::string("plain"));
      else
        return std::nullopt;
      return hover;
    }
  };
  struct Defining final : cursiv::DefinitionProvider {
    [[nodiscard]] std::vector<lsp::LocationLink> getDefinition(
        const cursiv::Document&, cursiv::Position position,
        const cursiv::CancellationToken&) const override {
      if (position.line != 0) return {};
      return {{.targetUri = "file:///w/a~b.ws",
               .targetRange = {{4, 0}, {4, 19}},
               .targetSelectionRange = {{4, 9}, {4, 15}}}};
    }
  };
  World own;
  cursiv::Position seen{};
  own.services.language.hoverProvider = std::make_unique<Hovering>(&seen);
  own.services.language.definitionProvider = std::make_unique<Defining>();
  const auto server = own.server();
  const auto hovered = [&](std::size_t line, std::size_t column) {
    return call_tool(server, "hover", at(kUri, line, column));
  };
  CHECK(hovered(1, 10) ==
        Answer{"declared at file:///w/a~b.ws:5:10\nthe **Person** entity\n"});
  CHECK(seen.line == 0 && seen.character == 9);
  CHECK(hovered(3, 1) == Answer{"the language shows nothing at this position"});
  CHECK(fails(hovered(2, 1), "MarkedString"));
  own.services.language.definitionProvider.reset();
  CHECK(hovered(1, 10) == Answer{"the **Person** entity\n"});
  own.services.language.hoverProvider.reset();
  CHECK(fails(hovered(1, 10), "installs no hover provider"));
}

// The document-symbols tool prints the outline of the language's document
// symbol provider, with the detail it gives each symbol, cut 16 levels down.
void document_symbols_answer_the_language_outline() {
  struct Outlining final : cursiv::DocumentSymbolProvider {
    std::string* seen;
    const bool* none;
    Outlining(std::string* into, const bool* empty) : seen(into), none(empty) {}
    [[nodiscard]] std::vector<lsp::DocumentSymbol> getSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken&) const override {
      *seen = document.uri;
      if (*none) return {};
      lsp::DocumentSymbol person{.name = "Person",
                                 .range = {{0, 0}, {3, 1}},
                                 .selectionRange = {{0, 9}, {0, 15}},
                                 .detail = "entity"};
      auto& members = person.children.emplace();
      members.push_back({.name = "name",
                         .range = {{1, 0}, {1, 14}},
                         .selectionRange = {{1, 0}, {1, 4}},
                         .detail = "String"});
      members.push_back({.name = "age",
                         .range = {{2, 5}, {2, 15}},
                         .selectionRange = {{2, 5}, {2, 8}}});
      const cursiv::Range link{{4, 0}, {4, 1}};
      lsp::DocumentSymbol chain{
          .name = "k", .range = link, .selectionRange = link};
      for (int i = 1; i < 20; ++i) {
        lsp::DocumentSymbol outer{
            .name = "k", .range = link, .selectionRange = link};
        outer.children.emplace().push_back(std::move(chain));
        chain = std::move(outer);
      }
      return {std::move(person), std::move(chain)};
    }
  };
  World own;
  std::string seen;
  bool none = false;
  own.services.language.documentSymbolProvider =
      std::make_unique<Outlining>(&seen, &none);
  const auto server = own.server();
  std::string chain;
  for (std::size_t depth = 0; depth <= 16; ++depth)
    chain += std::string(2 * depth, ' ') + "k  5:1\n";
  chain += std::string(34, ' ') + "... 3 nested declaration(s) not shown\n";
  CHECK(call_tool(server, "document-symbols", kFile) ==
        Answer{"Person (entity)  1:10\n  name (String)  2:1\n  age  3:6\n" +
               chain});
  CHECK(seen == kUri);
  none = true;
  CHECK(call_tool(server, "document-symbols", kFile) ==
        Answer{"this document declares no symbol"});
  own.services.language.documentSymbolProvider.reset();
  CHECK(fails(call_tool(server, "document-symbols", kFile),
              "installs no document symbol provider"));
}

// The tools read a document where the language's `requestStates` say, as the
// editor's requests do: at `Validated`, one that is only linked is refused.
void the_tools_read_at_the_requested_state() {
  World own;
  auto& shared = *own.services.shared;
  shared.workspaceLock->write([&](const cursiv::CancellationToken&) {
    shared.documentBuilder->resetToState(
        *shared.documents->getDocument(kUri),
        cursiv::DocumentState::IndexedReferences);
  });
  const auto server = own.server();
  const auto refused = [&server] {
    std::string tools;
    for (const auto& [tool, more] :
         {std::pair<std::string, std::string>{"document-symbols", ""},
          {"references", R"(,"line":1,"column":10)"},
          {"hover", R"(,"line":1,"column":10)"},
          {"rename", R"(,"line":1,"column":10,"newName":"Someone")"},
          {"format", ""}})
      if (fails(call_tool(server, tool,
                          R"({"file":"file:///w/messy.ws")" + more + "}"),
                "never reached the state"))
        tools += tool + ' ';
    return tools;
  };
  CHECK(refused().empty());
  cursiv::RequestStates& states = shared.requestStates;
  states.documentSymbol = states.references = states.hover = states.rename =
      states.formatting = cursiv::DocumentState::Validated;
  CHECK(refused() == "document-symbols references hover rename format ");
}

// The outline nests each name under its nearest named ancestor, through
// containers that have none.
void document_symbols_nest_through_unnamed_containers() {
  support::World<cursiv::SharedLspServices> own;
  (void)support::add_language<cursiv::LspServices>(
      own.shared, {"doc", {".doc"}, {}}, fdoc::generated::DocG::createParser(),
      fdoc::generated::DocG::createAstReflection());
  (void)support::built(own.shared, "file:///w/n.doc",
                       R"({"a": {"b": 1}, "c": [{"d": 2}]})");
  const cursiv::LspMcpService service(own.shared, {"test-lsp-mcp", "0"});
  CHECK(call_tool(*service.createServer(), "document-symbols",
                  R"({"file":"file:///w/n.doc"})") ==
        Answer{"\"a\"  1:2\n  \"b\"  1:8\n\"c\"  1:17\n  \"d\"  1:24\n"});
}

// With the default providers, the tools answer what the editor shows.
void the_default_providers_answer_as_the_editor() {
  const auto server = world().server();
  CHECK(call_tool(server, "document-symbols", kFile) ==
        Answer{"Person  1:10\n  name  2:1\n  age  3:6\nString  5:14\n"});
  CHECK(call_tool(server, "hover", at(kUri, 2, 9)) ==
        Answer{"declared at file:///w/messy.ws:5:14\n"});
  const Answer references = call_tool(server, "references", at(kUri, 2, 9));
  CHECK(says(references, "file:///w/messy.ws:5:14\n"));
  CHECK(says(references, "file:///w/messy.ws:2:9\n"));
  CHECK(says(references, "file:///w/messy.ws:3:10\n"));
  // The position given for a declaration is one the other tools take.
  CHECK(says(call_tool(server, "symbols", R"({"query":"String"})"),
             "file:///w/messy.ws:5:14\n"));
  CHECK(call_tool(server, "references", at(kUri, 5, 14)) == references);
  CHECK(
      call_tool(
          server, "rename",
          R"({"file":"file:///w/messy.ws","line":5,"column":14,"newName":"T"})") ==
      Answer{"edits, at positions in the current text (1-based, "
             "end-exclusive):\n"
             "file:///w/messy.ws:2:9-2:15 'T'\n"
             "file:///w/messy.ws:3:10-3:16 'T'\n"
             "file:///w/messy.ws:5:14-5:20 'T'\n"});
  // The rename is answered, not applied.
  CHECK(call_tool(server, "text-document-content", kFile) ==
        Answer{std::string(kMessy)});
}

// The `file` argument, as a uri.
std::string file_argument(const cursiv::JsonValue& arguments) {
  return cursiv::toolFileUri(arguments.object().at("file").string());
}

// What a language project does: subclass, add its own tools with the public
// kit, and silence a default one by overriding its register method. A tool
// that reads every document's index waits for the whole workspace.
struct BlogMcpService final : cursiv::LspMcpService {
  using cursiv::LspMcpService::LspMcpService;

  [[nodiscard]] std::unique_ptr<cursiv::McpServer> createServer()
      const override {
    std::unique_ptr<cursiv::McpServer> server =
        cursiv::LspMcpService::createServer();
    const cursiv::JsonValue schema = cursiv::toolObjectSchema(
        {{"file", "string", "absolute path or uri of the document"}});
    server->registerTool(
        {.name = "byte-count",
         .title = "Byte Count",
         .description = "how many bytes a document holds",
         .inputSchema = schema},
        [&shared = sharedServices](const cursiv::JsonValue& arguments,
                                   const cursiv::CancellationToken& token) {
          return cursiv::routeDocumentTool(
              shared, file_argument(arguments), cursiv::DocumentState::Parsed,
              [](const cursiv::Document& document) {
                return std::to_string(
                           document.textDocument().getText().size()) +
                       " byte(s)";
              },
              token);
        });
    server->registerTool(
        {.name = "workspace-indexed",
         .title = "Workspace Indexed",
         .description = "whether every document's references are indexed",
         .inputSchema = schema},
        [&shared = sharedServices](const cursiv::JsonValue& arguments,
                                   const cursiv::CancellationToken& token) {
          return cursiv::routeDocumentTool(
              shared, file_argument(arguments),
              cursiv::wholeWorkspace(cursiv::DocumentState::IndexedReferences),
              [&](const cursiv::Document&) -> std::string {
                return shared.workspaceLock->publishedState() >=
                               cursiv::DocumentState::IndexedReferences
                           ? "indexed"
                           : "not indexed";
              },
              token);
        });
    return server;
  }

  void registerRenameTool(cursiv::McpServer&) const override {}
};

void a_language_extends_and_prunes_the_set() {
  const BlogMcpService service(*world().services.shared, {"blog-mcp", "0"});
  const auto server = service.createServer();
  const std::string tools =
      cursiv::JsonValue(result_of(*server, "tools/list")).toJsonString();
  CHECK(contains(tools, "byte-count"));
  CHECK(contains(tools, "\"format\""));
  CHECK(!contains(tools, "rename"));
  CHECK(call_tool(*server, "byte-count", kFile) ==
        Answer{std::to_string(kMessy.size()) + " byte(s)"});
  CHECK(call_tool(*server, "workspace-indexed", kFile) == Answer{"indexed"});
}

}  // namespace

int main() {
  the_lsp_service_extends_the_default_set();
  format_answers_the_shaped_text();
  format_names_the_document_to_the_formatter();
  rename_answers_the_language_rename_provider();
  references_answer_the_language_references_provider();
  hover_answers_the_language_hover_and_definition();
  document_symbols_answer_the_language_outline();
  the_tools_read_at_the_requested_state();
  document_symbols_nest_through_unnamed_containers();
  the_default_providers_answer_as_the_editor();
  a_language_extends_and_prunes_the_set();
  return cursiv::test::report("LspMcpService_test");
}
