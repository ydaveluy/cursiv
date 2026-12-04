# @CURSIV_NEW_CLASS@

A language project created with [Cursiv](https://ydaveluy.github.io/cursiv/).
Start with the sample, then edit the grammar and AST to define your language.

## Build and run

You need CMake 3.30 or later, Git and a C++20 compiler with `std::format` and
`musttail` support. Cursiv's native CI targets GCC 16 and Clang 22 on Linux,
Apple Clang on macOS, and MSVC x64 (Build Tools 14.50 or newer) on Windows.

```bash
cmake -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/src/@CURSIV_NEW_ID@_cli example/hello@CURSIV_NEW_EXT@
```

CMake generates the parser automatically, including when the grammar changes.
Generated files are under `build/src/generated-src/`; do not edit them.

## The sample language

```text
person Alice
person Bob

Hello Alice!
Hello Bob!
```

`person` declares a name and `Hello` refers to it. An unknown name produces a
diagnostic. The same references support go-to-definition and rename in the
editor.

Use `--dump` to inspect the concrete syntax tree (CST):

```bash
./build/src/@CURSIV_NEW_ID@_cli --dump example/hello@CURSIV_NEW_EXT@
```

The CLI returns `0` for no errors, `1` for document errors, `2` for invalid
arguments or paths, and `3` for an internal or output error.

## Customize the language

| To change… | Edit |
|---|---|
| Syntax | `src/core/@CURSIV_NEW_ID@/@CURSIV_NEW_CLASS@Grammar.hpp` |
| AST types | `src/core/@CURSIV_NEW_ID@/ast.hpp` |
| Validation rules | `src/core/@CURSIV_NEW_ID@/validation/` |
| Language services | `src/core/@CURSIV_NEW_ID@/CoreServices.hpp` and `CoreModule.cpp` |
| CLI behavior | `src/cli.cpp` |
| Editor features | `src/lsp/@CURSIV_NEW_ID@/LspModule.cpp` |
| Tests | `tests/grammar_test.cpp` |

Follow the [language tutorial](https://ydaveluy.github.io/cursiv/learn/walkthrough/)
to replace the sample with a complete language.

## Open the editor

Install Node.js, npm and the recommended VS Code extensions, including CMake
Tools and clangd. Native servers support VS Code 1.91 or later; WASI servers
require 1.101 or later. Open this project folder in VS Code, configure the
CMake build and press **F5**. The launch task builds the server and client,
then opens `example/` in a development window.

GCC, Clang and MSVC presets run the native server. WASI presets run a WebAssembly
server through Node; `cmake -P tools/fetch-wasi-sdk.cmake` installs the SDK they
need. See
[Editor integration](https://ydaveluy.github.io/cursiv/learn/editor-integration/)
for customization and packaging.

## Measure performance

```bash
cmake --build build --target @CURSIV_NEW_ID@_bench
./build/src/@CURSIV_NEW_ID@_bench example/hello@CURSIV_NEW_EXT@ --iterations 5
```

The benchmark measures parsing, document builds and installed editor providers.
Use `--json bench.json` or `--csv bench.csv` to export results, and `--help` for
all options. Its entry point is `src/bench.cpp`.

## Optional components

The CLI, server, benchmark and VS Code extension are included by default.
Remove what you do not need: `src/cli.cpp`, `src/lsp.cpp` and `src/lsp/`,
`src/bench.cpp` or `vscode/`. CMake omits their targets and tests. Removing
`src/lsp/` also disables the benchmark, which uses LSP services.
