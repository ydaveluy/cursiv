#include "cursiv/ExpectDiagnosticOptions.hpp"

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/TextPredicate.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

// The two checks of this language, and the filters that pick one of them out.
void the_findings_are_filtered_by_what_the_check_names() {
  World world;
  ct::ValidationResult result =
      ct::validationHelper(world.language, "datatype string\n");
  CHECK(!result.diagnostics.empty());

  CHECK(passes([&] {
    ct::expectWarning(result, "Type name should start with a capital.");
  }));
  CHECK(passes([&] { ct::expectIssue(result); }));
  // ...and the same finding is not an error.
  CHECK(!passes([&] {
    ct::expectError(result, "Type name should start with a capital.");
  }));

  // The anchor is the `name` member: the offsets pick it out, the range does
  // too, and a neighbouring span picks out nothing.
  CHECK(passes([&] {
    ct::expectWarning(result, "Type name should start with a capital.",
                      {.offset = 9, .length = 6});
  }));
  CHECK(
      passes([&] { ct::expectNoIssues(result, {.offset = 0, .length = 8}); }));
  // An offset alone takes any length.
  CHECK(!passes([&] { ct::expectNoIssues(result, {.offset = 9}); }));
  CHECK(!passes([&] { ct::expectIssue(result, {.offset = 9, .length = 0}); }));
  CHECK(passes([&] {
    ct::expectIssue(result, {.range = cursiv::Range{{0, 9}, {0, 15}}});
  }));

  // The predicate arm of the message, and a message nothing carries.
  CHECK(passes([&] { ct::expectWarning(result, ct::contains("capital")); }));
  CHECK(
      passes([&] { ct::expectWarning(result, ct::matches("^Type .*[.]$")); }));
  CHECK(!passes([&] { ct::expectWarning(result, "no such finding"); }));

  // Filtering on the AST node itself, and on the member that was written.
  CHECK(passes([&] {
    ct::expectIssue(result,
                    {.node = result.document->parseResult.nodes().front(),
                     .property = "name"});
  }));

  CHECK(!passes([&] {
    ct::expectIssue(result,
                    {.node = result.document->parseResult.nodes().front(),
                     .property = "name",
                     .propertyIndex = 1});
  }));
  CHECK(!passes([&] { ct::expectIssue(result, {.propertyIndex = 0}); }));
  CHECK(!passes([&] { ct::expectIssue(result, {.length = 1}); }));
  const auto other = ct::parseDocument(world.language, "datatype string\n");
  CHECK(!passes([&] {
    ct::expectIssue(result, {.node = other->parseResult.nodes().front(),
                             .property = "name"});
  }));
  CHECK(!passes([&] { ct::expectIssue(result, {.property = "name"}); }));
  const std::shared_ptr<cursiv::Document> foreign[] = {other};
  ct::clearDocuments(world.shared, foreign);
  cursiv::Diagnostic eof;
  const auto end = static_cast<cursiv::TextOffset>(
      result.document->textDocument().getText().size());
  eof.range = {end, end};
  eof.source = "my-language";
  eof.details.edit().tags = {cursiv::DiagnosticTag::Unnecessary,
                             cursiv::DiagnosticTag::Deprecated};
  result.diagnostics = {eof};
  CHECK(passes([&] {
    ct::expectIssue(result,
                    {.source = "my-language",
                     .tags = std::vector{cursiv::DiagnosticTag::Deprecated,
                                         cursiv::DiagnosticTag::Unnecessary}});
  }));
  CHECK(!passes(
      [&] { ct::expectIssue(result, {.source = "another-language"}); }));
  CHECK(!passes([&] {
    ct::expectIssue(result,
                    {.tags = std::vector{cursiv::DiagnosticTag::Unnecessary}});
  }));
  CHECK(ct::filterByOptions(result, {.offset = end + 1}).empty());
  CHECK(ct::filterByOptions(result, {.offset = end, .length = 1}).empty());
  result.dispose();
  CHECK(world.shared.documents->all().empty());
}

