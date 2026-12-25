# Read the AST and generate code

This guide shows how to read the abstract syntax tree (AST) from your own
program, such as a compiler, and how to generate code from it. The examples use
the Recipe language from the [tutorial](walkthrough.md).

## Create the language services

Add an executable that links your language's library:

```cmake title="src/CMakeLists.txt"
add_executable(recipe_tool tool.cpp)
target_link_libraries(recipe_tool PRIVATE recipeCore)
```

In its `main`, create the services of your language:

```cpp title="src/tool.cpp"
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

The URI's file name or extension selects the language. `document->diagnostics`
holds the syntax, reference and validation diagnostics. Read reference targets
with `get()`:

```cpp
if (document->hasAst()) {
  const auto* model = document->parseResult.valueAs<recipe::ast::Model>();
  for (const recipe::ast::Recipe* r : model->recipes) {
    for (const recipe::ast::Use* use : r->uses) {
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

## Read files

By default, `createLanguage()` reads no files from disk. Pass it a
`LocalFileSystemProvider`:

```cpp
#include "cursiv/workspace/LocalFileSystemProvider.hpp"

const auto language = cursiv::createLanguage<
    recipe::RecipeCoreServices, recipe::RecipeSharedCoreServices,
    recipe::install_core_module>(
    std::make_unique<cursiv::LocalFileSystemProvider>());
auto& shared = *language.shared;
```

`getOrCreateDocument` reads one file and adds it to the workspace. Then build it
as above:

```cpp
#include "cursiv/utils/UriUtils.hpp"

const auto document = shared.documents->getOrCreateDocument(
    cursiv::pathToFileUri("example/hello.recipe"), cursiv::kNoCancel);
```

To read a whole folder, let the workspace manager scan it:

```cpp
#include "cursiv/workspace/WorkspaceManager.hpp"

const cursiv::WorkspaceFolder folders[] = {{"file:///path/to/project", "project"}};
shared.workspaceManager->initializeWorkspace(folders, cursiv::kNoCancel);

for (const auto& document : shared.documents->all())
  std::printf("%s\n", document->uri.c_str());
```

`initializeWorkspace` loads the files of your language from the folder and
its subfolders, then builds them all. It skips hidden entries, `node_modules`,
`out` and symbolic links. For tests, `MemoryFileSystemProvider` supplies files
from memory.

The scan leaves out the checks registered with `cursiv::kSlow`. To run them too,
start by emptying the list
`shared.workspaceManager->initialBuildOptions().validationCategories`.

## Generate text

A code generator walks the AST and writes text. To run it as a `generate`
command of your CLI, see
[Customize the CLI](../reference/cli.md#customize-the-cli). `TextBuilder` keeps
the indentation for you:

```cpp
#include "cursiv/text/TextBuilder.hpp"

std::string to_cpp(const recipe::ast::Model& model) {
  cursiv::TextBuilder out;
  out.open("enum class Recipe {");
  for (const recipe::ast::Recipe* const r : model.recipes)
    out.line(r->name, ",");
  out.close("};");
  return out.take();
}
```

- `write(parts...)` continues the current line, and `line(parts...)` ends it.
- `open(parts...)` writes a line and indents what follows, until
  `close(parts...)`. `indented()` returns an object that indents what follows
  until it goes out of scope. A level is four spaces; create the builder with
  `cursiv::TextBuilder out({.step = 2})` for two.
- `cursiv::joined(items, separator, cell)` is a part that writes a list. `cell`
  gives what to write for an item, the item itself by default.

A part is text, a number, a character, a list from `joined`, or any type with a
`std::formatter`. `take()` returns the text. The
[statemachine example](https://github.com/ydaveluy/cursiv/tree/main/examples/statemachine)
has a complete generator.

For a source map, pass a `TextTrace` to the builder and wrap what you write in
`cursiv::traced`. The nodes must come from a built document:

```cpp
cursiv::TextTrace trace;
cursiv::TextBuilder out(trace);
for (const recipe::ast::Recipe* const r : model.recipes)
  out.line(cursiv::traced<&recipe::ast::Recipe::name>(*r, r->name), ",");
const std::string text = out.take();
```

After `take()`, each entry of `trace.regions` gives a range of the output and
the source range it comes from.
