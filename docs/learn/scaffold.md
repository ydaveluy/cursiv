# Create a project

This guide creates a language project, builds it and runs it on its sample
document.

## Before you start

Install Git, Ninja, CMake 3.30 or newer and a recent C++20 compiler:

- **Linux:** GCC 16 or Clang 22. If `g++` is an older version, set
  `CMAKE_CXX_COMPILER` to `g++-16` in the project's `CMakePresets.json`.
- **macOS:** Apple Clang from Xcode 26.4 or later.
- **Windows:** in the MSYS2 CLANG64 shell, run
  `pacman -S --needed git mingw-w64-clang-x86_64-{clang,cmake,ninja}`.

## Create, build and run

Download the scaffolder and create a language named `Recipe`. The first
`cmake --preset` also downloads Cursiv and its dependencies.

```bash
curl -fsSLO https://ydaveluy.github.io/cursiv/cursiv-new.cmake
cmake -DNAME=Recipe -P cursiv-new.cmake
cd recipe
cmake --preset gcc-release
cmake --build build
./build/src/recipe_cli example/hello.recipe
```

The CLI reports `example/hello.recipe: ok`. The sample declares two people
and greets each by name.

Run the tests, then print the syntax tree of the sample:

```bash
ctest --test-dir build --output-on-failure
./build/src/recipe_cli --dump example/hello.recipe
```

After a grammar change, build again with `cmake --build build`: the build
regenerates the parser.

With Clang, use the `clang-release` preset, which builds in `build-clang/`. On
Windows, run it from the MSYS2 CLANG64 shell:

```bash
cmake --preset clang-release
cmake --build build-clang
ctest --test-dir build-clang --output-on-failure
./build-clang/src/recipe_cli.exe example/hello.recipe
```

## What you got

```
recipe/
├── CMakeLists.txt          project and dependency configuration
├── CMakePresets.json       GCC, Clang and WASI in Debug/Release
├── example/hello.recipe    a document that parses
├── src/
│   ├── CMakeLists.txt      language and executable targets
│   ├── core/recipe/
│   │   ├── ast.hpp                 your AST classes
│   │   ├── RecipeGrammar.hpp       your grammar
│   │   ├── CoreServices.hpp        your services
│   │   ├── CoreModule.cpp          service configuration
│   │   └── validation/             your checks
│   ├── lsp/recipe/                 the language server's services
│   ├── cli.cpp                     the command line
│   ├── lsp.cpp                     the language server
│   └── bench.cpp                   the benchmark
├── tests/grammar_test.cpp  a test of the sample
├── vscode/                 the editor extension
├── .vscode/                the F5 launch and build tasks
└── .github/workflows/      a CI build for GitHub
```

You mostly edit three places under `src/core/recipe/`: `ast.hpp` for the data
types, `RecipeGrammar.hpp` for the syntax and `validation/` for the checks. The
tutorial replaces all three. Generated sources go under `build/`; never edit
them.

If you do not need the command line, the server, the benchmark or the editor
extension, delete `src/cli.cpp`, `src/lsp.cpp` and `src/lsp/`, `src/bench.cpp`
or `vscode/`. Then run `cmake --preset gcc-release` again: CMake skips their
targets and tests. The benchmark needs `src/lsp/`. The tests still build
Cursiv's server library, which `cursiv::test` uses.

## Open it in VS Code

Follow [Ship an editor extension](editor-integration.md) to install the
editor tools, then press **F5**. A second window opens on `example/` with the
extension loaded.

## Scaffold options

The lowercase name is the language id, `<id>` below.

| Option | Default | Meaning |
|---|---|---|
| `-DNAME=` | *required* | Name of the language and its grammar class: a C++ identifier such as `MyLang`. The scaffolder rejects a name that is already taken, such as `Model`. |
| `-DEXT=` | `.<id>` | File extension: a dot, then letters, digits or underscores. |
| `-DDIR=` | `<id>` | Directory to create. If it exists, it must be empty. |
| `-DCURSIV_TAG=` | `main` | Cursiv revision to fetch. |

For example, this creates a `mylang` language whose files end in `.mlg`:

```bash
cmake -DNAME=MyLang -DEXT=.mlg -DDIR=my-language -P cursiv-new.cmake
```

## Next

The [tutorial](walkthrough.md) turns this project into a recipe language, step
by step.
