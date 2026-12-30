# Test helpers

`cursiv::test` builds test documents and checks diagnostics and editor features.
Link your test target to `cursiv::test`, and to `cursiv::lsp` for editor checks.
[Test your language](../learn/testing.md) shows complete test programs.

## Build a test document

| Helper | Header | Result |
|---|---|---|
| `parseHelper(services, text, options)` | `cursiv/ParseHelper.hpp` | A `std::shared_ptr<Document>`, added to the workspace and built |
| `parseDocument(services, text, options)` | `cursiv/ParseHelper.hpp` | The same; throws `ExpectationError` if no AST was built |
| `validationHelper(services, text, options)` | `cursiv/ValidationHelper.hpp` | A `ValidationResult` with the document and its diagnostics |

These helpers resolve references and run validation by default. `parseHelper`
and `parseDocument` take `{.build = {.validation = false}}` to skip validation,
and `{.documentUri = "file:///a.dsl"}` to name the document. `validationHelper`
takes the same options in `parseOptions`, and `{.failOnParsingErrors = true}` to
fail the test when the text does not parse cleanly.

To parse only, use `expectCleanParse(parser, text, message)`, from
`cursiv/ParseHelper.hpp`. It fails when the text gives a diagnostic or no AST, and
returns the `ParseResult`. The optional `message` appears in the failure, such as
the name of the file.

## Check diagnostics

