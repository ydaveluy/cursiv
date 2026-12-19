# Read the AST from a program

This guide shows how to read the abstract syntax tree (AST) from your own
program, such as a compiler or a code generator. The examples use the Recipe
language from the [tutorial](walkthrough.md).

## Create the language services

First create the services of your language:

```cpp
#include <cstdio>
#include <string>

#include "cursiv/parser/Parser.hpp"       // `parser->parse` needs it
#include "cursiv/services/CoreLanguage.hpp"
#include "recipe/CoreServices.hpp"
#include "recipe/ast.hpp"

const auto language = cursiv::createLanguage<
    recipe::RecipeCoreServices, recipe::RecipeSharedCoreServices,
    recipe::install_core_module>();
```

`language.language` holds the services of Recipe, including its parser.
`language.shared` holds the workspace services, such as the document store and
the document builder.

## Parse only

Call the parser directly when you only need the syntax tree:

```cpp
const std::string text = "unit gram\nrecipe Pancakes {}\n";
const cursiv::ParseResult result =
    language.language.parser->parse(text, cursiv::kNoCancel);

if (const auto* model = cursiv::ast_cast<recipe::ast::Model>(result.value)) {
  for (const recipe::ast::Recipe* const r : model->recipes)
    if (r != nullptr)
      std::printf("%.*s\n", int(r->name.size()), r->name.data());
}
```

`ast_cast<T>` returns the node when it is a `T` or a class derived from it,
and null otherwise. `result` is false when parsing fails; for a clean parse,
also require `result.diagnostics.empty()`. An AST can exist even with
diagnostics, and `result.cst().recovered()` tells whether the parser repaired
the input. The parser alone does not resolve references or run validation.

!!! warning "A `string_view` borrows the text"

    Keep the input string alive and its contents stable until the
    `ParseResult` is destroyed. A text property can borrow from the input or
    from text held by that result. A workspace `Document` owns both.

AST lists are `std::vector`; see
[AST vocabulary](../reference/ast.md#child-nodes).

## Parse, link and validate

To resolve references and run validation, add a document to the workspace
and build it:

```cpp
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"

auto& shared = *language.shared;

std::shared_ptr<cursiv::Document> document =
    shared.documentFactory->fromString(
        "unit gram\ningredient Flour in gram\nrecipe Pancakes { use Flour 200 }\n",
        "file:///a.recipe", cursiv::kNoCancel);
shared.documents->addDocument(document);

cursiv::Document* batch[] = {document.get()};
shared.documentBuilder->build(batch, cursiv::kNoCancel);
```

The URI's file name or extension selects the language. `document->diagnostics` holds the
syntax, reference and validation diagnostics. Read reference targets with
`get()`:

```cpp
if (document->hasAst()) {
  const auto* model = document->parseResult.valueAs<recipe::ast::Model>();
  for (const recipe::ast::Recipe* r : model->recipes) {
    if (r == nullptr) continue;
    for (const recipe::ast::Use* use : r->uses) {
      if (use == nullptr) continue;
      if (const auto* target = use->ingredient.get())
        std::printf("%.*s\n", int(target->name.size()), target->name.data());
    }
  }
}
```

`get()` returns null for an unresolved name. A reference with one target type
also supports `->`, `*` and a boolean test. `valueAs<Model>()` returns null
when the root is not a `Model`; Recipe's entry rule always returns one.

To skip validation, pass `BuildOptions` with `validation = false`. See
[Document lifecycle](../reference/services.md#document-lifecycle).

## Several documents

Add the documents to the same workspace and build them together. Here,
`documents` holds `std::shared_ptr<cursiv::Document>` values created with
`fromString`:

```cpp
std::vector<cursiv::Document*> all;
for (auto& d : documents) {
  shared.documents->addDocument(d);
  all.push_back(d.get());
}
shared.documentBuilder->build(all, cursiv::kNoCancel);
```

From the command line, `--root <dir>` loads a folder for cross-file
references.

## Read a whole folder

By default, `createLanguage()` reads no files from disk. Pass a
`LocalFileSystemProvider`, then let the workspace manager scan a folder URI:

```cpp
#include "cursiv/workspace/LocalFileSystemProvider.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"

const auto language = cursiv::createLanguage<
    recipe::RecipeCoreServices, recipe::RecipeSharedCoreServices,
    recipe::install_core_module>(
    std::make_unique<cursiv::LocalFileSystemProvider>());

const cursiv::WorkspaceFolder folders[] = {{"file:///path/to/project", "project"}};
language.shared->workspaceManager->initializeWorkspace(folders,
                                                       cursiv::kNoCancel);
```

`initializeWorkspace` loads the files of your language from the folder and
its subfolders, then builds them all. It skips hidden entries, `node_modules`,
`out` and symbolic links. For tests, `MemoryFileSystemProvider` supplies files
from memory.

## Generate text

A code generator walks the AST and writes text. `TextBuilder` keeps the
indentation for you:

```cpp
#include "cursiv/text/TextBuilder.hpp"

std::string to_cpp(const recipe::ast::Model& model) {
  cursiv::TextBuilder out;
  out.open("enum class Recipe {");
  for (const recipe::ast::Recipe* const r : model.recipes)
    if (r != nullptr) out.line(r->name, ",");
  out.close("};");
  return out.take();
}
```

- `write(parts...)` continues the current line, and `line(parts...)` ends it.
- `open(parts...)` writes a line and indents what follows, until
  `close(parts...)`. `indented()` does the same for a scope.
- `joined(items, separator, cell)` writes a list where it stands. `cell` gives
  what to write for an item, the item itself by default.

A part is text, a number, a character, any type `std::format` knows, a list
from `joined`, or a part from `traced`. To write a type of your own, give it a
`std::formatter`. A line never ends with blanks. `take()` hands the text over.
The generators in `examples/statemachine`, `examples/domainmodel` and
`examples/requirements` are written this way.

To find where each piece of the output comes from, for a source map or to
report an error in the generated code at its source, give the builder a
`TextTrace` and trace what you write:

```cpp
cursiv::TextTrace trace;
cursiv::TextBuilder out(trace);
out.open("enum class Recipe {");
for (const recipe::ast::Recipe* const r : model.recipes)
  if (r != nullptr)
    out.traced(*r, [&] {
      out.line(cursiv::traced<&recipe::ast::Recipe::name>(*r, r->name), ",");
    });
out.close("};");
std::string text = out.take();
```

- `cursiv::traced(node, content)` is a part: it writes `content`, traced to
  the node. `cursiv::traced<&Type::member>(node, content, index)` traces it to
  where the member was written, found as `property<&Type::member>` anchors a
  diagnostic.
- `out.traced(node, [&] { ... })` traces all that the function writes.
- `take()` fills the trace. `trace.regions` is a tree: a region gives its place
  in the output, `targetSpan` in bytes and `targetRange` in lines and columns,
  its place in the document `trace.sources[source]`, `sourceSpan` and
  `sourceRange`, and the regions written inside it as `children`. It runs from
  the first to the last visible character written for it.
- A builder made without a trace writes the same text and records nothing, so
  one generator serves both.
