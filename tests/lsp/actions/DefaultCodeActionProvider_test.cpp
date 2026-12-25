#include "cursiv/actions/DefaultCodeActionProvider.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedFoldings.hpp"
#include "cursiv/actions/LspDiagnostic.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/Slowdown.hpp"
#include "support/Throws.hpp"
#include "support/Wire.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;

namespace {

using World = support::LspWorkspace;

// A missing `:` that the parser repairs, giving one diagnostic with a quick
// fix.
constexpr const char* kBroken = "datatype String\nentity A { x  String }\n";

[[nodiscard]] lsp::CodeActionParams over(const cursiv::Document& document) {
  lsp::CodeActionParams params;
  params.textDocument.uri = std::string(document.uri);
  params.range = {{0, 0}, {2, 0}};
  return params;
}

[[nodiscard]] bool has_kind(const std::vector<lsp::CodeAction>& actions,
                            std::string_view kind) {
  return std::ranges::any_of(actions, [kind](const lsp::CodeAction& action) {
    return action.kind.has_value() && *action.kind == kind;
  });
}

// A language's own action, of a kind the built-in fix never has.
struct WithSourceAction final : cursiv::DefaultCodeActionProvider {
  void appendCodeActions(const cursiv::Document&, const lsp::CodeActionParams&,
                         std::vector<lsp::CodeAction>& actions,
                         const cursiv::CancellationToken&) const override {
    lsp::CodeAction own;
    own.title = "organize";
    own.kind = lsp::CodeActionKind::Source;
    actions.push_back(std::move(own));
  }
};

// No `only`, or one naming quick fixes or a kind above them, the empty root
// included: the fix is offered. A kind under them names other fixes.
void the_built_in_fix_answers_a_request_that_accepts_quick_fixes() {
  const World world;
  const cursiv::Document* const document =
      world.built("file:///w/a.ws", kBroken);
  const cursiv::DefaultCodeActionProvider provider;

  lsp::CodeActionParams params = over(*document);
  const auto actions =
      provider.getCodeActions(*document, params, cursiv::kNoCancel);
  CHECK(has_kind(actions, lsp::CodeActionKind::QuickFix));
  CHECK(!actions.empty());
  if (!actions.empty()) {
    const lsp::CodeAction& action = actions.front();
    CHECK(action.kind == lsp::CodeActionKind::QuickFix);
    CHECK(action.edit.has_value() && action.edit->changes.has_value());
  }

  const auto offered = [&](std::string only) {
    params.context.only = std::vector<std::string>{std::move(only)};
    return has_kind(
        provider.getCodeActions(*document, params, cursiv::kNoCancel),
        lsp::CodeActionKind::QuickFix);
  };
  CHECK(offered(lsp::CodeActionKind::QuickFix));
  CHECK(offered(""));
  CHECK(!offered("quickfix.other"));
}

void an_only_of_another_kind_withholds_the_fix_and_still_asks_the_hook() {
  const World world;
  const cursiv::Document* const document =
      world.built("file:///w/a.ws", kBroken);
  const WithSourceAction provider;

  lsp::CodeActionParams params = over(*document);
  params.context.only = std::vector<std::string>{lsp::CodeActionKind::Source};
  const std::vector<lsp::CodeAction> actions =
      provider.getCodeActions(*document, params, cursiv::kNoCancel);
  CHECK(actions.size() == 1);
  CHECK(has_kind(actions, lsp::CodeActionKind::Source));
  CHECK(!has_kind(actions, lsp::CodeActionKind::QuickFix));

  // With no `only`, both are offered, the built-in fix first.
  params.context.only = std::nullopt;
  const std::vector<lsp::CodeAction> both =
      provider.getCodeActions(*document, params, cursiv::kNoCancel);
  CHECK(both.size() == 2);
  CHECK(both.front().kind == lsp::CodeActionKind::QuickFix);
  CHECK(both.back().kind == lsp::CodeActionKind::Source);
}

// A fix is dropped once a new text document replaces the one it was computed
// on, since its offsets may be stale. A new version number alone keeps it.
void a_new_text_drops_the_fixes() {
  const World world;
  cursiv::Document* const document = world.built("file:///w/a.ws", kBroken);
  const cursiv::DefaultCodeActionProvider provider;
  const lsp::CodeActionParams params = over(*document);
  CHECK(!provider.getCodeActions(*document, params, cursiv::kNoCancel).empty());

  world.shared.documentFactory->updateTextDocument(*document, {}, 7);
  CHECK(!provider.getCodeActions(*document, params, cursiv::kNoCancel).empty());

  world.shared.documentFactory->attachTextDocument(
      *document,
      cursiv::TextDocument::create(
          document->uri, std::string(document->textDocument().languageId()), 8,
          std::string(document->textDocument().getText())));
  CHECK(provider.getCodeActions(*document, params, cursiv::kNoCancel).empty());
}

void a_misspelt_reference_is_offered_its_neighbour() {
  const World world;
  const cursiv::Document* const document = world.built(
      "file:///w/b.ws", "datatype String\nentity A { x : Strng }\n");
  const cursiv::DefaultCodeActionProvider provider;
  bool offered = false;
  for (const lsp::CodeAction& action :
       provider.getCodeActions(*document, over(*document), cursiv::kNoCancel)) {
    if (action.title != "Replace with 'String'") continue;
    offered = true;
    CHECK(action.edit.has_value() && action.edit->changes.has_value());
    if (!action.edit.has_value() || !action.edit->changes.has_value()) break;
    for (const auto& [uri, edits] : *action.edit->changes)
      for (const cursiv::TextEdit& edit : edits)
        CHECK(edit.newText == "String");
  }
  CHECK(offered);
}

// An editor applies the preferred fix unasked: only a finding with a single
// fix has one.
void a_fix_is_preferred_where_it_is_the_only_one() {
  const auto preferred = [](std::string text) {
    const World world;
    const cursiv::Document* const document =
        world.built("file:///w/b.ws", std::move(text));
    const cursiv::DefaultCodeActionProvider provider;
    std::vector<bool> marks;
    for (const lsp::CodeAction& action :
         provider.getCodeActions(*document, over(*document), cursiv::kNoCancel))
      marks.push_back(action.isPreferred.value_or(false));
    return marks;
  };
  CHECK(preferred("datatype String\nentity A { x : Strng }\n") ==
        std::vector{true});
  CHECK(preferred("datatype String datatype Strong datatype Strung\n"
                  "entity A { x : Strnng }\n") == std::vector(3, false));
}

// One request over every linking error answers each of them.
void a_request_answers_every_linking_error() {
  const World world;
  std::string text = "datatype String\n";
  for (int i = 0; i < 40; ++i)
    text += "entity E" + std::to_string(i) + " { x : Strng }\n";
  cursiv::Document* const document = world.built("file:///w/c.ws", text);

  lsp::CodeActionParams params = over(*document);
  params.range = {{0, 0}, {42, 0}};
  const cursiv::DefaultCodeActionProvider provider;
  const std::vector<lsp::CodeAction> actions =
      provider.getCodeActions(*document, params, cursiv::kNoCancel);
  CHECK(std::ranges::count(actions, std::string("Replace with 'String'"),
                           &lsp::CodeAction::title) == 40);
}

void a_range_touching_no_finding_answers_nothing() {
  const World world;
  const cursiv::Document* const document =
      world.built("file:///w/a.ws", kBroken);
  const cursiv::DefaultCodeActionProvider provider;
  lsp::CodeActionParams params = over(*document);
  params.range = {{0, 0}, {0, 5}};
  CHECK(provider.getCodeActions(*document, params, cursiv::kNoCancel).empty());
}

struct ObservedActions final : cursiv::DefaultCodeActionProvider {
  mutable bool called = false;

