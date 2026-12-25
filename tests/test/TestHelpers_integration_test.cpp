// What every test helper does alike: how it fails, and what it leaves behind.

#include <algorithm>
#include <cstddef>
#include <memory>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/CodeActionResult.hpp"
#include "cursiv/DecodedSemanticTokens.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectedCompletion.hpp"
#include "cursiv/ExpectedFoldings.hpp"
#include "cursiv/ExpectedGoToDefinition.hpp"
#include "cursiv/ExpectedHighlight.hpp"
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/ExpectedRename.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"
#include "support/Throws.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::kBroken;
using support::passes;
using World = support::ModuleWorld;

// Every helper says which marker it wanted and how many the text holds.
void a_missing_marker_is_named() {
  World world;
  CHECK(!passes([&] {
    ct::expectHover(world.language,
                    {.text = "datatype S<|>tring\n", .index = 1});
  }));
  std::vector<std::pair<std::string, std::string>> reported;
  ct::setExpectFunction([&reported](std::string_view actual,
                                    std::string_view expected, std::string_view,
                                    const std::source_location&) {
    if (actual != expected) reported.emplace_back(expected, actual);
  });
  const auto saysMissing = [&reported](std::string_view asked,
                                       std::string_view held) {
    const bool said =
        std::ranges::find(reported, std::pair<std::string, std::string>(
                                        asked, held)) != reported.end();
    reported.clear();
    return said;
  };
  constexpr std::string_view kOne = "datatype <|S<|>tring|>\n";
  constexpr std::string_view kUse =
      "datatype <|String|>\nentity Person {\n  name: <|>String\n}\n";

  ct::expectHover(world.language, {.text = std::string(kOne), .index = 1});
  CHECK(saysMissing("index marker 1", "1 index marker"));
  ct::expectCompletion(
      world.language,
      ct::ExpectedCompletionItems{.text = std::string(kOne), .index = 2});
  CHECK(saysMissing("index marker 2", "1 index marker"));
  ct::expectRename(world.language,
                   {.text = std::string(kOne), .index = 1, .newName = "Text"});
  CHECK(saysMissing("index marker 1", "1 index marker"));
  ct::expectHighlight(world.language, {.text = std::string(kOne), .index = 1});
  CHECK(saysMissing("index marker 1", "1 index marker"));
  ct::expectHighlight(world.language, {.text = std::string(kOne),
                                       .rangeIndex = std::size_t{1}});
  CHECK(saysMissing("range 1", "1 range"));
  ct::expectHighlight(
      world.language,
      {.text = std::string(kOne), .rangeIndex = std::vector<std::size_t>{3}});
  CHECK(saysMissing("range 3", "1 range"));
  ct::expectGoToDefinition(
      world.language,
      {.text = std::string(kUse), .index = 1, .rangeIndex = std::size_t{0}});
  CHECK(saysMissing("index marker 1", "1 index marker"));
  ct::expectGoToDefinition(world.language, {.text = std::string(kUse),
                                            .rangeIndex = std::size_t{1}});
  CHECK(saysMissing("range 1", "1 range"));
  ct::expectGoToDefinition(
      world.language,
      {.text = std::string(kUse), .rangeIndex = std::vector<std::size_t>{2}});
  CHECK(saysMissing("range 2", "1 range"));
  ct::expectSemanticToken(
      ct::highlightHelper(world.language, {.text = "datatype String\n"}),
      {.rangeIndex = 0});
  CHECK(saysMissing("range 0", "0 ranges"));
  ct::setExpectFunction({});
}

// A check that throws removes the document it built: its caller never
// receives the cleanup.
void a_failed_check_leaves_no_document() {
  World world;
  CHECK(!passes([&] {
    ct::expectHover(world.language,
                    {.text = "datatype S<|>tring\n", .hover = "nothing"});
  }));
  CHECK(world.shared.documents->all().empty());

  ct::ValidationHelperOptions strict;
  strict.failOnParsingErrors = true;
  CHECK(!passes([&] {
    (void)ct::validationHelper(world.language, "entity A { x  String }\n",
                               strict);
  }));
  CHECK(world.shared.documents->all().empty());

  CHECK(!passes([&] {
    (void)ct::testCodeAction(world.language, {.text = std::string(kBroken),
                                              .code = "parse-repaired",
                                              .after = "not the fix"});
  }));
  CHECK(world.shared.documents->all().empty());

  // A provider that throws, whatever it throws.
  struct Throwing final : cursiv::CodeActionProvider {
    [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
        const cursiv::Document&, const lsp::CodeActionParams&,
        const cursiv::CancellationToken&) const override {
      throw std::runtime_error("provider");
    }
  };
  world.language.codeActionProvider = std::make_unique<Throwing>();
  CHECK(support::throws<std::runtime_error>([&] {
    (void)ct::testCodeAction(world.language, {.text = std::string(kBroken),
                                              .code = "parse-repaired"});
  }));
  CHECK(world.shared.documents->all().empty());
}

// A check that expects nothing fails in a language without the provider: the
// answer was never asked for.
void a_missing_provider_fails_its_check() {
  World world;
  world.language.completionProvider = nullptr;
  world.language.hoverProvider = nullptr;
  world.language.renameProvider = nullptr;
  world.language.documentSymbolProvider = nullptr;
  world.language.foldingRangeProvider = nullptr;
  world.language.codeActionProvider = nullptr;
  const std::string marked = "datatype S<|>tring\n";
  CHECK(!passes([&] {
    ct::expectCompletion(world.language,
                         ct::ExpectedCompletionItems{.text = marked});
  }));
  CHECK(!passes([&] { ct::expectHover(world.language, {.text = marked}); }));
  CHECK(!passes([&] {
    ct::expectRename(world.language,
                     {.text = marked, .nothingUnderCaret = true});
  }));
  CHECK(!passes([&] {
    ct::expectSymbols(world.language, ct::ExpectedSymbolsList{.text = ""});
  }));
  CHECK(!passes([&] { ct::expectFoldings(world.language, {.text = ""}); }));
  CHECK(!passes([&] {
    (void)ct::testCodeAction(world.language, {.text = std::string(kBroken),
                                              .code = "parse-repaired"});
  }));
}

void a_callback_check_needs_its_assertion() {
  World world;
  CHECK(!passes([&] {
    ct::expectCompletion(world.language,
                         ct::ExpectedCompletionCallback{.text = "<|>"});
  }));
  CHECK(!passes([&] {
    ct::expectSymbols(world.language, ct::ExpectedSymbolsCallback{.text = ""});
  }));
  CHECK(!passes([&] {
    ct::expectWorkspaceSymbols(world.shared,
                               ct::ExpectedWorkspaceSymbolsCallback{});
  }));
}

}  // namespace

int main() {
  a_missing_marker_is_named();
  a_failed_check_leaves_no_document();
  a_missing_provider_fails_its_check();
  a_callback_check_needs_its_assertion();
  return cursiv::test::report("TestHelpers_integration_test");
}
