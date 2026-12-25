# MCP server

The Model Context Protocol (MCP) server lets an assistant inspect and validate
your language documents.

## Connect to the server

**Through LSP.** The language server handles `cursiv/mcp` requests on the
editor's connection, so the tools see the editor's workspace, including
unsaved changes. The scaffold's VS Code extension makes this server available
to assistants in VS Code.

**Through stdio.** `<id>_lsp --mcp --folder <dir>` starts a separate MCP
server on standard input and output. It reads the saved files in `<dir>`, or
in the current directory without `--folder`, and picks up the files that changed
before it runs each tool. It runs every validation category, the slow one
included.

Cursiv supports MCP `2026-07-28` and older versions back to `2024-11-05`.

## Available tools

| Tool | Returns |
|---|---|
| `languages` | the registered languages and their file extensions |
| `grammar` | the grammar as text |
| `rule` | one rule and the rules it depends on |
| `documents` | the first 200 documents of the workspace, or of one directory |
| `text-document-content` | one document's text |
| `get-diagnostics` | the first 200 diagnostics of the workspace, or of one directory or file |
| `validate` | the diagnostics of a text in place of its document, linked against the workspace and then discarded; every validation category runs |
| `document-symbols` | one document's outline as the editor shows it, with the detail the language gives each symbol and the position of its name |
| `symbols` | a name search across the workspace's exported symbols, the 200 nearest to the query |
| `references` | the first 200 places the editor's find references lists for a name, its declaration included |
| `hover` | where go to definition leads from a position, and the hover text shown there |
| `rename` | every edit the language's rename would make, with its new text |
| `expected-at` | what may be written at a position: the keywords and tokens, and the first 200 declarations a reference there could resolve to |
| `format` | the formatted document text |

`document-symbols`, `references`, `hover`, `rename` and `format` ask the
language's editor providers, so they answer as the editor does. `format` returns
an error until you install a [formatter](../recipes/formatting.md).

The tools leave workspace files untouched.

## Select a language or document

`grammar` and `rule` take a `languageId`. `validate` takes the `text` and the
`file` it is for, or a `languageId` when it belongs to no file. Document tools
such as `hover` take the `file` of a workspace document, as listed by
`documents`. A `file` is an absolute path or a URI.

Positions use **1-based lines and columns**, with columns in UTF-16 code
units; ranges exclude their end.

## Advanced: add a tool

The language server installs the standard tools. To add tools, derive from
`LspMcpService` and extend `createServer`:

```cpp
#include <memory>

#include "cursiv/mcp/LspMcpService.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/McpServer.hpp"

class MyMcpService final : public cursiv::LspMcpService {
 public:
  using LspMcpService::LspMcpService;

  std::unique_ptr<cursiv::McpServer> createServer() const override {
    auto server = LspMcpService::createServer();
    server->registerTool(
        {.name = "language-info",
         .title = "Language Info",
         .description = "Returns the language's version."},
        [](const cursiv::JsonValue&, const cursiv::CancellationToken&) {
          return cursiv::McpToolResult{"MyLang 0.1.0"};
        });
    return server;
  }
};

void install_mcp_service(cursiv::SharedLspServices& sharedServices) {
  sharedServices.mcpService = std::make_unique<MyMcpService>(
      sharedServices, cursiv::McpServiceOptions{"mylang", "0.1.0"});
}
```

A tool about one document can call `routeDocumentTool` from
`cursiv/McpToolKit.hpp`. It answers the text your function returns once the
document reaches a `DocumentState`, or an error when it never does. A tool that
reads references passes `wholeWorkspace(DocumentState::IndexedReferences)`, to
wait for every document. A tool about the whole workspace calls
`sharedServices.workspaceLock->readAt(state, read, token)`, see
[Threads and cancellation](services.md#threads-and-cancellation).

The same header describes a tool's arguments: each one's name, JSON type and
description, then `false` when it may be left out. This tool, registered in
`createServer`, takes a `file`:

```cpp
#include "cursiv/McpToolKit.hpp"
#include "cursiv/workspace/Document.hpp"

server->registerTool(
    {.name = "byte-count",
     .description = "How many bytes a document holds.",
     .inputSchema = cursiv::toolObjectSchema(
         {{"file", "string", "absolute path or uri of the document"}})},
    [&shared = sharedServices](const cursiv::JsonValue& arguments,
                               const cursiv::CancellationToken& token) {
      const std::string& file = arguments.object().at("file").string();
      return cursiv::routeDocumentTool(
          shared, cursiv::toolFileUri(file), cursiv::DocumentState::Parsed,
          [](const cursiv::Document& document) {
            return std::to_string(document.textDocument().getText().size());
          },
          token);
    });
```

The server refuses a call that lacks an argument, gives one the wrong type or
passes an unknown one, so the tool does not check them. Read an argument that
may be left out with `arguments.field(name)`, which returns null without it.

For a tool about a position, use `toolPositionSchema`, `toolPosition` and
`appendToolPosition`.

Install the service in `register_lsp_services`:

```cpp title="src/lsp/mylang/LspModule.cpp"
auto& shared = dynamic_cast<MyLangSharedServices&>(sharedServices);
install_mcp_service(shared);
```

A core-only application derives from `DefaultMcpService`, which has only the
tools that need no editor provider.

Give each tool a unique name. Set `.readOnlyHint = false` on a tool that changes
files: a tool is announced as read-only by default. To replace or remove a
standard tool, override its registration method, such as `registerRenameTool`.
