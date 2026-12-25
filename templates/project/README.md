# @CURSIV_NEW_CLASS@

A language project created with [Cursiv](https://ydaveluy.github.io/cursiv/).
Start with the sample, then edit the grammar and AST to define your language.

## Build and run

You need Git, Ninja, CMake 3.30 or later and a C++20 compiler with
`std::format` and `musttail` support. Use GCC 16 or Clang 22 on Linux, Apple
Clang from Xcode 26.4 or later on macOS, or Clang from MSYS2 CLANG64 on
Windows.

```bash
cmake --preset gcc-release
cmake --build build
ctest --test-dir build --output-on-failure
./build/src/@CURSIV_NEW_ID@_cli example/hello@CURSIV_NEW_EXT@
```

On Windows, run the build and tests from the MSYS2 CLANG64 shell with the
`clang-release` preset. The CLI is `build-clang/src/@CURSIV_NEW_ID@_cli.exe`.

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

Native GCC/Clang presets run the native server. WASI presets run a WebAssembly
server through Node; they need the
[wasi-sdk](https://ydaveluy.github.io/cursiv/recipes/wasm/#install-the-tools).
See
[Editor integration](https://ydaveluy.github.io/cursiv/learn/editor-integration/)
for customization, packaging and VS Code for the Web.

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
`src/bench.cpp` or `vscode/`. Then run `cmake --preset gcc-release` again: CMake
omits their targets and tests. Removing `src/lsp/` also disables the benchmark,
which uses LSP services. The tests still build Cursiv's server library, which
`cursiv::test` uses.
