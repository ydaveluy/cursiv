// Virtual documents: a registered scheme must match the URI exactly, and a
// document in the store is served by URI.

#include "cursiv/content/DefaultTextDocumentContentProvider.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedFoldings.hpp"
#include "cursiv/content/TextDocumentContentProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;

namespace {

using World = support::CoreWorkspace;

[[nodiscard]] std::optional<lsp::TextDocumentContentResult> ask(
    const cursiv::TextDocumentContentProvider& provider,
    const std::string& uri) {
  lsp::TextDocumentContentParams params;
  params.uri = uri;
  return provider.provideTextDocumentContent(params, cursiv::kNoCancel);
}

void a_held_document_is_served_by_uri() {
  const World world;
  world.add("builtin:///lib.ws", "datatype String\n");
  const cursiv::DefaultTextDocumentContentProvider provider(world.shared,
                                                            {"builtin"});
  const std::optional<lsp::TextDocumentContentResult> answer =
      ask(provider, "builtin:///lib.ws");
  CHECK(answer.has_value() && answer->text == "datatype String\n");
  CHECK(!ask(provider, "builtin:///other.ws").has_value());
}

void a_scheme_matches_whatever_its_case() {
  const World world;
  world.add("builtin:///lib.ws", "datatype String\n");
  const cursiv::DefaultTextDocumentContentProvider provider(world.shared,
                                                            {"BuiltIn"});
  CHECK(ask(provider, "builtin:///lib.ws").has_value());
  CHECK(ask(provider, "BuiltIn:///lib.ws").has_value());
  CHECK(!ask(provider, "built:///lib.ws").has_value());
  CHECK(provider.schemes().size() == 1 &&
        provider.schemes().front() == "BuiltIn");
}

void an_undeclared_scheme_answers_nothing() {
  const World world;
  world.add("file:///w/a.ws", "datatype String\n");
  const cursiv::DefaultTextDocumentContentProvider provider(world.shared,
                                                            {"builtin"});
  CHECK(!ask(provider, "file:///w/a.ws").has_value());
  const cursiv::DefaultTextDocumentContentProvider none(world.shared, {});
  CHECK(!ask(none, "file:///w/a.ws").has_value());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_held_document_is_served_by_uri();
  a_scheme_matches_whatever_its_case();
  an_undeclared_scheme_answers_nothing();
  return cursiv::test::report("DefaultTextDocumentContentProvider_test");
}
