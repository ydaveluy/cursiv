# Formatting

A formatter sets the spacing, line breaks and indentation around syntax
elements. Cursiv turns it into editor edits for a whole document or a
selected range.

## Format a recipe

This example uses the AST from the [tutorial](../learn/walkthrough.md). Each
callback receives a `FormattingBuilder` and the node to format:

```cpp title="src/lsp/recipe/RecipeFormatter.hpp"
#pragma once

#include "cursiv/formatting/AbstractFormatter.hpp"
#include "recipe/ast.hpp"

namespace recipe {

class RecipeFormatter final : public cursiv::AbstractFormatter {
 public:
  explicit RecipeFormatter(const cursiv::CoreServices& services)
      : cursiv::AbstractFormatter(services) {
    on<ast::Recipe>(&RecipeFormatter::formatRecipe);
    on<ast::Use>(&RecipeFormatter::formatUse);
  }

 private:
  void formatRecipe(cursiv::FormattingBuilder& builder,
                    const ast::Recipe* node) const {
    auto formatter = builder.getNodeFormatter(node);
    formatter.keyword("recipe").append(oneSpace);
    auto open = formatter.keyword("{");
    auto close = formatter.keyword("}");
    formatBlock(open, close, formatter.interior(open, close));
  }

  void formatUse(cursiv::FormattingBuilder& builder,
                 const ast::Use* node) const {
    auto formatter = builder.getNodeFormatter(node);
    formatter.keyword("use").append(oneSpace);
    formatter.property<&ast::Use::ingredient>().append(oneSpace);
  }
};

}  // namespace recipe
```

`on<T>` registers a callback for the class `T` only, not its subclasses.
A node formatter selects **regions**: a keyword, a property, a node, or the
content between delimiters. `prepend`, `append` and `surround` place an
action around a region:

| Action | Effect |
|---|---|
| `noSpace` | Remove the gap |
| `oneSpace` | Use one space |
| `newLine` | Insert a line break |
| `indent` | Insert a line break and increase indentation |
| `noIndent` | Start at the left margin; use it for top-level declarations |
| `keep` | Preserve the existing gap |
| `spaces(n)`, `newLines(n)` | Use `n` spaces or `n` line breaks; `newLines(2)` leaves one blank line |
| `fit(oneSpace, newLine)` | Use a line break if the text already has one there, one space otherwise |

`formatBlock` puts a space before the opening brace, indents the content and
puts the closing brace on its own line. An empty block stays on one line as
`{}`. Blank lines inside the block are removed; to keep them, write:

```cpp
formatBlock(open, close, formatter.interior(open, close),
            indent({.allowMore = true}));
```

## Install it

Include `RecipeFormatter.hpp` in your LSP module and install the formatter:

```cpp title="src/lsp/recipe/LspModule.cpp"
void install_lsp_module(RecipeServices& services) {
  services.formatter = std::make_unique<RecipeFormatter>(services);
}
```

There is no default formatter: the server offers formatting once you install
one. A document with syntax errors is not formatted as a whole, but a
selection that ends before the line of the first error is.

## Test it

Test the expected text directly:

```cpp
#include "cursiv/ExpectFormatting.hpp"

ct::expectFormatting(services,
    {.before = "recipe P{use Flour 1}",
     .after = "recipe P {\n    use Flour 1\n}"});
```

The helper indents with four spaces by default; an editor sends its own
options. See [Test your language](../learn/testing.md) for the test setup.

## Advanced: comments

To format comments, register `onHidden("SL_COMMENT", callback)` with the
name of your comment terminal; the callback receives a `HiddenNodeFormatter`.
The Domainmodel example's `DomainModelFormatter` formats both line and block
comments.

`formatLineComment` and `formatMultilineComment` tidy a comment and keep the
layout of its text. Pass their result to `replace`:

```cpp
void formatComment(HiddenNodeFormatter& comment) const {
  comment.replace(formatLineComment(comment, "#"));
}
```

A comment on its own line is indented like the element after it, and no rule
adds a blank line between the two. To indent a comment that ends a block too,
indent `interior(open, close)` instead of the elements. A space or a line break
asked before a comment does not move it.
