#include "cursiv/CodeActionResult.hpp"

#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::as_document_changes;
using support::kBroken;
using support::kFixed;
using support::passes;
using World = support::ModuleWorld;

const ct::ExpectedCodeAction kRepair{.text = std::string(kBroken),
                                     .code = "parse-repaired",
                                     .after = std::string(kFixed)};

// The insertion goes after the last token shifted, so the trivia stays
// where the author put it. The fix is checked under the input's URI; the
// input then stays in the workspace until disposed.
void a_repair_is_offered_and_really_fixes() {
  for (const std::string_view uri : {"", "file:///w/fixed.ws"}) {
    World world;
    ct::ParseHelperOptions options;
    options.documentUri = uri;
    bool ran = false;
    try {
      ct::CodeActionResult result =
          ct::testCodeAction(world.language, {.text = std::string(kBroken),
                                              .code = "parse-repaired",
                                              .after = std::string(kFixed),
                                              .parseOptions = options});
      ran = true;
      CHECK(result.action.has_value());
      CHECK(!result.diagnosticsAll.empty());
      CHECK(cursiv::dataCode(result.diagnosticRelevant) == "parse-repaired");
      CHECK(result.document->hasAst());
      CHECK(result.document->textDocument().getText() == kBroken);
      CHECK(uri.empty() || result.document->uri == uri);
      const auto held = world.shared.documents->all();
      CHECK(held.size() == 1);
      if (held.size() == 1) CHECK(held.front() == result.document);
      result.dispose();
    } catch (const std::exception&) {
    }
    CHECK(ran);
    CHECK(world.shared.documents->all().empty());
  }
}

// The language's own actions, their edits filed under another document; with
// `alsoHere`, also under their own, while the other document gets an edit of
// its own.
struct Refiled final : cursiv::CodeActionProvider {
  const cursiv::CodeActionProvider& inner;
  bool alsoHere = false;

  Refiled(const cursiv::CodeActionProvider& provider, bool here)
      : inner(provider), alsoHere(here) {}

  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const cursiv::Document& document, const lsp::CodeActionParams& params,
      const cursiv::CancellationToken& cancel) const override {
    std::vector<lsp::CodeAction> actions =
        inner.getCodeActions(document, params, cancel);
    const std::string here = document.uri;
    const std::string other = "file:///elsewhere.ws";
    for (lsp::CodeAction& action : actions) {
      if (!action.edit.has_value() || !action.edit->changes.has_value())
        continue;
      auto& changes = *action.edit->changes;
      std::vector<cursiv::TextEdit> own = changes[here];
      changes.clear();
      if (alsoHere) {
        changes[here] = own;
        own = {
            cursiv::TextEdit{.range = {}, .newText = "datatype Elsewhere\n"}};
      }
      changes[other] = std::move(own);
    }
    return actions;
  }
};

// Only the edits filed under the diagnosed document change its text.
void a_repair_is_judged_on_its_own_document() {
  for (const bool alsoHere : {false, true}) {
    World world;
    const std::unique_ptr<const cursiv::CodeActionProvider> language =
        std::move(world.language.codeActionProvider);
    world.language.codeActionProvider =
        std::make_unique<Refiled>(*language, alsoHere);
    const bool fixed =
        passes([&] { (void)ct::testCodeAction(world.language, kRepair); });
    CHECK(fixed == alsoHere);
  }
}

// The language's own actions without their edits, which a resolve computes
// again from the request they were offered for.
struct Deferring final : cursiv::CodeActionProvider {
  const cursiv::CodeActionProvider& inner;
  mutable lsp::CodeActionParams asked;

  explicit Deferring(const cursiv::CodeActionProvider& provider)
      : inner(provider) {}

  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const cursiv::Document& document, const lsp::CodeActionParams& params,
      const cursiv::CancellationToken& cancel) const override {
    asked = params;
    std::vector<lsp::CodeAction> actions =
        inner.getCodeActions(document, params, cancel);
    for (lsp::CodeAction& action : actions) action.edit.reset();
    return actions;
  }
  [[nodiscard]] bool resolvesCodeActions() const noexcept override {
    return true;
  }
  [[nodiscard]] lsp::CodeAction resolveCodeAction(
      const cursiv::Document& document, lsp::CodeAction action,
      const cursiv::CancellationToken& cancel) const override {
    for (lsp::CodeAction& full : inner.getCodeActions(document, asked, cancel))
      if (full.title == action.title) return full;
    return action;
  }
};

// An action offered without its edit is resolved before its fix is judged.
void a_deferred_repair_is_resolved_and_fixes() {
  World world;
  const std::unique_ptr<const cursiv::CodeActionProvider> language =
      std::move(world.language.codeActionProvider);
  world.language.codeActionProvider = std::make_unique<Deferring>(*language);
  CHECK(passes([&] { (void)ct::testCodeAction(world.language, kRepair); }));
}

