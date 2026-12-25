# Ship an editor extension

The scaffold includes a VS Code client. It needs VS Code 1.91 or later with a
native server, and 1.101 or later with a WebAssembly (WASI) server. You also
need Node.js with npm, Ninja for the supplied CMake presets, and the
CMake Tools extension for the F5 build task. The recommended clangd
extension provides C++ editing support.

## Press F5

Open the project folder in VS Code, select a CMake preset when CMake Tools
asks, and press **F5**. The task builds `<id>_lsp` in the build directory of
that preset and bundles the client. A second window opens on `example/` with
the extension loaded.

Open `example/hello.<ext>` there. Try completion and go-to-definition, then
type an unknown reference to see a diagnostic. The language's output channel
shows which server runs.

GCC and Clang presets run a native server. WASI presets run a WebAssembly
module through Node.

## How the client finds the server

The client runs the first server it finds:

1. the `<id>.server.path` setting, a native executable;
2. the server built by the active preset, which is what F5 runs;
3. `server/<id>_lsp.wasm` in the extension, as a packaged `.vsix` carries;
4. a native `bin/<id>_lsp` in the extension, then `../build/src/<id>_lsp`.

On Windows, native executables end in `.exe`.

## Declare the language to VS Code

Update these files when you change the language:

| File | Configures |
|---|---|
| `vscode/package.json` | Language id, file extensions (also set `EXTENSIONS` in `src/CMakeLists.txt`) and syntax file |
| `vscode/syntaxes/<id>.tmLanguage.json` | TextMate rules for initial syntax highlighting |
| `vscode/language-configuration.json` | Brackets, comment toggling and auto-closing pairs |

Each time it generates the parser, the build writes the grammar's keywords
into the TextMate file that `TEXTMATE` names in `src/CMakeLists.txt`, as the
`match` of `repository.keywords` (see
[CMake API](../reference/cmake.md#cursiv_generate_language)). Write the other
rules, such as comments and strings, yourself.

## Default editor features

Completion, hover, go-to-definition, find references, highlights, rename,
document and workspace symbols, folding, selection ranges and code actions work
by default. Other features, such as formatting, semantic tokens, signature help
and inlay hints, need a provider that you install.

To add or replace a feature, install a provider in the LSP module. For
example, this one colours keywords, names, numbers, strings and comments from
the grammar:

```cpp title="src/lsp/mylang/LspModule.cpp"
#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"

void install_lsp_module(MyLangServices& services) {
  services.semanticTokenProvider =
      std::make_unique<const cursiv::GrammarSemanticTokenProvider>(services);
}
```

See [Services](../reference/services.md) for the other providers and
[Customize semantic tokens](../reference/services.md#customize-semantic-tokens)
for your own colours.

## Packaging

Build the server you want to ship. One WebAssembly server works on every
platform, while a native server needs one build per platform. To build the
former, follow [Cross-compiling to WebAssembly](../recipes/wasm.md). Then
package the client:

```bash
cd vscode
npm install
npm run package
```

The `.vsix` must carry the server. A WASI build puts the module, its runner
and the license notices in `vscode/server/`. For a native server, copy the
executable to `vscode/bin/`, with the notices from `cursiv-licenses/` in the
build directory, or from `share/cursiv/licenses/` in an installed Cursiv. A
build directory outside `vscode/` is not packaged, but the `LICENSE` of your
extension is, if `vscode/` has one. Check the contents with
`npx vsce ls --no-dependencies`.

For a WebAssembly-only extension, set `engines.vscode` to `^1.101.0` in
`vscode/package.json`. The scaffold's `^1.91.0` allows native servers.

With the WebAssembly server, the same `.vsix` also runs in
[VS Code for the Web](../recipes/wasm.md#run-in-vs-code-for-the-web).

Install the `.vsix` with `code --install-extension <file>.vsix`. To publish it,
set your own `publisher` in `vscode/package.json` and follow
[Publishing extensions](https://code.visualstudio.com/api/working-with-extensions/publishing-extension).

## MCP integration

The client also connects Model Context Protocol (MCP) clients to the
language server, including unsaved buffers. VS Code 1.101 or later registers
it automatically. On older versions, connect an MCP client with the URL and
token shown in the language's output channel. See
[MCP server](../reference/mcp.md).
