#include <chrono>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedFoldings.hpp"
#include "cursiv/ExpectedSelectionRanges.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/SelectionRangeProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/Slowdown.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;

namespace {

using support::UniqueUriWorld;

void a_selection_grows_from_the_word_to_the_document() {
  const UniqueUriWorld world;
  cursiv::test::expectSelectionRanges(*world.ws,
                                      {.text = "<|package p {\n"
                                               "  datatype String\n"
                                               "  <|entity Person {\n"
                                               "    <|<|na<|>me|> : String|>\n"
                                               "  }|>\n"
                                               "}|>\n"},
                                      cursiv::kNoCancel);
}

// A caret just past a word is on it, and on every record the word ends.
void a_caret_past_a_word_grows_through_what_the_word_ends() {
  const UniqueUriWorld world;
  cursiv::test::expectSelectionRanges(*world.ws,
                                      {.text = "<|package p {\n"
                                               "  datatype String\n"
                                               "  <|entity Person {\n"
                                               "    <|name : <|String<|>|>|>\n"
                                               "  }|>\n"
                                               "}|>\n"},
                                      cursiv::kNoCancel);
}

// A caret on nothing still gets an entry, clamped inside the document like
// every other range.
void a_caret_nothing_covers_answers_a_clamped_empty_range() {
  const UniqueUriWorld world;
  const auto check = [&](std::string text, cursiv::Position caret,
                         std::uint32_t column) {
    const auto* doc = world.built(std::move(text));
    const auto ranges = world.ws->selectionRangeProvider->getSelectionRanges(
        *doc, {&caret, 1}, cursiv::kNoCancel);
    CHECK(ranges.size() == 1 &&
          cursiv::test::isRangeEqual(ranges.front().range,
                                     {{1, column}, {1, column}}) &&
          !ranges.front().parent);
  };
  check("entity E {}\n", {5, 3}, 0);
  check("entity E {}\n   \n", {1, 10}, 3);
}

void a_document_without_a_tree_answers_every_cursor() {
  const UniqueUriWorld world;
  const cursiv::Document* const document = world.built("");
  const cursiv::Position positions[] = {{0, 0}, {0, 0}};
  const auto answer = world.ws->selectionRangeProvider->getSelectionRanges(
      *document, positions, cursiv::kNoCancel);
  CHECK(answer.size() == 2);
  for (const lsp::SelectionRange& range : answer) {
    CHECK(cursiv::test::isRangeEqual(range.range, {{0, 0}, {0, 0}}));
    CHECK(range.parent == nullptr);
  }
}

// A caret on each of many records costs the records once, not once a caret.
void many_carets_read_the_records_once() {
  const UniqueUriWorld world;
  std::string text;
  std::vector<cursiv::Position> carets;
  for (std::uint32_t line = 0; line < 80000; ++line) {
    text += "datatype A" + std::to_string(line) + "\n";
    carets.push_back({line, 10});
  }
  const cursiv::Document* const document = world.built(std::move(text));
  const auto begin = std::chrono::steady_clock::now();
  const auto answer = world.ws->selectionRangeProvider->getSelectionRanges(
      *document, carets, cursiv::kNoCancel);
  CHECK(answer.size() == carets.size());
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::seconds(2 * support::kSlowdown));
}

// From a word of a comment, the selection grows to the comment, then to what
// the comment stands in.
void a_comment_is_selected_whole() {
  const UniqueUriWorld world;
  for (const std::string_view comment :
       {"<|/* one <|t<|>wo|>\n three */|>", "<|// tail <|no<|>te|>|>"})
    cursiv::test::expectSelectionRanges(
        *world.ws,
        {.text = "<|entity E {\n  " + std::string(comment) +
                 "\n  name : String\n}|>\n"},
        cursiv::kNoCancel);
}

// A non-ASCII word is one word, and a non-ASCII dash or a stray continuation
// byte ends one.
void a_word_past_ascii_is_read_by_scalar() {
  const UniqueUriWorld world;
  const auto check = [&](std::string_view markedComment) {
    cursiv::test::expectSelectionRanges(
        *world.ws,
        {.text = "entity E {}\n<|/* " + std::string(markedComment) + " */|>\n"},
        cursiv::kNoCancel);
  };
  check("<|Ü<|>ber|> x");
  check("<|a<|>lpha|>—beta");
  check("ab\x80\x80<|<|>cd|>");
  check(
      "<|ab<|>|>\x80\x80"
      "cd");
  check(
      "ab\x80<|>\x80"
      "cd");
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_selection_grows_from_the_word_to_the_document();
  a_caret_past_a_word_grows_through_what_the_word_ends();
  a_caret_nothing_covers_answers_a_clamped_empty_range();
  a_document_without_a_tree_answers_every_cursor();
  a_comment_is_selected_whole();
  a_word_past_ascii_is_read_by_scalar();
  many_carets_read_the_records_once();
  return cursiv::test::report("DefaultSelectionRangeProvider_test");
}
