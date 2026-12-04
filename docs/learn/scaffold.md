# Create a project

This guide creates a language project, builds it and runs it on its sample
document. Install the [required tools](index.md#before-you-start) first.

## Create, build and run

Download the scaffolder and create a language named `MyLang`. The first build
also downloads Cursiv and its dependencies.

```bash
curl -fsSLO https://raw.githubusercontent.com/ydaveluy/cursiv/main/docs/cursiv-new.cmake
cmake -DNAME=MyLang -P cursiv-new.cmake
cd mylang
cmake -B build
cmake --build build --parallel
./build/src/mylang_cli example/hello.mylang
```

The CLI reports `example/hello.mylang: ok`. The sample declares two people
and greets each by name.

Run the tests, then print the syntax tree of the sample:

```bash
ctest --test-dir build --output-on-failure
./build/src/mylang_cli --dump example/hello.mylang
```

After a grammar change, build again with `cmake --build build --parallel`:
the build regenerates the parser.

On Windows, run the build and tests from the MSYS2 CLANG64 shell with the
`clang-release` preset.

```bash
cmake --preset clang-release
cmake --build --preset clang-release --parallel
ctest --preset clang-release --output-on-failure
./build-clang/src/mylang_cli.exe example/hello.mylang
```

## What you got

```
mylang/
├── CMakeLists.txt          project and dependency configuration
├── CMakePresets.json       GCC, Clang and WASI in Debug/Release
├── tools/fetch-wasi-sdk.cmake  installs the SDK of the WASI presets
├── example/hello.mylang    a document that parses
├── src/
│   ├── CMakeLists.txt      language and executable targets
│   ├── core/mylang/
│   │   ├── ast.hpp                 your AST classes
│   │   ├── MyLangGrammar.hpp       your grammar
│   │   ├── CoreServices.hpp        your services
│   │   ├── CoreModule.cpp          service configuration
│   │   └── validation/             your checks
│   ├── lsp/mylang/                 the language server's services
│   ├── cli.cpp                     the command line
│   ├── lsp.cpp                     the language server
│   └── bench.cpp                   the benchmark
├── tests/grammar_test.cpp  a test of the sample
└── vscode/                 the editor client
```

Each folder directly under `src/` is a package with its own include root. The
server includes `"mylang/ast.hpp"`, while the language core cannot include
`"mylang/LspModule.hpp"`: that is a compile error.

`cli.cpp`, `lsp.cpp` and `bench.cpp` start the executables. Code under `src/cli/`
or `src/lsp/` builds into a library, `mylangCli` or `mylangLsp`, that your tests
can link too.

You mostly edit three places under `src/core/mylang/`: `ast.hpp` for the data
types, `MyLangGrammar.hpp` for the syntax and `validation/` for the checks. The
tutorial replaces all three. Generated sources go under `build/`; never edit
them.

If you do not need the command line, the server, the benchmark or the editor
client, delete `src/cli.cpp`, `src/lsp.cpp` and `src/lsp/`, `src/bench.cpp` or
`vscode/`. CMake then skips their targets and tests. The benchmark needs
`src/lsp/`.

## Open it in VS Code

Follow [Ship an editor extension](editor-integration.md) to install the
editor tools, then press **F5**. A second window opens on `example/` with the
extension loaded.

## Scaffold options

| Option | Default | Meaning |
|---|---|---|
| `-DNAME=` | *required* | Grammar type. It and its lowercase form must be valid, non-reserved C++ identifiers, the lowercase form must not be `main`, `std`, `posix` or `cursiv`, and the name must not be one the project's C++ already uses, such as `Model` or `Person`. |
| `-DEXT=` | `.<id>` | File extension: a dot, then letters, digits or underscores. |
| `-DDIR=` | `<id>` | Directory to create. If it exists, it must be empty. |
| `-DCURSIV_TAG=` | `main` | Cursiv revision to fetch. |

The lowercase name is the language id. For example, this creates a `recipe`
language whose files end in `.rcp`:

```bash
cmake -DNAME=Recipe -DEXT=.rcp -DDIR=recipe-lang -P cursiv-new.cmake
```

## Next

The [tutorial](walkthrough.md) creates a new project and builds a recipe
language step by step.
