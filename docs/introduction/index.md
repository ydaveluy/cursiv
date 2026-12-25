# What is cursiv++?

cursiv++ turns a language definition into a command-line tool or an editor
extension. You write the abstract syntax tree (AST) types, the grammar and
the validation checks. Cursiv supplies parsing, reference resolution and
editor services.

Cursiv is strongly inspired by [Langium](https://langium.org): if you know it,
you will recognize the document states and the services. The main differences:
you write the grammar and the AST as C++ headers, a word is a keyword only
where the grammar expects it, and whitespace goes in `ignored` while `hidden`
keeps comments in the tree.

A grammar is a `struct` deriving from `cursiv::GrammarSpec`, whose rules fill
the members of your AST structs. CMake generates the parser when you build. To
add a language to an existing project, see
[CMake integration](../reference/cmake.md).

## Why a grammar in C++

There is no separate grammar language, and the build checks your rules against
the AST: if you rename a member and forget the grammar, it fails. Your IDE
navigates from a rule to the struct it fills. In return, `kw<"person">` is
more typing than `'person'`, a grammar change recompiles C++ code, and a
mistake that these checks miss can give a long template error.

## Choose the components you need

| Component | Purpose |
|---|---|
| Core | Parsing, AST construction, references, scoping and validation |
| CLI (command-line interface) | Validate files from the terminal or a script |
| LSP (Language Server Protocol) | Add editor completion, navigation and rename |
| MCP (Model Context Protocol) | Let an AI assistant inspect and validate documents |

The scaffold includes all four. A program that only reads and validates files
needs only the core.

## Next

- [Mental model](mental-model.md): syntax trees, references and services.
- [Create a project](../learn/scaffold.md): build and run your first language.
- [Features](features.md): available parser and language-tool capabilities.
