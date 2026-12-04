# Contributing to Cursiv

Contributions can improve the parser engine, language services, examples or
documentation. To build your own language with the framework, start with the
[user guide](docs/learn/scaffold.md).

## Report a problem

For security vulnerabilities, follow the [security policy](SECURITY.md) to
report privately.

Open an [issue](https://github.com/ydaveluy/cursiv/issues) with the expected
behavior, actual behavior and steps to reproduce it. For a parsing problem,
include the smallest grammar and input that demonstrate it, along with your
compiler version and build preset.

## Build and test

You need Git, CMake 3.30 or later, Ninja and a C++20 compiler with `std::format`
and `musttail` support. Linux CI uses GCC 16 and Clang 22 for native builds
and wasi-sdk 34 for WebAssembly.

Run from the repository root:

```sh
cmake --preset gcc-release
cmake --build --preset gcc-release --parallel 4
ctest --preset gcc-release --output-on-failure --parallel 4
```

The build fetches its dependencies. Use `gcc-debug`, `clang-release` or
`clang-debug` for another configuration, and `gcc-asan` or `gcc-tsan` to run
the tests under the address and undefined-behaviour sanitizers or the thread
sanitizer. Clang presets use `clang++`; pass
`-DCMAKE_CXX_COMPILER=clang++-22` when your installation uses that name.

On Windows, CI uses Clang in the MSYS2 CLANG64 shell. Install the same build
tools there, then use `clang-debug` or `clang-release` for the configure,
build and test commands above.

```bash
pacman -S --needed git mingw-w64-clang-x86_64-{clang,cmake,ninja}
```

On macOS, use the `clang-*` presets with Apple Clang from Xcode 26.4 or later.

On pushes to `main`, CI dispatches the exact commit to `cursiv-grammar` after
the GCC, Clang, Windows, macOS and WASI build and test jobs pass.

`CURSIV_BUILD_TESTS` builds the framework tests; `CURSIV_WARNINGS_AS_ERRORS`
treats warnings as errors. Both default to `ON` for repository builds and
`OFF` when Cursiv is a dependency.

Add a regression test for each bug fix. Parser contracts belong in
`tests/engines/shared/`. Reuse grammars and executables for related cases;
keep separate fixtures for distinct global policies or compiler contracts.
Generate only the rules a variant tests, and keep stress cases just beyond
the boundary they exercise. Keep input text alive while inspecting its AST/CST.

Internal fixtures use `cursiv_test_language`; `SEPARATE_UNITS` preserves
independent generated translation units when that is the contract under test.

In VS Code, use the recommended CMake Tools and clangd extensions. Select a
preset and configure; CMake Tools supplies `compile_commands.json` for clangd.

For WebAssembly prerequisites, see [WebAssembly](docs/recipes/wasm.md).

To package the example extensions, build the `wasi-release` preset and run
`tools/package-vsix.sh build-wasi dist-vsix`. Packaging also requires Node.js
with npm; it copies the built modules and notices without optimizing again.

Editor packaging keeps scoped npm overrides for `@azure/identity` 4.13.0
and `uuid` ^11.1.1 to avoid
[the MSAL advisory](https://github.com/advisories/GHSA-xcx6-jx8p-x3h5) and
[the UUID advisory](https://github.com/advisories/GHSA-w5hq-g745-h8pq).
Remove these overrides when the upstream dependency tree passes `npm audit`
and VSIX packaging without them.

The "Try it online" page of the documentation lives in `docs/demo/`. To try it
after a `wasi-release` build, add it to a documentation build and open
<http://localhost:8000/demo/>:

```sh
tools/wasm-dist.sh build-wasi dist
mkdocs build
tools/build-demo.sh dist site/demo
python3 -m http.server -b localhost -d site
```

## Find the relevant code

| Area | Implementation | Tests |
|---|---|---|
| Grammar, AST and workspaces | `src/core/cursiv/` | `tests/core/` |
| Parser engine | `src/engine/` | `tests/engines/` |
| Editor services | `src/lsp/cursiv/` | `tests/lsp/` |
| Build integration | `cmake/` | `tests/integration/` |
| Example languages | `examples/` | Each example's `tests/` directory |

Follow the surrounding code style and the repository's `.clang-format`.
Specialized contributor notes cover [LSP services](src/lsp/cursiv/README.md)
and [allocator integration](cmake/patches/README.md).

## Update documentation

Edit the user guides in `docs/` and the relevant README files. Describe the
current behavior, with a small example when it helps. Keep implementation
details in clearly marked contributor sections.

In a Python virtual environment, install the documentation tools and check the
site:

```sh
python -m pip install -r requirements-docs.txt
mkdocs build --strict
```

Run `mkdocs serve` to preview the site locally.

## Update the scaffolder

After editing `templates/project/`, `CMakePresets.json`, `cmake/wasi.cmake`,
`cmake/wasi-platform.cmake`, `tools/fetch-wasi-sdk.cmake` or
`cmake/cursiv-new.cmake.in`, regenerate the distributed script:

```sh
cmake -DCURSIV_TAG=main -P cmake/GenerateScaffold.cmake
```

Include the regenerated `docs/cursiv-new.cmake` in the change; do not edit it
directly.

## Measure performance

The GCC 16, Clang 22 and threaded WASI release jobs in CI save the
`language_bench` and `recover_bench` binaries on pushes. On pull requests
and pushes to `main`, each job compares its binaries with the saved binaries
of the first parent of the tested commit. When the exact parent artifact is
unavailable, the job records the skip in its summary.

Both builds run in alternation on one corpus. The summary reports deltas
in time and, for native builds, peak memory and any available processor
counters. WASI uses timings measured inside the benchmarks under Node.js.
A change is listed when it passes the metric's threshold and its 99 %
interval excludes zero.

To compare two local Release builds, give the runs a set of idle cores:

```sh
python3 tools/bench_compare.py build-base/bench build/bench --cpus 2-9
```

For two threaded WASI builds, use Node.js 26 and add
`--wasi-runner tools/wasi-run.mjs` to the comparison command.

## Propose a change

Keep each pull request focused on one problem. Explain the resulting behavior
and list the checks you ran. Update the user documentation when changing a
public API or language feature.

For dependency pull requests created by GitHub Actions, select **Approve
workflows to run** on the pull request when GitHub requests it. This lets the
usual checks run before merging.
