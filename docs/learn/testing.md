# Test your language

The scaffold's test parses the sample and checks its abstract syntax tree
(AST). As your language grows, test that:

1. A valid sample parses and produces the expected AST.
2. Each validation reports an invalid case and accepts a valid one.
3. Cross references resolve, and missing targets produce diagnostics.
4. Custom editor providers return the expected results.

The examples use the Recipe language from the [tutorial](walkthrough.md). Run
the tests with:

```bash
ctest --test-dir build --output-on-failure
```

## Check the parse result

In `tests/grammar_test.cpp`, keep the setup and update the AST checks when the
language changes:

```cpp title="tests/grammar_test.cpp"
const auto language = cursiv::createLanguage<
    recipe::RecipeCoreServices, recipe::RecipeSharedCoreServices,
    recipe::install_core_module>();

const std::string text = cursiv::test::readFile(CURSIV_SAMPLE);
CHECK(!text.empty());
const cursiv::ParseResult result =
    cursiv::test::expectCleanParse(*language.language.parser, text);

const auto* const model = result.valueAs<recipe::ast::Model>();
REQUIRE(model != nullptr);
CHECK(model->recipes.size() == 1);
```

`createLanguage` sets up the services of your language. `expectCleanParse`
fails when the parser refuses or repairs the text, and prints each diagnostic
with its position. `valueAs<T>` returns null when the root is not a `T`. The
parser alone does not resolve references or run validation: the next section
does both.

## Check your validation

Add a test executable for your checks, linked to `cursiv::test`:

```cmake title="tests/CMakeLists.txt"
add_executable(recipe_validation_test validation_test.cpp)
target_link_libraries(recipe_validation_test PRIVATE recipeCore cursiv::test)
add_test(NAME recipe_validation_test COMMAND recipe_validation_test)
```

```cpp title="tests/validation_test.cpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "recipe/CoreServices.hpp"

namespace ct = cursiv::test;

void a_duplicate_use_is_refused() {
  const auto language = cursiv::createLanguage<
      recipe::RecipeCoreServices, recipe::RecipeSharedCoreServices,
      recipe::install_core_module>();

  auto result = ct::validationHelper(
      language.language,
      "unit gram\n"
      "ingredient Flour in gram\n"
      "recipe Twice {\n"
      "  use Flour 100\n"
      "  use Flour 200\n"
      "}\n");

  ct::expectError(result, "This ingredient is already used in this recipe.");
}

void a_clean_document_says_nothing() {
  const auto language = cursiv::createLanguage<
      recipe::RecipeCoreServices, recipe::RecipeSharedCoreServices,
      recipe::install_core_module>();

  auto result = ct::validationHelper(
      language.language,
      "unit gram\n"
      "ingredient Flour in gram\n"
      "recipe Once { use Flour 100 }\n");
  ct::expectNoIssues(result);
}

int main() {
  cursiv::test::countExpectations();
  a_duplicate_use_is_refused();
  a_clean_document_says_nothing();
  return cursiv::test::report("recipe_validation_test");
}
```

`validationHelper` parses, links and validates the text, and returns the
diagnostics. `expectError` and `expectWarning` take the expected message and
optional filters, such as an offset, a diagnostic code or an AST property.
`expectNoIssues` expects no diagnostic at all. The document leaves the workspace
when `result` goes out of scope.

An unresolved reference is an error too. With `use Sugar 100` in the text, this
check passes:

```cpp
ct::expectError(result,
                "Could not resolve reference to Ingredient named 'Sugar'.");
```

Without `countExpectations()`, the first failed `expect*` throws an exception.
With it, each failure prints its file, line and message, and the test goes on.
`report` prints the result and returns the exit code that CTest reads. For your own
assertions, use `CHECK(condition)` from `cursiv/Check.hpp`, or
`REQUIRE(condition)` to leave the function when it fails.

## Check editor features

To check editor features, link the test to `recipeLsp` and `cursiv::test`, and
create the services with `createLspLanguage`. In the input text, `<|>` marks the
cursor and `<|text|>` marks an expected range:

```cpp
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/services/LspLanguage.hpp"
#include "recipe/LspModule.hpp"

const auto language = cursiv::createLspLanguage<
    recipe::RecipeServices, recipe::RecipeSharedServices,
    recipe::install_core_module, recipe::install_lsp_module>();
const auto& services = language.language;

ct::expectHover(services, {.text = "/** The gram unit. */\nunit gram\n"
                                   "ingredient Flour in g<|>ram\n",
                           .hover = "The gram unit."});
```

Each check removes its document from the workspace. Completion, go-to-definition,
references, highlights, rename, symbols, folding, semantic tokens and
formatting have similar helpers, listed in
[Test helpers](../reference/test.md#check-editor-features).

## Other tests

The examples also include fuzz tests, which generate documents and check
their trees, and recovery tests, which compare repairs of broken input. See
[Test helpers](../reference/test.md#recovery-and-fuzz).