These checks, from `cursiv/ExpectDiagnosticOptions.hpp`, take the result of
`validationHelper`. See
[Check your validation](../learn/testing.md#check-your-validation) for a complete
test.

| Helper | Checks |
|---|---|
| `expectError` | An error with the expected message |
| `expectWarning` | A warning with the expected message |
| `expectNoIssues` | No diagnostics matching the supplied filters, or none at all when called without filters |
| `expectIssue` | A diagnostic matching the supplied options |

A message is exact text or a predicate on `std::string_view`, such as
`contains(text)` or `matches(regex)` from `cursiv/TextPredicate.hpp`. The
optional last argument filters by `offset` and `length` in bytes, `range`,
`code` (a `cursiv::DiagnosticCode`), `source`, `tags`, or a `node` and its
`property`. Every supplied filter must match.
`expectIssue` and `expectNoIssues` also accept a `Document`.

`testCodeAction`, from `cursiv/CodeActionResult.hpp`, checks a quick fix. It
applies the fix offered for the diagnostic with that code, then checks the
resulting text and that the diagnostic is gone. With the Recipe `services` from
[Check editor features](../learn/testing.md#check-editor-features):

```cpp
namespace ct = cursiv::test;

(void)ct::testCodeAction(services,
    {.text = "unit gram\ningredient Flour in grm\n",
     .code = "linking-error",
     .after = "unit gram\ningredient Flour in gram\n"});
```

When several diagnostics have the code, put `<|>` on the one to fix. When
several actions are offered, name one with `title`. Leave `after` out when no
action should be offered.

## Check editor features

Editor helpers take text with markers: `<|>` for the caret and `<|text|>` for
an expected range. If your language uses these characters, choose others with
the `markers` field of the input. The headers are in `cursiv/`:

| Helper | Header | Checks |
|---|---|---|
| `expectCompletion` | `ExpectedCompletion.hpp` | Suggested text at the caret |
| `expectHover` | `ExpectedHover.hpp` | Documentation |
| `expectGoToDefinition` | `ExpectedGoToDefinition.hpp` | A reference's target |
| `expectFindReferences` | `ExpectedFindReferences.hpp` | Uses of a declaration |
| `expectRename` | `ExpectedRename.hpp` | Rename edits and rejected names |
| `expectHighlight` | `ExpectedHighlight.hpp` | Related occurrences |
| `expectSymbols` | `ExpectedSymbols.hpp` | The document outline |
| `expectWorkspaceSymbols` | `ExpectedWorkspaceSymbols.hpp` | Workspace symbol search: takes the shared services and a `query` over the documents already built, with optional symbol kinds |
| `expectFoldings` | `ExpectedFoldings.hpp` | Foldable ranges |
| `expectSelectionRanges` | `ExpectedSelectionRanges.hpp` | The selections from the caret to the outermost marked range |
| `expectSemanticToken` | `DecodedSemanticTokens.hpp` | Semantic highlighting: one token of a type, named as in the legend (`"keyword"`), over a marked range |
| `expectFormatting` | `ExpectFormatting.hpp` | Formatted text after whole-document, range or on-type formatting |

Completion and symbols take a named input type: `ExpectedCompletionItems`,
`ExpectedSymbolsList` or `ExpectedWorkspaceSymbolsList`. With the Recipe
`services` from
[Check editor features](../learn/testing.md#check-editor-features):

```cpp
#include "cursiv/ExpectedCompletion.hpp"

namespace ct = cursiv::test;

ct::expectCompletion(services,
    ct::ExpectedCompletionItems{
        .text = "unit gram\nunit ml\ningredient Flour in <|>",
        .expectedItems = {"gram", "ml"}});
```

To check only part of the answer, use the callback type. `offers(list, label)`
tells whether a completion list has a label:

```cpp
ct::expectCompletion(services,
    ct::ExpectedCompletionCallback{
        .text = "unit gram\ningredient Flour in <|>",
        .assertion = [](const cursiv::lsp::CompletionList& list) {
          CHECK(ct::offers(list, "gram"));
        }});
```

For selection ranges, nest `<|…|>` around each expected step:

```cpp
ct::expectSelectionRanges(services, {.text = "<|unit <|gr<|>am|>|>"},
                          cursiv::kNoCancel);
```

For on-type formatting, put `<|>` just after the typed character in `before`
and set `onType` to that character. `expectSemanticToken` reads the tokens that
`highlightHelper` returns: `tokenType` and `rangeIndex` select one, and
`tokenModifiers` requires an exact modifier mask.

## Test several files together

`TestWorkspace` builds several files together. Its markers have labels:
`<|unit>` is a caret and `<|unit:gram|>` a range. A label has only letters,
digits and `_`. With the Recipe `language` from the same guide:

```cpp
#include "cursiv/TestWorkspace.hpp"

ct::TestWorkspace workspace(*language.shared);
workspace.parse({
    {"file:///flour.recipe", "ingredient Flour in <|unit><|uses:gram|>"},
    {"file:///units.recipe", "unit <|uses><|rename><|unit:gram|>"}
}, cursiv::kNoCancel);
workspace.expectDefinition("file:///flour.recipe", "unit", cursiv::kNoCancel);
workspace.expectReferences("file:///units.recipe", "uses", cursiv::kNoCancel);
workspace.rename("file:///units.recipe", "rename", "kilo", cursiv::kNoCancel);
```

Put one caret in the queried file and mark every expected target with the same
label, in any file. `expectDeclaration`, `expectImplementation` and
`expectTypeDefinition` work like `expectDefinition`. `rename` applies the edits
and rebuilds the files. To edit a file, call `parse` again with its URI and its
new text.

`workspace.at(uri)` returns one file. Its `signatureHelp` and `inlayHints` take a
label and a `CancellationToken`.

To test code that reads files, fill a `cursiv::MemoryFileSystemProvider` with
`addFile(uri, text)`, then pass it to `createLanguage()` as a
`std::unique_ptr`.

## Inspect trees and linking

`cursiv/AstAssertions.hpp` reads the tree of a document:

```cpp
const auto& file = workspace.at("file:///flour.recipe");
const auto* flour =
    ct::findNode<recipe::ast::Ingredient>(*file.document, "Flour");
CHECK(flour != nullptr && flour->unit.get() != nullptr);
CHECK(!file.document->hasLinkingErrors());
```

| Helper | Result |
|---|---|
| `nodes<T>(document)` | The nodes of a type, including its subtypes |
| `findNode<T>(document, name, offset)` | The node with that name, or the innermost one at that offset |
| `findReference<Grammar, Ref>(document, text, range)` | The reference with that text or range |
| `expectEqualAst<Grammar>(expected, actual)` | Compares two trees with their values and reference targets |

`file.range("site")` gives the offsets of a marker, and
`ct::expectIssue(*file.document, {.range = file.lspRange("site")})` checks a
diagnostic there. `applyEdits(document, edits)`, from `cursiv/RangeUtils.hpp`,
returns the document's text with the edits of a provider applied.

## Clean up documents

Editor checks remove their document when they end. `ValidationResult`,
`CodeActionResult` and `TestWorkspace` remove theirs when they are destroyed, so
the declarations of one case do not leak into the next. Destroy them before the
services. To remove the documents sooner, call `dispose()` on a result you
have checked or `clear()` on a `TestWorkspace`.

The documents of `parseHelper` and `parseDocument` stay in the workspace. Pass
the ones to remove to `clearDocuments(services, documents)`, or call
`clearDocuments(services)` to remove them all.

## Assertions and the test exit code

Include `cursiv/Check.hpp`:

| Function or macro | Purpose |
|---|---|
| `CHECK(condition)` | Report a failed assertion with its file and line |
| `REQUIRE(condition)` | The same, then return from the current `void` function or lambda; its caller continues |
| `countExpectations()` | Count failed expectations instead of throwing |
| `report("name")` | Print the result and return a test exit code |
| `readFile(path)` | Read a whole file, or return an empty text when it cannot be read |

Call `countExpectations()` first to report every failure, and return
`report("name")` from `main` so CTest sees the result.

To use another test framework, install a function that receives each
verdict, with the location of the check. For GoogleTest:

```cpp
#include "cursiv/ExpectFunction.hpp"

cursiv::test::setExpectFunction(
    [](std::string_view actual, std::string_view expected,
       std::string_view message, const std::source_location& at) {
      if (actual != expected)
        ADD_FAILURE_AT(at.file_name(), at.line())
            << message << ": expected '" << expected << "' but received '"
            << actual << "'";
    });
```

## Recovery and fuzz

`expectRepairs(parser, folder, "valid.recipe", write)`, from
`cursiv/RecoveryLane.hpp`, repairs every `.recipe` document of a folder and
compares the results with its `REFERENCE.txt`. The other documents are broken
copies of `valid.recipe`. Pass `true` as `write` to regenerate the reference.

`mutationOracle(parser, text)` changes a valid text one byte at a time and checks
that the parser reads each result to its end. `expectRepairs` runs it on the
valid document. `repairedText(parser, text)` returns the tokens, the skipped
spans and the diagnostics of one text, for your own checks.

`fuzzer::lane`, from `cursiv/FuzzLane.hpp`, generates documents and checks their
trees against the grammar. It counts a wrong tree as a failed check and returns
how much it could not check: compare that with 0. Each example language has both
tests in its `tests/` directory.

`expectValidTree(parser, text)`, from `cursiv/ParseHelper.hpp`, checks that the
parser builds a consistent syntax tree for any text, valid or not. Use it to keep
a fuzzer input as a regression test:

```cpp
cursiv::test::expectValidTree(*language.language.parser, text);
```