void diagnostics_print_and_their_payloads_compare() {
  cursiv::Diagnostic one;
  one.range = {4, 9};
  one.message = "said";
  const cursiv::Diagnostic set[] = {one};
  CHECK(ct::printDiagnostics(set) == "offset 4..9: said");

  CHECK(ct::isDiagnosticDataEqual(1, 1.0));
  CHECK(ct::isDiagnosticDataEqual(-0.0, 0));
  CHECK(!ct::isDiagnosticDataEqual(true, 1));
  CHECK(!ct::isDiagnosticDataEqual(1.5, 1));
  CHECK(!ct::isDiagnosticDataEqual(std::int64_t{9007199254740993}, 0x1p53));
  CHECK(!ct::isDiagnosticDataEqual("\x80", "\x81"));
  CHECK(!ct::isDiagnosticDataEqual(std::int64_t{0x7fffffffffffffff}, 0x1p63));

  // The expected payload is a subset: a key it does not name is free.
  cursiv::JsonValue::Object whole;
  whole["code"] = cursiv::JsonValue("x");
  whole["extra"] = cursiv::JsonValue(1);
  cursiv::JsonValue::Object part;
  part["code"] = cursiv::JsonValue("x");
  CHECK(ct::isDiagnosticDataEqual(cursiv::JsonValue(whole),
                                  cursiv::JsonValue(part)));
  cursiv::JsonValue::Object other;
  other["code"] = cursiv::JsonValue("y");
  CHECK(!ct::isDiagnosticDataEqual(cursiv::JsonValue(whole),
                                   cursiv::JsonValue(other)));
  // At every depth, and only between two objects.
  const cursiv::JsonValue::Object inner{{"a", 1}};
  const cursiv::JsonValue::Object both{{"a", 1}, {"b", 2}};
  whole["nested"] = both;
  part["nested"] = inner;
  CHECK(ct::isDiagnosticDataEqual(cursiv::JsonValue(whole),
                                  cursiv::JsonValue(part)));
  CHECK(!ct::isDiagnosticDataEqual(cursiv::JsonValue(whole),
                                   cursiv::JsonValue("x")));
  // An array by position: the leading elements, each read the same way.
  const cursiv::JsonValue held(
      cursiv::JsonValue::Array{cursiv::JsonValue(both), cursiv::JsonValue(3)});
  CHECK(ct::isDiagnosticDataEqual(
      held,
      cursiv::JsonValue(cursiv::JsonValue::Array{cursiv::JsonValue(inner)})));
  CHECK(!ct::isDiagnosticDataEqual(
      held, cursiv::JsonValue(cursiv::JsonValue::Array{cursiv::JsonValue(3)})));
  CHECK(!ct::isDiagnosticDataEqual(
      held, cursiv::JsonValue(cursiv::JsonValue::Array{cursiv::JsonValue(both),
                                                       cursiv::JsonValue(3),
                                                       cursiv::JsonValue(4)})));
}

// A document no validation ran on, or removed since, has nothing to check.
void an_unvalidated_document_passes_no_check() {
  World world;
  const auto removed =
      ct::validationHelper(world.language, "datatype string\n").document;
  CHECK(!passes([&] { ct::expectNoIssues(*removed); }));
  ct::ValidationHelperOptions unchecked;
  unchecked.validation = false;
  const auto result = ct::validationHelper(
      world.language, "entity A { x  String }\n", unchecked);
  CHECK(!passes([&] { ct::expectNoIssues(result); }));
  CHECK(!passes([&] { ct::expectNoIssues(*result.document); }));
}

// What a red test needs to be read: the diagnostics the document does have.
void a_missing_diagnostic_lists_the_others() {
  World world;
  const auto result = ct::validationHelper(world.language, "datatype string\n");
  try {
    ct::expectError(result, "no such finding");
    CHECK(false);
  } catch (const ct::ExpectationError& error) {
    CHECK(!result.diagnostics.empty());
    CHECK(std::string_view(error.what())
              .find(ct::printDiagnostics(result.diagnostics)) !=
          std::string_view::npos);
  }
}

}  // namespace

int main() {
  the_findings_are_filtered_by_what_the_check_names();
  diagnostics_print_and_their_payloads_compare();
  an_unvalidated_document_passes_no_check();
  a_missing_diagnostic_lists_the_others();
  return cursiv::test::report("ExpectDiagnosticOptions_test");
}
