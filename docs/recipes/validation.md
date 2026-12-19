# Custom validation

A validation check is a method registered for an AST type. This recipe uses
the Recipe language from the [tutorial](../learn/walkthrough.md).

## Write it

Declare the check in your validator class, here the tutorial's
`RecipeValidator`:

```cpp title="src/core/recipe/validation/RecipeValidator.hpp"
void checkNoDuplicateUse(const ast::Recipe& recipe,
                         cursiv::ValidationAcceptor& accept) const;
```

The type of the first parameter selects the nodes: this check runs on every
`Recipe` node. You do not walk the tree yourself. A large document is checked
on several threads at once, so a check keeps what it computes in local
variables, not in the validator.

```cpp title="src/core/recipe/validation/RecipeValidator.cpp"
#include "recipe/validation/RecipeValidator.hpp"

#include <unordered_set>

namespace recipe {

void RecipeValidator::checkNoDuplicateUse(
    const ast::Recipe& recipe, cursiv::ValidationAcceptor& accept) const {
  std::unordered_set<const ast::Ingredient*> seen;
  for (const ast::Use* const use : recipe.uses) {
    if (use == nullptr) continue;
    const ast::Ingredient* const target = use->ingredient.get();
    if (target != nullptr && !seen.insert(target).second)
      accept.error(*use, "This ingredient is already used in this recipe.")
          .property<&ast::Use::ingredient>();
  }
}

}  // namespace recipe
```

## Choose the diagnostic range

`accept.error(node, message)` underlines the whole node.
`.property<&ast::Use::ingredient>()` underlines only that member:

```
  use Flour 200
      ^^^^^      with .property<>
  ^^^^^^^^^^^^^  without
```

When the source does not write that member, the range stays as it was.

Use `accept.error`, `accept.warning`, `accept.information` or `accept.hint`
for a fixed severity. If the check chooses the severity at runtime, use
`accept.diagnostic(node, severity, message)`. All five forms also accept
a `TextRange` in place of the node.

## Read and edit diagnostic details

Keep using the builder to add a code, tags, related locations or JSON data.
For a published `Diagnostic`, use `diagnostic.details.read()` to inspect
`codeDescription`, `tags`, `relatedInformation` and `data`. Reading a plain
diagnostic needs no allocation. A code action can look up a JSON field
with `diagnostic.dataField("name")`, which returns a null pointer if the
key is absent or the payload is not an object.

Use `diagnostic.details.edit()` to change those fields. Each copy owns
its details, so editing a copy leaves the original intact.

## Register it

In the validator's `.cpp` file, list the methods to run on the instance
held by the language services. Each method takes a node, an acceptor
and optionally a `const cursiv::CancellationToken&`.

```cpp title="src/core/recipe/validation/RecipeValidator.cpp"
services.validationRegistry->registerChecks<&V::checkNoDuplicateUse>(
    *services.validator);
```

Pass multiple methods in order, as in
`registry.registerChecks<&V::checkName, &V::checkBody>(validator)`.
`registerChecks` includes subclasses of the parameter type.
Use `registerExactChecks` for the exact type only. Keep the validator alive
for as long as its checks can run.

Checks registered this way belong to `cursiv::kFast`. For an expensive check,
pass `&cursiv::kSlow` as the second argument of `registerChecks`. By default,
editor updates run built-in diagnostics and fast checks. An explicit
`documentBuilder->build(documents, token)` runs all categories.

An extension can prepare a check with
`cursiv::ValidationCheckRegistration::bind<&V::checkName>(validator)` or
provide its own callback and target type. Both forms go through the
registry's virtual `registerCheck` method. A null target matches every node.

## Check a fact that depends on other files

When only diagnostics depend on other files, let the language’s workspace
service implement `DocumentUpdateListener`. Register it with the document
builder and remove it when the service is destroyed. In `onUpdate`, identify
the affected documents and call
`resetToState(document, DocumentState::IndexedReferences)` on those already
validated. The builder keeps their links and includes them in the current
build. The [Requirements example](https://github.com/ydaveluy/cursiv/blob/main/examples/requirements/src/core/requirements/TestCoverage.cpp)
uses this for test coverage.

For changes that affect linking, extend
[`IndexManager::affectedDocuments`](../reference/services.md#document-lifecycle).

## Skip a node or its children

Override `nodeFilter` in a `DefaultDocumentValidator` subclass to select
nodes for a validation pass. For example, this filter checks a recipe and
skips the checks on its contents.

```cpp
NodeFilter nodeFilter(const cursiv::ValidationOptions&) const override {
  return [](const cursiv::AstNode& node) -> cursiv::ValidateSingleNodeOptions {
    return {.validateChildren = !cursiv::ast_cast<ast::Recipe>(&node)};
  };
}
```

Set `validateNode` to `false` to skip the node's own checks. An empty
`NodeFilter` selects the whole tree without a filtering pass. The scheduler
may call the filter concurrently and finishes filtering before checks start.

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
| Unresolved reference | `linker` (`cursiv::DefaultLinker`) | `createLinkingError` |
| A check that throws | `validationRegistry` (`cursiv::DefaultValidationRegistry`) | `handleException` |

```cpp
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

## Test it

```cpp
auto result = ct::validationHelper(language.language,
    "unit gram\ningredient Flour in gram\n"
    "recipe Twice {\n  use Flour 100\n  use Flour 200\n}\n");

ct::expectError(result, "This ingredient is already used in this recipe.");
result.dispose();
```

Also check that a valid document passes, with `ct::expectNoIssues(result)`.
See [Test your language](../learn/testing.md) for the setup.
