# CMake API

The [scaffolder](../learn/scaffold.md) creates a configured project. Use this
page to add Cursiv to an existing project or change its build settings.

## Add Cursiv to a project

Put the grammar and AST headers under a `core/` folder beside the
`CMakeLists.txt` that declares the language, here `core/mylang/`. Then fetch
Cursiv, generate the language and link it to your program:

```cmake title="CMakeLists.txt"
include(FetchContent)
FetchContent_Declare(cursiv
    GIT_REPOSITORY https://github.com/ydaveluy/cursiv.git
    GIT_TAG        main
    FIND_PACKAGE_ARGS CONFIG)
FetchContent_MakeAvailable(cursiv)

cursiv_generate_language(ID mylang
    GRAMMAR    mylang/MyLangGrammar.hpp
    NAMESPACE  mylang::MyLang
    EXTENSIONS .mylang)
target_link_libraries(my_app PRIVATE mylangGenerated)
```

Your program can then parse a text:

```cpp
#include "mylang/generated/MyLang/Module.hpp"

const auto parser = mylang::generated::MyLang::createParser();
const std::string text = "...";
const cursiv::ParseResult result = parser->parse(text, cursiv::kNoCancel);
```

To also resolve references and run checks, see
[Read the AST and generate code](../learn/consume-the-ast.md).

CMake uses an [installed Cursiv](#install-cursiv) when it finds one, and
downloads Cursiv otherwise. Configure with
`-DFETCHCONTENT_SOURCE_DIR_CURSIV=/path/to/cursiv` to use a local checkout
instead.

Choose a build type, such as `-DCMAKE_BUILD_TYPE=Release`: without one, CMake
compiles the parser without optimization.

`cursiv/Version.hpp` defines `CURSIV_VERSION_MAJOR`, `CURSIV_VERSION_MINOR` and
`CURSIV_VERSION_PATCH`, for code that builds against several versions.

## Install Cursiv

Install Cursiv to compile it once for several projects:

```sh
cmake -S cursiv -B cursiv/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCURSIV_WARNINGS_AS_ERRORS=OFF
cmake --build cursiv/build --target src/all
cmake --install cursiv/build --prefix /path/to/cursiv-install
```

`src/all` builds the libraries without the examples and benchmarks. Configure
your projects with `-DCMAKE_PREFIX_PATH=/path/to/cursiv-install`, and build
them with the compiler that built Cursiv. The package provides the targets and
functions of this page.

The installed libraries are a native build without sanitizers. WebAssembly
builds ignore them and download Cursiv. Configure a build that uses sanitizers
with `-DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=NEVER` to do the same.

## The targets you link

| Target | Provides |
|---|---|
| `cursiv::core` | parsing, syntax trees, linking and validation |
| `cursiv::engine` | the parser runtime; `<ID>Generated` links it |
| `cursiv::lsp` | the language server and its providers |
| `cursiv::cli` | `runCli` and `runCommand`, for a [command-line tool](cli.md) |
| `cursiv::mcp` | the MCP server and its default tools |
| `cursiv::test` | the [test helpers](test.md) |
| `cursiv::bench` | the benchmark driver |
| `<ID>Generated` | the generated module of language `<ID>` |

## `cursiv_generate_language`

Generates the parser from your grammar header and defines the library
`<ID>Generated`, plus `<ID>_generate`, which writes the sources without
compiling them.

The example [above](#add-cursiv-to-a-project) declares a language. The
arguments are:

| Argument | Required | Meaning |
|---|---|---|
| `ID` | yes | language id and target prefix |
| `GRAMMAR` | yes | the header, spelled as an include path from `core/` beside the calling `CMakeLists.txt` |
| `NAMESPACE` | yes | the grammar type, qualified: `ns::Type` |
| `EXTENSIONS` | no | file extensions associated with the language |
| `FILE_NAMES` | no | exact file names it claims, for a language like `Makefile` |
| `BASE` | no | id of a language declared earlier in CMake; adds its generated library and include roots as dependencies |
| `TEXTMATE` | no | the TextMate file of the editor extension, which the build keeps in step with the grammar's keywords |
| `LALR` | no | builds smaller parser tables, for a very large grammar |

The generated namespace is `mylang::generated::MyLang`; include its module as
`mylang/generated/MyLang/Module.hpp`. The sources go to `generated-src/` in the
build directory of the calling `CMakeLists.txt`. `BASE` only adds build
dependencies: declare the inheritance in C++ with `cursiv::extends<BaseGrammar>`.

`TEXTMATE` names a file relative to the calling `CMakeLists.txt`. In an
existing file, provide a string at `repository.keywords.match`. Each parser
generation updates that pattern with the grammar's spellings that contain a
letter. The build skips missing files. See
[Ship an editor extension](../learn/editor-integration.md#declare-the-language-to-vs-code).

Add `LALR` when a large grammar is too slow to build or its parser too large.
A text read without errors keeps its tree. Errors may be reported and repaired
differently, and the parser may run slower: compare build and parse times on
your own documents.

The generator uses the compile definitions and include directories of the
directory that declares the language. When cross-compiling it runs on the host,
so the grammar must not depend on the target's compiler flags or predefined
macros.

## `cursiv_package_language`

```cmake
cursiv_package_language(mylang)
```

In a threaded WebAssembly build, copies the `<ID>_lsp` module, `wasi-run.mjs`
and license notices into `<project>/vscode/server/` after each build. It does
nothing in native builds, or without that target or the project's `vscode/`
directory.

## `cursiv_add_benchmark`

```cmake
cursiv_add_benchmark(mylang SOURCES bench.cpp)
```

Creates `mylang_bench`, linked to `mylangLsp` and `cursiv::bench`, and adds
it to the aggregate `bench` target. Declare `mylangLsp` first.

## Options

| Option | Default | Use it to… |
|---|---|---|
| `CURSIV_MIMALLOC` | `ON`; `OFF` on Windows and macOS | Link the mimalloc allocator into every executable. |
| `CURSIV_WASI_MAX_MEMORY` | `2147483648` (2 GiB) in WASI builds | Set the size of the shared memory in bytes. The server reserves all of it at startup; pages it never uses take no physical memory. |
| `CURSIV_WASI_STACK` | `1048576` (1 MiB) in WASI builds | Set the main thread's stack size in bytes. |

Sanitizer flags set for the whole build turn mimalloc off, except in an
[installed Cursiv](#install-cursiv). If only one target uses a sanitizer,
configure with `-DCURSIV_MIMALLOC=OFF`, or set the `CURSIV_OWN_ALLOCATOR`
property of that target to `ON`.
