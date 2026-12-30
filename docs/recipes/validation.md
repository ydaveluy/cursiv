# Custom validation

A validation check is a method registered for an AST type. This recipe uses
the Recipe language from the [tutorial](../learn/walkthrough.md).

## Write it

The tutorial's `RecipeValidator` reports an ingredient used twice. This version
also gives the error a code and points to the first use. It needs
`#include <unordered_map>`:

```cpp title="src/core/recipe/validation/RecipeValidator.cpp"
void RecipeValidator::checkNoDuplicateUse(
    const ast::Recipe& recipe, cursiv::ValidationAcceptor& accept) const {
  std::unordered_map<const ast::Ingredient*, const ast::Use*> first;
  for (const ast::Use* const use : recipe.uses) {
    const ast::Ingredient* const target = use->ingredient.get();
    if (target == nullptr) continue;
    const auto [at, added] = first.try_emplace(target, use);
    if (!added)
      accept.error(*use, "This ingredient is already used in this recipe.")
          .property<&ast::Use::ingredient>()
          .code("duplicate-use")
          .relatedInformation(*at->second, "First used here.");
  }
}
```

The type of the first parameter selects the nodes: this check runs on every
`Recipe` node. Several nodes may be checked at once: keep what a check computes
in local variables, or in a [cache](../reference/services.md#document-lifecycle)
to reuse it for other nodes.

## Choose the diagnostic range

`accept.error(node, message)` underlines the whole node.
`.property<&ast::Use::ingredient>()` underlines only that member:

```
  use Flour 200
      ^^^^^      with .property<>
  ^^^^^^^^^^^^^  without
```

On a `Recipe` node, `.keyword("recipe")` underlines the keyword and
`.property<&ast::Recipe::uses>(1)` the second item of the list. If the source
does not write that keyword or member, the whole node stays underlined.

Use `accept.error`, `accept.warning`, `accept.information` or `accept.hint`
for a fixed severity. If the check chooses the severity at runtime, use
`accept.diagnostic(node, severity, message)`. All of them also accept a
`TextRange` in place of the node.

The builder can also add a code, tags, related locations or JSON data.

## Check the text as written

A member that a converter filled no longer holds what the user wrote: a string
has lost its quotes and escapes. `findNodeForProperty`, from
`cursiv/syntax-tree/CstUtils.hpp`, gives the source text and its place:

```cpp
const auto written =
    cursiv::findNodeForProperty(node, "value", 0, &accept.document());
if (written && written.text().find('\t') != std::string_view::npos)
  accept.error(cursiv::TextRange{written.begin(), written.end()},
               "Write a tab as \\t.");
```

`findNodesForProperty` gives every item of a list.

## Register it

In the validator's `.cpp` file, list the methods to run on the instance
held by the language services. Each method takes a node, an acceptor
and optionally a `const cursiv::CancellationToken&`.

```cpp title="src/core/recipe/validation/RecipeValidator.cpp"
void register_validation_checks(RecipeCoreServices& services) {
  using V = RecipeValidator;
  services.validator = std::make_unique<const V>(services);
  services.validationRegistry->registerChecks<&V::checkNoDuplicateUse>(
      *services.validator);
}
```

To register several checks, list them:
`registerChecks<&V::checkName, &V::checkBody>(...)`. A check also runs on the
subclasses of its node type. Use `registerExactChecks` to exclude them.

Checks run while the user types. For an expensive check, pass
`&cursiv::kSlow` as the second argument of `registerChecks`: it then runs on
the command line and in the [MCP server](../reference/mcp.md) over stdio, and in
the editor only if the user's settings ask for it:

```json
"recipe.validation.categories": ["built-in", "fast", "slow"]
```

## Read a setting

Put a setting that a check reads under `recipe.validation`: when that value
changes, the server checks every document of the language again. No other
setting does this. Settings come from the editor, so register the check in the
LSP package:

```cpp title="src/lsp/recipe/LspModule.cpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"

void install_lsp_module(RecipeServices& services) {
  services.validationRegistry->registerCheck(
      {.target = &cursiv::kAstTypeTag<ast::Recipe>,
       .check = [&shared = services.lspShared](
                    const cursiv::AstNode& node,
                    cursiv::ValidationAcceptor& accept,
                    const cursiv::CancellationToken&) {
         const auto& recipe = *cursiv::ast_cast<const ast::Recipe>(&node);
         const auto validation = shared.configurationProvider->getConfiguration(
             "recipe", "validation");
         const auto* const limit =
             validation ? validation->field("maxUses") : nullptr;
         if (limit != nullptr && limit->isInteger() &&
             std::cmp_greater(recipe.uses.size(), limit->integer()))
           accept.warning(recipe, "This recipe uses too many ingredients.");
       }});
}
```

The user then writes `"recipe.validation.maxUses": 5` in the editor's settings.

## Offer a quick fix

Give the diagnostic a code, as `.code("duplicate-use")` does above. In the LSP
package, derive from `cursiv::DefaultCodeActionProvider`, override
`appendCodeActions` to answer that code with a text edit, and install the class
as `services.codeActionProvider`. If the fix needs a value that the check
computed, attach it with `.data(...)` and read it with
`diagnostic.dataField("name")`. The Arithmetics example has a
[complete provider](https://github.com/ydaveluy/cursiv/blob/main/examples/arithmetics/src/lsp/arithmetics/ArithmeticsCodeActionProvider.cpp).

## Check a fact that depends on other files

Editing one file rechecks the files that refer to it. If a check depends on
other files without a reference to them, such as test coverage, ask for the
recheck yourself: the
[Requirements example](https://github.com/ydaveluy/cursiv/blob/main/examples/requirements/src/core/requirements/TestCoverage.cpp)
shows a complete service that does it.

## What belongs here, and what does not

A check is for what the grammar accepts but the language forbids: a naming
convention, a duplicate, a constraint between two declarations. If a
construct is never legal, refuse it in the grammar instead: the parser then
reports a syntax error and recovers.

Reserved words are the exception. A word is a keyword only where the
grammar expects that keyword, so `ingredient recipe in gram` parses with
`recipe` as the name. To reserve a word, keep the grammar permissive and
report the name in a check:

```cpp
void RecipeValidator::checkNameNotReserved(
    const ast::Ingredient& ingredient,
    cursiv::ValidationAcceptor& accept) const {
  if (ingredient.name == "recipe" || ingredient.name == "use")
    accept.error(ingredient, "This name is a reserved word.")
        .property<&ast::Ingredient::name>();
}
```

Unresolved references need no check: the linker already reports them.

## Reword the framework's errors

The framework writes three kinds of errors itself. Each is worded by one
service: derive from its default, override the method, and assign it in
`install_core_module`.

| Error | Service | Override |
|---|---|---|
| Syntax error | `parserErrorMessageProvider` (`cursiv::DefaultParserErrorMessageProvider`) | One `build...Message` per kind of error |
| Unresolved reference | `linker` (`cursiv::DefaultLinker`) | `buildErrorMessage` |
| A check that throws | `validationRegistry` (`cursiv::DefaultValidationRegistry`) | `handleException` |

```cpp
#include "cursiv/parser/DefaultParserErrorMessageProvider.hpp"

struct RecipeSyntaxMessages final
    : cursiv::DefaultParserErrorMessageProvider {
  std::string buildInsertedMessage(const cursiv::Grammar& grammar,
                                   const cursiv::ParseDiagnostic& diagnostic,
                                   std::string_view text) const override {
    return "Missing text. " +
           DefaultParserErrorMessageProvider::buildInsertedMessage(
               grammar, diagnostic, text);
  }
};

services.parserErrorMessageProvider = std::make_unique<RecipeSyntaxMessages>();
```

Replace `validationRegistry` before you register checks: they are stored in
the registry.

To drop the error of one unresolved reference, or to change more than its
words, derive from `cursiv::DefaultDocumentValidator`, override
`linkingDiagnostic`, and assign it to `services.documentValidator`.

## Test it

[Test your language](../learn/testing.md#check-your-validation) tests this
check with a document that breaks the rule and one that follows it.