// Three actions for each finding: the language's own, named "Fix", one without
// an edit, and one whose edit repairs nothing.
struct ThreeChoices final : cursiv::CodeActionProvider {
  const cursiv::CodeActionProvider& inner;
  explicit ThreeChoices(const cursiv::CodeActionProvider& provider)
      : inner(provider) {}

  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const cursiv::Document& document, const lsp::CodeActionParams& params,
      const cursiv::CancellationToken& cancel) const override {
    auto actions = inner.getCodeActions(document, params, cancel);
    for (lsp::CodeAction& action : actions) action.title = "Fix";
    actions.push_back({.title = "Explain"});
    lsp::CodeAction& space = actions.emplace_back();
    space.title = "Space";
    space.edit.emplace().changes.emplace()[document.uri] = {
        cursiv::TextEdit{.range = {}, .newText = "\n"}};
    return actions;
  }
};

// Two findings share a code, and each has three actions: the caret chooses the
// finding, the title the action.
void a_fix_is_chosen_among_several() {
  World world;
  const std::unique_ptr<const cursiv::CodeActionProvider> language =
      std::move(world.language.codeActionProvider);
  world.language.codeActionProvider = std::make_unique<ThreeChoices>(*language);
  const auto fixes = [&](std::string text, std::optional<std::string> title,
                         std::string after =
                             "datatype String\nentity A { x  String }\n"
                             "entity B { x:  String }\n") {
    return passes([&] {
      (void)ct::testCodeAction(world.language, {.text = std::move(text),
                                                .code = "parse-repaired",
                                                .after = std::move(after),
                                                .title = std::move(title)});
    });
  };
  const std::string marked =
      "datatype String\nentity A { x  String }\n"
      "entity B { x<|>  String }\n";
  CHECK(fixes(marked, "Fix"));
  CHECK(!fixes(marked, {}));
  CHECK(!fixes(marked, "Explain"));
  CHECK(!fixes(marked, "Absent"));
  // The text is the one expected, but the finding is still there.
  const std::string unmarked = ct::replaceIndices({.text = marked}).output;
  CHECK(!fixes(marked, "Space", "\n" + unmarked));
  // Without a caret the first finding is not chosen either.
  CHECK(!fixes(unmarked, "Fix",
               "datatype String\nentity A { x:  String }\n"
               "entity B { x  String }\n"));
  // The range markers are part of the text.
  ct::ExpectedCodeAction braces = kRepair;
  braces.title = "Fix";
  braces.markers = {.rangeStart = "{", .rangeEnd = "}"};
  CHECK(passes([&] { (void)ct::testCodeAction(world.language, braces); }));
  // Without a text to reach, no action may be offered.
  const auto offersNothing = [&](std::optional<std::string> title) {
    return passes([&] {
      (void)ct::testCodeAction(world.language, {.text = std::string(kBroken),
                                                .code = "parse-repaired",
                                                .title = std::move(title)});
    });
  };
  CHECK(offersNothing("Absent"));
  CHECK(!offersNothing("Fix"));
}

// A provider may file its edits as `documentChanges`: the check reads them.
void an_edit_filed_as_document_changes_is_read() {
  struct Actions final : cursiv::CodeActionProvider {
    const cursiv::CodeActionProvider& inner;
    explicit Actions(const cursiv::CodeActionProvider& provider)
        : inner(provider) {}
    [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
        const cursiv::Document& document, const lsp::CodeActionParams& params,
        const cursiv::CancellationToken& cancel) const override {
      CHECK(params.context.triggerKind == lsp::CodeActionTriggerKind::Invoked);
      CHECK(params.context.diagnostics.size() == 1 &&
            params.context.diagnostics.front().data.has_value() &&
            ct::isRangeEqual(params.context.diagnostics.front().range,
                             params.range));
      std::vector<lsp::CodeAction> actions =
          inner.getCodeActions(document, params, cancel);
      for (lsp::CodeAction& action : actions)
        if (action.edit.has_value()) as_document_changes(*action.edit);
      return actions;
    }
  };
  World world;
  const std::unique_ptr<const cursiv::CodeActionProvider> actions =
      std::move(world.language.codeActionProvider);
  world.language.codeActionProvider = std::make_unique<Actions>(*actions);
  CHECK(passes([&] { (void)ct::testCodeAction(world.language, kRepair); }));
}

}  // namespace

int main() {
  a_repair_is_offered_and_really_fixes();
  a_repair_is_judged_on_its_own_document();
  a_deferred_repair_is_resolved_and_fixes();
  a_fix_is_chosen_among_several();
  an_edit_filed_as_document_changes_is_read();
  return cursiv::test::report("CodeActionResult_test");
}