  void appendCodeActions(const cursiv::Document&, const lsp::CodeActionParams&,
                         std::vector<lsp::CodeAction>&,
                         const cursiv::CancellationToken&) const override {
    called = true;
  }
};

void cancellation_precedes_a_filter_that_excludes_quick_fixes() {
  const cursiv::Document document(
      cursiv::TextDocument::create("file:///cancel.ws", "workspace", 1, ""));
  const ObservedActions provider;
  lsp::CodeActionParams params;
  params.context.only = std::vector<std::string>{lsp::CodeActionKind::Source};
  cursiv::CancellationTokenSource source;
  source.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)provider.getCodeActions(document, params, source.get_token());
  }));
  CHECK(!provider.called);
  CHECK(provider.getCodeActions(document, params, cursiv::kNoCancel).empty());
  CHECK(provider.called);
}

// A warning on `range` that offers to replace it by each of `fixes`.
[[nodiscard]] cursiv::Diagnostic finding(
    cursiv::TextRange range, std::string message,
    std::initializer_list<std::string> fixes,
    cursiv::JsonValue::Object data = {}) {
  cursiv::Diagnostic diagnostic;
  diagnostic.range = range;
  diagnostic.message = std::move(message);
  diagnostic.source = "audit";
  diagnostic.severity = cursiv::DiagnosticSeverity::Warning;
  for (const std::string& fix : fixes)
    diagnostic.details.edit().quickFixes.push_back({"replace", range, fix});
  diagnostic.details.edit().data.emplace(std::move(data));
  return diagnostic;
}

