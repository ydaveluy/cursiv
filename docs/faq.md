# FAQ

### Do I need to write a grammar file?

No. There is no separate grammar language: you declare a `struct` that
derives from `cursiv::GrammarSpec` in a C++ header. See the
[tutorial](learn/walkthrough.md).

### Where does the generated code go, and do I commit it?

It goes [under `generated-src/`](reference/cmake.md#cursiv_generate_language)
in the build tree. It is build output: do not edit or commit it. A normal build
regenerates it when the grammar changes; there is no separate generate step.

### Why does my rule not build the AST class I expected?

A rule builds the most derived class that declares the members it writes.
A call to an AST rule that is not inside `assign` or `append` returns that
rule's node instead. Use `create<T>` to build another class, or to build a
node from a rule that writes no member. See
[Building the tree](reference/grammar.md#building-the-tree).

### Can a rule match the empty string?

Yes. For a list that may be empty, write `many(ref<ID>)`; what you repeat with
`many` or `some` should read something on each turn. See
[grammar errors](reference/refusals.md#rules-and-repetitions).

### My keyword matches inside a longer word

Use `kw<"if">` or `ikw<"if">` for a word. With the default boundary,
`if2` is one identifier because the digit continues the word. If your
identifiers also allow `-`, include it in `word_boundary`:

```cpp
static constexpr auto word_boundary = cr<"a-zA-Z0-9_-">;
```

### A reference resolves in the editor but not on the command line

The CLI loads only the named file unless you pass `--root <dir>`; see
[Load a workspace](reference/cli.md#load-a-workspace).

### Can a member be a `std::string` or a `std::vector`?

Yes. `string` and `vector<T>` are those types. Prefer `string_view` for text when
you can; see [AST vocabulary](reference/ast.md).

### How do I test editor features?

Use the editor helpers of `cursiv::test`, such as `expectCompletion` and
`expectHover`, and mark the cursor with `<|>` in the test text. See
[Test your language](learn/testing.md).

### Why is my formatter not used?

There is no default formatter. Install one in `install_lsp_module`; the
server then offers formatting to the editor. See
[Formatting](recipes/formatting.md).

### Does the server run on Windows and macOS?

Yes. One WebAssembly server runs on every platform VS Code supports; see
[Cross-compiling to WebAssembly](recipes/wasm.md). You can also build a native
server on Linux, Windows (Clang from MSYS2 CLANG64) and macOS (Apple Clang).

### What C++ do I need?

C++20, with a compiler that supports `std::format` and guaranteed tail calls
(`musttail`). The tested compilers are GCC 16, Clang 22, Apple Clang from Xcode
26.4, and wasi-sdk 35 for WebAssembly. Older versions are not validated.
