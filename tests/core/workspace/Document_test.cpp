// What a document answers before anything has been derived from its text: the
// URI it is known by, and the first state.

#include "cursiv/workspace/Document.hpp"

#include <atomic>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"
namespace {

cursiv::TextDocument text(std::string uri) {
  return cursiv::TextDocument::create(std::move(uri), "t", 1, "abc");
}

// The text document names the document, unless the caller names it otherwise.
void the_uri_comes_from_the_text() {
  const cursiv::Document a(text("file:///a"));
  CHECK(a.uri == "file:///a");
  CHECK(a.textDocument().getText() == "abc");

  const cursiv::Document b(text("file:///b"), "file:///override");
  CHECK(b.uri == "file:///override");
}

void a_fresh_document_has_derived_nothing() {
  const cursiv::Document d(text("file:///a"));
  CHECK(d.id == cursiv::kNoDocument);
  CHECK(d.state.load() == cursiv::DocumentState::Changed);
  CHECK(!d.hasAst());
  CHECK(!d.parseResult.accepted);
  CHECK(!d.parseRecovered());
  CHECK(d.diagnostics.empty());
  // No other build shares its revision, one at the same URI included.
  CHECK(d.buildRevision != cursiv::Document(text("file:///a")).buildRevision);
  // The result exists -- it is a value, not a pointer -- and is empty.
  CHECK(d.parseResult.cst().size() == 0);
  CHECK(!static_cast<bool>(d.parseResult));
}

// A conversion that failed is not a document the parser repaired.
void only_syntax_counts_as_recovered() {
  cursiv::Document d(text("file:///a"));
  cursiv::ParseDiagnostic bad;
  bad.kind = cursiv::DiagnosticKind::ConversionError;
  d.parseResult.diagnostics.push_back(bad);
  CHECK(!d.parseRecovered());

  cursiv::ParseDiagnostic bound;
  bound.kind = cursiv::DiagnosticKind::Bounded;
  d.parseResult.diagnostics.push_back(bound);
  CHECK(!d.parseRecovered());

  cursiv::ParseDiagnostic repair;
  repair.kind = cursiv::DiagnosticKind::Deleted;
  d.parseResult.diagnostics.push_back(repair);
  CHECK(d.parseRecovered());
}

}  // namespace

int main() {
  the_uri_comes_from_the_text();
  a_fresh_document_has_derived_nothing();
  only_syntax_counts_as_recovered();
  return cursiv::test::report("Document_test");
}