// A payload of many fields is converted in time linear in them.
void a_wide_payload_is_converted_in_one_pass() {
  const World world;
  cursiv::Document& document =
      *world.built("file:///w/wide.ws", "datatype String\n");
  cursiv::JsonValue::Object data;
  for (std::int64_t i = 0; i < 40000; ++i)
    data["k" + std::to_string(i)] = cursiv::JsonValue(i);
  document.diagnostics.push_back(
      finding({0, 1}, "wide", {"b"}, std::move(data)));

  const auto start = std::chrono::steady_clock::now();
  const cursiv::DefaultCodeActionProvider provider;
  CHECK(provider.getCodeActions(document, over(document), cursiv::kNoCancel)
            .size() == 1);
  CHECK(std::chrono::steady_clock::now() - start <
        std::chrono::seconds(support::kSlowdown));
}

// A fix carries its finding as the server published it, whatever the client
// sends back: nothing, the same, or an older one.
void a_fix_carries_the_published_diagnostic() {
  const World world;
  cursiv::Document& document =
      *world.built("file:///w/a.ws", "datatype String\n");
  cursiv::Diagnostic diagnostic =
      finding({0, 1}, "replace", {"b"},
              {{"numbers", cursiv::JsonValue::Array{cursiv::JsonValue(1.0)}}});
  diagnostic.code = cursiv::DiagnosticCode("audit.replace");
  auto& details = diagnostic.details.edit();
  details.codeDescription = "https://example.test/diagnostic";
  details.tags = {cursiv::DiagnosticTag::Deprecated};
  details.relatedInformation = {
      {.uri = {}, .message = "related", .range = {9, 15}}};
  document.diagnostics.push_back(std::move(diagnostic));

  const lsp::Diagnostic published = cursiv::toLsp(
      document.diagnostics.back(), document, *world.shared.documents);
  lsp::Diagnostic older = published;
  older.data = cursiv::JsonValue("older");

  const cursiv::DefaultCodeActionProvider provider;
  lsp::CodeActionParams params = over(document);
  for (const std::vector<lsp::Diagnostic>& sent :
       {std::vector<lsp::Diagnostic>{}, {published}, {older}}) {
    params.context.diagnostics = sent;
    const std::vector<lsp::CodeAction> actions =
        provider.getCodeActions(document, params, cursiv::kNoCancel);
    CHECK(actions.size() == 1);
    for (const lsp::CodeAction& action : actions)
      CHECK(action.diagnostics.has_value() && action.diagnostics->size() == 1 &&
            support::to_json(action.diagnostics->front()) ==
                support::to_json(published));
  }
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_built_in_fix_answers_a_request_that_accepts_quick_fixes();
  an_only_of_another_kind_withholds_the_fix_and_still_asks_the_hook();
  a_new_text_drops_the_fixes();
  a_range_touching_no_finding_answers_nothing();
  a_misspelt_reference_is_offered_its_neighbour();
  a_fix_is_preferred_where_it_is_the_only_one();
  a_request_answers_every_linking_error();
  cancellation_precedes_a_filter_that_excludes_quick_fixes();
  a_fix_carries_the_published_diagnostic();
  a_wide_payload_is_converted_in_one_pass();
  return cursiv::test::report("DefaultCodeActionProvider_test");
}
