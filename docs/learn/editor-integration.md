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

To inspect completion from a native build, pass a file and a zero-based line
and UTF-16 column to the server. It loads the file's folder by default:

```bash
./build/src/mylang_lsp --complete-at example/hello.mylang:0:0
```

## Distribute with WebAssembly

One WebAssembly server works on every platform, where a native server needs
one build per platform. Follow [Cross-compiling to wasm](../recipes/wasm.md)
to build it into `vscode/server/` before packaging.

## How the client finds the server

The client runs the first server it finds:

1. the `<id>.server.path` setting, a native executable;
2. the server built by the active preset, which is what F5 runs;
3. `server/<id>_lsp.wasm` in the extension, as a packaged `.vsix` carries;
4. a native `bin/<id>_lsp` in the extension, then `../build/src/<id>_lsp`.

Before VS Code 1.101, select a GCC or Clang preset or set
`<id>.server.path`. On Windows, native executables end in `.exe`.

## Declare the language to VS Code

Update these files when you change the language:

| File | Configures |
|---|---|
| `vscode/package.json` | Language id, file extensions and syntax file |
| `vscode/syntaxes/<id>.tmLanguage.json` | TextMate rules for initial syntax highlighting |
| `vscode/language-configuration.json` | Brackets, comment toggling and auto-closing pairs |

Each time it generates the parser, the build writes the grammar's keywords
into the TextMate file that `TEXTMATE` names in `src/CMakeLists.txt`, as the
`match` of `repository.keywords` (see
[CMake API](../reference/cmake.md#cursiv_generate_language)). Write the other
rules, such as comments and strings, yourself.

A server sends no semantic tokens unless a language installs a provider. To
colour from the grammar, install the ready-made one in `install_lsp_module`. The
editor then paints its colours over the TextMate rules once the server has parsed
the document:

```cpp
services.semanticTokenProvider =
    std::make_unique<const cursiv::GrammarSemanticTokenProvider>(services);
```

To choose your own colours and modifiers, see
[Customize semantic tokens](../reference/services.md#customize-semantic-tokens).

## Default editor features

Completion, hover, go-to-definition, find references, highlights, rename,
document and workspace symbols, folding, selection ranges and code actions work
by default. Other features, such as formatting, semantic tokens, signature help
and inlay hints, need a provider that you install.

To customize a feature, implement a provider and install it in the LSP
module. For example, after defining `MyLangHoverProvider`:

```cpp title="src/lsp/mylang/LspModule.cpp"
void install_lsp_module(MyLangServices& services) {
  services.hoverProvider = std::make_unique<MyLangHoverProvider>(services);
}
```

See [Services](../reference/services.md).

## Packaging

Build the server you want to ship, then package the client:

```bash
cd vscode
npm install
npm run package
```

The `.vsix` must carry the server. A WASI build puts the module, its runner
and the license notices in `vscode/server/`. For a native server, copy the
executable to `vscode/bin/`. A build directory outside `vscode/` is not
packaged. Check the contents with `npx vsce ls --no-dependencies`.

For a WebAssembly-only extension, set `engines.vscode` to `^1.101.0` in
`vscode/package.json`. The scaffold's `^1.91.0` allows native servers.

## Run in VS Code for the Web

The same `.vsix` runs in VS Code for the Web, such as vscode.dev and
github.dev. There, `src/extension.web.ts` runs `server/<id>_lsp.wasm` on VS
Code's WASI host, the `ms-vscode.wasm-wasi-core` extension. The server reads
the workspace folders through it, including a GitHub repository opened in the
browser. On the desktop, the client still runs the server as described above.

The extension offers to install `ms-vscode.wasm-wasi-core` the first time,
then reloads the window.

To try it locally, build the WASI server into `vscode/server/`, then serve VS
Code for the Web with the extension and open <http://localhost:3000>:

```bash
cd vscode
npm run compile
npx @vscode/test-web --coi --browser none --extensionDevelopmentPath=. \
    --extensionId ms-vscode.wasm-wasi-core ../example
```

`--coi` isolates the page, which the server's threads need. To try it on
vscode.dev before publishing, see [Test your web extension in
vscode.dev](https://code.visualstudio.com/api/extension-guides/web-extensions#test-your-web-extension-in-vscode.dev).

In VS Code for the Web:

- the server runs only in a trusted workspace;
- adding a folder to the workspace needs a window reload;
- there is no MCP integration.

## MCP integration

The client also connects Model Context Protocol (MCP) clients to the
language server, including unsaved buffers. VS Code 1.101 or later registers
it automatically. On older versions, connect an MCP client with the URL and
token shown in the language's output channel. See
[MCP server](../reference/mcp.md).
