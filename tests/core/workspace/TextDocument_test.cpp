// A document's text: the conversion between bytes, which a parse uses, and
// lines with UTF-16 columns, which a client uses, the edits a client sends, and
// the cursor that walks the text.

#include "cursiv/workspace/TextDocument.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/Throws.hpp"

namespace {

cursiv::TextDocument doc(std::string text) {
  return cursiv::TextDocument::create("file:///t", "t", 1, std::move(text));
}

void a_cancelled_line_index_can_be_retried() {
  std::string text(16 * 1024 - 1, 'a');
  text += "\r\n";
  text.append(16 * 1024 - 1, 'b');
  text += "😀\né";
  const auto d = doc(std::move(text));
  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)d.lineCount(stop.get_token()); }));

  CHECK(d.lineCount(cursiv::kNoCancel) == 3);
  CHECK(d.offsetAt({1, 0}, cursiv::kNoCancel) == 16 * 1024 + 1);
  CHECK(d.offsetAt({1, 16 * 1024 + 1}, cursiv::kNoCancel) == 32 * 1024 + 4);
  CHECK(d.positionAt(32 * 1024 + 7, cursiv::kNoCancel) ==
        (cursiv::Position{2, 1}));
}

void identity_is_readonly() {
  const cursiv::TextDocument d = doc("abc");
  CHECK(d.uri() == "file:///t");
  CHECK(d.languageId() == "t");
  CHECK(d.version() == 1);
  CHECK(d.getText() == "abc");
}

void lines_and_columns() {
  const cursiv::TextDocument d = doc("ab\ncd\n\nef");
  CHECK(d.lineCount(cursiv::kNoCancel) == 4);
  CHECK(d.positionAt(0, cursiv::kNoCancel) == (cursiv::Position{0, 0}));
  CHECK(d.positionAt(1, cursiv::kNoCancel) == (cursiv::Position{0, 1}));
  // The terminator belongs to the line it ends: there is no position inside it.
  CHECK(d.positionAt(2, cursiv::kNoCancel) == (cursiv::Position{0, 2}));
  CHECK(d.positionAt(3, cursiv::kNoCancel) == (cursiv::Position{1, 0}));
  CHECK(d.positionAt(6, cursiv::kNoCancel) ==
        (cursiv::Position{2, 0}));  // the empty line
  CHECK(d.positionAt(7, cursiv::kNoCancel) == (cursiv::Position{3, 0}));
  // Clamped past the end.
  CHECK(d.positionAt(9999, cursiv::kNoCancel) == (cursiv::Position{3, 2}));

  // And back, over everything `positionAt` can produce.
  for (cursiv::TextOffset i = 0; i <= 9; ++i)
    CHECK(d.offsetAt(d.positionAt(i, cursiv::kNoCancel), cursiv::kNoCancel) ==
          i);
  // A line past the end answers the end; a column past its line, that line's.
  CHECK(d.offsetAt({99, 0}, cursiv::kNoCancel) == 9);
  CHECK(d.offsetAt({1, 99}, cursiv::kNoCancel) == 5);
}

// The three LSP line terminators, `\r\n` counting once.
void a_lone_cr_ends_a_line() {
  const cursiv::TextDocument d = doc("a\rb\r\nc\nd");
  CHECK(d.lineCount(cursiv::kNoCancel) == 4);
  CHECK(d.positionAt(2, cursiv::kNoCancel) == (cursiv::Position{1, 0}));
  CHECK(d.positionAt(3, cursiv::kNoCancel) ==
        (cursiv::Position{1, 1}));  // between \r and \n
  CHECK(d.positionAt(5, cursiv::kNoCancel) == (cursiv::Position{2, 0}));
  CHECK(d.positionAt(7, cursiv::kNoCancel) == (cursiv::Position{3, 0}));
  CHECK(d.offsetAt({1, 0}, cursiv::kNoCancel) == 2);
  CHECK(d.offsetAt({2, 0}, cursiv::kNoCancel) == 5);
  CHECK(d.offsetAt({1, 99}, cursiv::kNoCancel) == 3);
}

// What a move leaves behind answers for the text it now holds: nothing.
void a_moved_from_document_forgets_its_lines() {
  cursiv::TextDocument from = doc("ab\ncd");
  CHECK(from.lineCount(cursiv::kNoCancel) == 2);
  const cursiv::TextDocument to = std::move(from);
  CHECK(to.lineCount(cursiv::kNoCancel) == 2);
  CHECK(from.getText().empty());  // NOLINT(bugprone-use-after-move)
  CHECK(from.lineCount(cursiv::kNoCancel) == 1);
  CHECK(from.positionAt(5, cursiv::kNoCancel) == (cursiv::Position{0, 0}));
}

void columns_count_utf16_units() {
  const cursiv::TextDocument d =
      doc("a\xC3\xA9\xF0\x9F\x98\x80"
          "b");
  // a(1 byte) e-acute(2 bytes, 1 unit) emoji(4 bytes, 2 units) b
  CHECK(d.positionAt(0, cursiv::kNoCancel) == (cursiv::Position{0, 0}));
  CHECK(d.positionAt(1, cursiv::kNoCancel) ==
        (cursiv::Position{0, 1}));  // after 'a'
  CHECK(d.positionAt(3, cursiv::kNoCancel) ==
        (cursiv::Position{0, 2}));  // after the e-acute
  CHECK(d.positionAt(7, cursiv::kNoCancel) ==
        (cursiv::Position{0, 4}));  // after the emoji: +2
  CHECK(d.offsetAt({0, 4}, cursiv::kNoCancel) == 7);
  CHECK(d.offsetAt({0, 2}, cursiv::kNoCancel) == 3);
}

void a_range_is_a_pair() {
  const cursiv::TextDocument d = doc("ab\ncd");
  CHECK(d.rangeAt(1, 4, cursiv::kNoCancel) == (cursiv::Range{{0, 1}, {1, 1}}));
  // `end` before `begin` is an empty range at `begin`.
  CHECK(d.rangeAt(4, 1, cursiv::kNoCancel) == (cursiv::Range{{1, 1}, {1, 1}}));
  CHECK(d.getText({{0, 1}, {1, 1}}, cursiv::kNoCancel) == "b\nc");
  CHECK(d.getText({{1, 1}, {0, 1}}, cursiv::kNoCancel) == "b\nc");
}

void changes_apply_in_order() {
  cursiv::TextDocument d = doc("hello world");
  const std::vector<cursiv::TextDocumentContentChangeEvent> changes = {
      {cursiv::Range{{0, 0}, {0, 5}}, "goodbye"},
      // Written against the text the first change left.
      {cursiv::Range{{0, 8}, {0, 13}}, "there"},
  };
  cursiv::TextDocument::update(d, changes, 7);
  CHECK(d.getText() == "goodbye there");
  CHECK(d.version() == 7);

  // A change with no range replaces the whole text.
  const std::vector<cursiv::TextDocumentContentChangeEvent> whole = {
      {std::nullopt, "reset"}};
  cursiv::TextDocument::update(d, whole, 8);
  CHECK(d.getText() == "reset");
}

// What `d` answers, in both units, is what a document built from its text
// answers.
void answers_like_a_fresh_document(const cursiv::TextDocument& d) {
  const cursiv::TextDocument fresh = doc(std::string(d.getText()));
  CHECK(d.lineCount(cursiv::kNoCancel) == fresh.lineCount(cursiv::kNoCancel));
  for (cursiv::TextOffset at = 0; at <= d.getText().size() + 1; ++at)
    CHECK(d.positionAt(at, cursiv::kNoCancel) ==
          fresh.positionAt(at, cursiv::kNoCancel));
  for (std::uint32_t line = 0; line <= fresh.lineCount(cursiv::kNoCancel);
       ++line) {
    const cursiv::TextOffset begin =
        fresh.offsetAt({line, 0}, cursiv::kNoCancel);
    const cursiv::TextOffset end =
        fresh.offsetAt({line, ~0U}, cursiv::kNoCancel);
    for (std::uint32_t column = 0; column <= end - begin + 1; ++column)
      CHECK(d.offsetAt({line, column}, cursiv::kNoCancel) ==
            fresh.offsetAt({line, column}, cursiv::kNoCancel));
  }
}

// One update's changes, each against the text the ones before it left: the
// document holds the expected text and answers like one built from it.
void update_answers_like_a_fresh_document(
    std::string text,
    const std::vector<cursiv::TextDocumentContentChangeEvent>& changes) {
  cursiv::TextDocument d = doc(text);
  CHECK(d.lineCount(cursiv::kNoCancel) != 0);
  for (const cursiv::TextDocumentContentChangeEvent& change : changes) {
    const cursiv::TextDocument before = doc(text);
    std::size_t from = before.offsetAt(change.range->start, cursiv::kNoCancel);
    std::size_t to = before.offsetAt(change.range->end, cursiv::kNoCancel);
    if (to < from) std::swap(from, to);
    text.replace(from, to - from, change.text);
  }
  cursiv::TextDocument::update(d, changes, 2);
  CHECK(d.getText() == text);
  answers_like_a_fresh_document(d);
}

// A moved document keeps the lines its source has read and still answers for
// its text, constructed or assigned.
void a_moved_document_keeps_its_lines() {
  const std::string text = "ab\ncd\r\nef\n\xc3\xa9g\nh";
  cursiv::TextDocument source = doc(text);
  CHECK(source.lineCount(cursiv::kNoCancel) == 5);
  cursiv::TextDocument moved = std::move(source);
  CHECK(moved.getText() == text);
  answers_like_a_fresh_document(moved);
  cursiv::TextDocument assigned = doc("z");
  assigned = std::move(moved);
  answers_like_a_fresh_document(assigned);
}

// Ranged changes keep the lines right: `\r\n` formed or broken at either edge,
// terminators added or removed, the empty last line, valid and ill-formed
// UTF-8, many changes per update, more than 64 lines.
void ranged_changes_keep_the_lines_right() {
  using Change = cursiv::TextDocumentContentChangeEvent;
  const auto at = [](std::uint32_t line, std::uint32_t column,
                     std::uint32_t toLine, std::uint32_t toColumn,
                     std::string text) {
    return Change{cursiv::Range{{line, column}, {toLine, toColumn}},
                  std::move(text)};
  };
  // A `\n` after a lone `\r` joins it, at the start and at the end.
  update_answers_like_a_fresh_document("a\rb", {at(1, 0, 1, 0, "\nx")});
  update_answers_like_a_fresh_document("a\nb", {at(0, 1, 0, 1, "\r")});
  update_answers_like_a_fresh_document("a\rXY\nb", {at(1, 0, 1, 2, "")});
  // A pair broken by what comes between or replaces one of its ends.
  update_answers_like_a_fresh_document("a\r\nb", {at(0, 0, 1, 0, "a\r")});
  update_answers_like_a_fresh_document("a\r\nb", {at(0, 1, 1, 0, "\rx\n")});
  // Terminators inserted, deleted, and the empty last line.
  update_answers_like_a_fresh_document("ab\ncd\n", {at(0, 1, 0, 1, "\n\n")});
  update_answers_like_a_fresh_document("ab\ncd\n", {at(0, 2, 1, 0, "")});
  update_answers_like_a_fresh_document("ab\ncd\n", {at(1, 2, 2, 0, "")});
  update_answers_like_a_fresh_document("ab\ncd\n", {at(2, 0, 2, 0, "e\r")});
  // Same length, with a line added or removed: the later lines stay.
  update_answers_like_a_fresh_document("ab\ncd\nef\n", {at(0, 1, 0, 2, "\n")});
  update_answers_like_a_fresh_document("ab\ncd\nef\n", {at(0, 2, 1, 0, "x")});
  update_answers_like_a_fresh_document("ab\ncd\nef\n", {at(1, 0, 1, 1, "z")});
  // Valid and ill-formed UTF-8 on the lines a change touches.
  update_answers_like_a_fresh_document(
      "\xc3\xa9t\xc3\xa9\nabc\xff\n\xf0\x9f\x98\x80",
      {at(0, 1, 1, 1, "\xe2\x82"), at(0, 0, 0, 0, "\xac"),
       at(1, 3, 2, 1, "\n\xff\r")});

  // Random changes over random texts made of the pieces above.
  constexpr std::string_view kPieces[] = {
      "abcdefghij", "a",        "\r",       "\n",
      "\r\n",       "\n\n\n",   "\xc3\xa9", "\xf0\x9f\x98\x80",
      "\xff",       "\xe2\x82", "\xac",     ""};
  unsigned x = 11;
  const auto next = [&x](std::size_t bound) {
    x = (x * 1103515245U) + 12345U;
    return static_cast<std::size_t>((x >> 8U) % bound);
  };
  const auto pieces = [&](std::size_t most) {
    std::string text;
    for (std::size_t n = next(most + 1); n > 0; --n)
      text += kPieces[next(std::size(kPieces))];
    return text;
  };
  for (int round = 0; round < 400; ++round) {
    const std::string text = pieces(200);
    std::vector<Change> changes;
    std::string now = text;
    for (std::size_t n = 1 + next(12); n > 0; --n) {
      const cursiv::TextDocument current = doc(now);
      const cursiv::Position start = current.positionAt(
          static_cast<cursiv::TextOffset>(next(now.size() + 1)),
          cursiv::kNoCancel);
      const cursiv::Position end = current.positionAt(
          static_cast<cursiv::TextOffset>(next(now.size() + 1)),
          cursiv::kNoCancel);
      changes.push_back({cursiv::Range{start, end}, pieces(4)});
      std::size_t from = current.offsetAt(start, cursiv::kNoCancel);
      std::size_t to = current.offsetAt(end, cursiv::kNoCancel);
      if (to < from) std::swap(from, to);
      now.replace(from, to - from, changes.back().text);
    }
    update_answers_like_a_fresh_document(text, changes);
  }
}

// Edits are the other way round: they are all written against the same text,
// so applying them front to back would move the ground under the later ones.
void edits_leave_the_document_alone() {
  const cursiv::TextDocument d = doc("one two three");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 0}, {0, 3}}, "1"},
      {{{0, 8}, {0, 13}}, "3"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) ==
        "1 two 3");
  std::stop_source request;
  request.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)cursiv::TextDocument::applyEdits(d, edits, request.get_token());
  }));
  CHECK(d.getText() == "one two three");  // untouched
}

// Two insertions at the same point keep their array order.
void equal_starts_keep_the_array_order() {
  const cursiv::TextDocument d = doc("ab");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 1}, {0, 1}}, "X"},
      {{{0, 1}, {0, 1}}, "Y"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) ==
        "aXYb");
}

// An inverted range is straightened -- a replacement, never an insertion.
void an_inverted_range_is_straightened() {
  const cursiv::TextDocument d = doc("abcd");
  const std::vector<cursiv::TextEdit> edits = {{{{0, 3}, {0, 1}}, "Z"}};
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) == "aZd");
}

void edits_are_sorted_after_normalizing_their_ranges() {
  const cursiv::TextDocument d = doc("0123456789");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 8}, {0, 8}}, "I"},
      {{{0, 8}, {0, 6}}, "R"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) ==
        "012345RI89");
  const std::vector<cursiv::TextEdit> clamped = {
      {{{0, 99}, {0, 99}}, "A"},
      {{{0, 10}, {0, 10}}, "B"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, clamped, cursiv::kNoCancel) ==
        "0123456789BA");
}

// Overlapping edits are refused, never silently merged into corrupt text.
void overlapping_edits_are_refused() {
  const cursiv::TextDocument d = doc("abcdef");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 0}, {0, 3}}, "X"},
      {{{0, 2}, {0, 5}}, "Y"},
  };
  CHECK(support::throws<std::invalid_argument>([&] {
    (void)cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel);
  }));
  // Touching is legal: one edit may end where the next starts.
  const std::vector<cursiv::TextEdit> touching = {
      {{{0, 0}, {0, 2}}, "X"},
      {{{0, 2}, {0, 4}}, "Y"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, touching, cursiv::kNoCancel) ==
        "XYef");
}

// The column of a line that holds no lead byte is its byte column, and the
// index says so per line: a line with an accent on it still counts its units,
// and a line whose accent stands past the offset counts them too.
void an_ascii_line_answers_in_bytes() {
  const cursiv::TextDocument d =
      doc("plain\nca\xC3\xA7"
          "a\nplain\n\xC3\xA9nd");
  CHECK(d.lineCount(cursiv::kNoCancel) == 4);
  CHECK(d.positionAt(5, cursiv::kNoCancel) == (cursiv::Position{0, 5}));
  // `ca`, the c-cedilla (one unit for two bytes), then `a`.
  CHECK(d.positionAt(11, cursiv::kNoCancel) == (cursiv::Position{1, 4}));
  CHECK(d.offsetAt({1, 4}, cursiv::kNoCancel) == 11);
  CHECK(d.offsetAt({1, 2}, cursiv::kNoCancel) == 8);
  CHECK(d.positionAt(17, cursiv::kNoCancel) == (cursiv::Position{2, 5}));
  CHECK(d.positionAt(21, cursiv::kNoCancel) == (cursiv::Position{3, 2}));
}

// Mixed terminators preserve empty lines and UTF-16 columns at every alignment.
void mixed_line_breaks_at_every_alignment() {
  for (cursiv::TextOffset n = 0; n <= 32; ++n) {
    const std::string prefix(n, 'x');
    const auto d =
        doc(prefix + "\r\n" + prefix + "\xC3\xA9j\n\n\r\r\n0123456789abcdef");
    CHECK(d.lineCount(cursiv::kNoCancel) == 6);
    CHECK(d.positionAt(n, cursiv::kNoCancel) == (cursiv::Position{0, n}));
    CHECK(d.positionAt(n + 1, cursiv::kNoCancel) == (cursiv::Position{0, n}));
    CHECK(d.positionAt(n + 2, cursiv::kNoCancel) == (cursiv::Position{1, 0}));
    CHECK(d.positionAt(2 * n + 5, cursiv::kNoCancel) ==
          (cursiv::Position{1, n + 2}));
    CHECK(d.offsetAt({1, n + 1}, cursiv::kNoCancel) == 2 * n + 4);
    CHECK(d.offsetAt({2, 0}, cursiv::kNoCancel) == 2 * n + 6);
    CHECK(d.offsetAt({3, 0}, cursiv::kNoCancel) == 2 * n + 7);
    CHECK(d.offsetAt({4, 0}, cursiv::kNoCancel) == 2 * n + 8);
    CHECK(d.offsetAt({5, 0}, cursiv::kNoCancel) == 2 * n + 10);
  }
}

// One bit per line: the word the bits live in fills at 64, and the line that
// crosses the boundary is the one to ask.
void the_flag_holds_past_sixty_four_lines() {
  std::string text;
  for (int i = 0; i < 70; ++i) text += i == 65 ? "\xC3\xA9x\n" : "ab\n";
  const cursiv::TextDocument d = doc(text);
  CHECK(d.lineCount(cursiv::kNoCancel) == 71);
  CHECK(d.positionAt(cursiv::TextOffset(64 * 3 + 2), cursiv::kNoCancel) ==
        (cursiv::Position{64, 2}));
  // Line 65 is `<e-acute>x`: three bytes, two units.
  CHECK(d.positionAt(cursiv::TextOffset(65 * 3 + 3), cursiv::kNoCancel) ==
        (cursiv::Position{65, 2}));
  CHECK(d.offsetAt({65, 2}, cursiv::kNoCancel) == 65 * 3 + 3);
  CHECK(d.positionAt(cursiv::TextOffset(65 * 3 + 4 + 2), cursiv::kNoCancel) ==
        (cursiv::Position{66, 2}));
}

// Far into a long line that is not ASCII, a column costs a block of the line,
// not the line before it.
void a_far_column_costs_a_block_of_its_line() {
  constexpr cursiv::TextOffset kUnits = 1U << 22;
  std::string text;
  text.reserve(2 * kUnits + 2);
  for (cursiv::TextOffset i = 0; i < kUnits; ++i) text += "\xC3\xA9";
  text += "\nz";
  const cursiv::TextDocument d = doc(std::move(text));
  const auto start = std::chrono::steady_clock::now();
  for (cursiv::TextOffset k = 1; k <= 4000; ++k) {
    const cursiv::TextOffset at = 2 * (kUnits - k);
    CHECK(d.positionAt(at, cursiv::kNoCancel) == (cursiv::Position{0, at / 2}));
    CHECK(d.offsetAt({0, at / 2}, cursiv::kNoCancel) == at);
    CHECK(d.rangeAt(at, at + 2, cursiv::kNoCancel) ==
          (cursiv::Range{{0, at / 2}, {0, at / 2 + 1}}));
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}

// A column near the start of a long line that is not ASCII, or past its end,
// costs no count of the line, even after an edit elsewhere drops what was
// counted on it.
void a_line_end_costs_no_count_of_its_line() {
  constexpr cursiv::TextOffset kUnits = 1U << 22;
  std::string text;
  text.reserve(2 * kUnits + 2);
  for (cursiv::TextOffset i = 0; i < kUnits; ++i) text += "\xC3\xA9";
  text += "\nz";
  cursiv::TextDocument d = doc(std::move(text));
  const auto start = std::chrono::steady_clock::now();
  for (std::uint32_t k = 0; k < 2000; ++k) {
    const cursiv::TextDocumentContentChangeEvent change{
        cursiv::Range{{1, k + 1}, {1, k + 1}}, "z"};
    cursiv::TextDocument::update(d, std::span(&change, 1), k + 2);
    CHECK(d.offsetAt({0, 0}, cursiv::kNoCancel) == 0);
    CHECK(d.offsetAt({0, 1000}, cursiv::kNoCancel) == 2000);
    CHECK(d.offsetAt({0, ~0U}, cursiv::kNoCancel) == 2 * kUnits);
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
  CHECK(d.offsetAt({0, kUnits - 1}, cursiv::kNoCancel) == 2 * kUnits - 2);
  CHECK(d.offsetAt({0, kUnits}, cursiv::kNoCancel) == 2 * kUnits);
}

// A text that is not UTF-8 -- a Latin-1 file read from disk -- counts as an
// editor decoding it with replacement shows it: each maximal ill-formed
// subpart is one U+FFFD, one unit. The column never goes back.
void an_ill_formed_subpart_is_one_replacement() {
  const cursiv::TextDocument illFormed =
      doc("\xB0\xB0"
          "abcdefgh");
  CHECK(illFormed.positionAt(7, cursiv::kNoCancel).character == 7);
  CHECK(illFormed.positionAt(8, cursiv::kNoCancel).character == 8);
  const cursiv::Range r = illFormed.rangeAt(7, 8, cursiv::kNoCancel);
  CHECK(r.start.character <= r.end.character);
  CHECK(illFormed.offsetAt({0, 8}, cursiv::kNoCancel) == 8);
  // A Latin-1 e-acute reads as a lead whose sequence never comes.
  const cursiv::TextDocument latin1 =
      doc("\xE9"
          "abcdefghij");
  CHECK(latin1.positionAt(8, cursiv::kNoCancel).character == 8);
  CHECK(latin1.offsetAt({0, 1}, cursiv::kNoCancel) == 1);
  // A well-formed prefix cut short is one subpart, not one per byte.
  CHECK(doc("\xE2\x82"
            "A")
            .positionAt(3, cursiv::kNoCancel)
            .character == 2);
  // Overlong, surrogate and out-of-range forms are a subpart per byte.
  CHECK(doc("\xC0\x80").positionAt(2, cursiv::kNoCancel).character == 2);
  CHECK(doc("\xED\xA0\x80").positionAt(3, cursiv::kNoCancel).character == 3);
  CHECK(doc("\xF4\x90\x80\x80").positionAt(4, cursiv::kNoCancel).character ==
        4);
  CHECK(doc("\xF5z").positionAt(2, cursiv::kNoCancel).character == 2);
}

// A decoder written from the Encoding Standard's UTF-8 decoder, one item per
// scalar or U+FFFD: where it starts, how many bytes, how many units.
struct Item {
  std::size_t start;
  std::size_t units;
};

std::vector<Item> replacing_decode(std::string_view text) {
  std::vector<Item> items;
  std::size_t needed = 0, seen = 0, start = 0;
  unsigned lower = 0x80, upper = 0xBF;
  for (std::size_t i = 0; i < text.size();) {
    const auto b = static_cast<unsigned char>(text[i]);
    if (needed == 0) {
      start = i;
      if (b <= 0x7F) {
        items.push_back({i, 1});
      } else if (b >= 0xC2 && b <= 0xDF) {
        needed = 1;
      } else if (b >= 0xE0 && b <= 0xEF) {
        if (b == 0xE0) lower = 0xA0;
        if (b == 0xED) upper = 0x9F;
        needed = 2;
      } else if (b >= 0xF0 && b <= 0xF4) {
        if (b == 0xF0) lower = 0x90;
        if (b == 0xF4) upper = 0x8F;
        needed = 3;
      } else {
        items.push_back({i, 1});
      }
      ++i;
      continue;
    }
    if (b < lower || b > upper) {
      // The sequence so far is one replacement; this byte is read again.
      items.push_back({start, 1});
      needed = seen = 0;
      lower = 0x80;
      upper = 0xBF;
      continue;
    }
    lower = 0x80;
    upper = 0xBF;
    ++i;
    if (++seen == needed) {
      items.push_back({start, needed == 3 ? 2u : 1u});
      needed = seen = 0;
    }
  }
  if (needed != 0) items.push_back({start, 1});
  return items;
}

// Every offset of random lines -- well-formed runs long enough for the word
// count, invalid and truncated bytes between them -- against that decoder, and
// every column back.
void ill_formed_text_answers_what_a_replacing_decoder_answers() {
  constexpr std::string_view kPieces[] = {"abcdefgh",
                                          "a",
                                          "\xc3\xa9",
                                          "\xe2\x82\xac",
                                          "\xf0\x9f\x98\x80",
                                          "\n",
                                          "\r\n",
                                          "\r",
                                          "\x80",
                                          "\xbf",
                                          "\xc3",
                                          "\xe2\x82",
                                          "\xf0\x9f\x98",
                                          "\xc0\x80",
                                          "\xed\xa0\x80",
                                          "\xf5",
                                          "\xff"};
  constexpr std::size_t kCount = std::size(kPieces);
  unsigned x = 7;
  for (int round = 0; round < 1500; ++round) {
    std::string text;
    const int pieces = 1 + static_cast<int>((x >> 8U) % 24);
    for (int i = 0; i < pieces; ++i) {
      x = (x * 1103515245U) + 12345U;
      text += kPieces[(x >> 16U) % kCount];
    }
    const cursiv::TextDocument d = doc(text);
    const std::vector<Item> items = replacing_decode(text);
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 0; i < text.size();) {
      if (text[i] == '\r')
        starts.push_back(i +=
                         (i + 1 < text.size() && text[i + 1] == '\n') ? 2 : 1);
      else if (text[i] == '\n')
        starts.push_back(++i);
      else
        ++i;
    }
    std::uint32_t last = 0;
    std::size_t lastLine = 0;
    for (std::size_t off = 0; off <= text.size(); ++off) {
      std::size_t line = 0;
      for (std::size_t i = 0; i < starts.size(); ++i)
        if (starts[i] <= off) line = i;
      std::size_t end =
          line + 1 < starts.size() ? starts[line + 1] : text.size();
      while (end > starts[line] &&
             (text[end - 1] == '\n' || text[end - 1] == '\r'))
        --end;
      const std::size_t clamped = off > end ? end : off;
      std::uint32_t want = 0;
      for (const Item& item : items)
        if (item.start >= starts[line] && item.start < clamped)
          want += static_cast<std::uint32_t>(item.units);
      const cursiv::Position at =
          d.positionAt(static_cast<cursiv::TextOffset>(off), cursiv::kNoCancel);
      CHECK(at.line == line);
      CHECK(at.character == want);
      if (line == lastLine) CHECK(at.character >= last);
      last = at.character;
      lastLine = line;
    }
    // Back: a column maps to the first item that reaches it.
    for (std::size_t line = 0; line < starts.size(); ++line) {
      std::size_t end =
          line + 1 < starts.size() ? starts[line + 1] : text.size();
      while (end > starts[line] &&
             (text[end - 1] == '\n' || text[end - 1] == '\r'))
        --end;
      std::uint32_t total = 0;
      std::vector<std::pair<std::size_t, std::uint32_t>> bounds;
      for (const Item& item : items)
        if (item.start >= starts[line] && item.start < end) {
          bounds.emplace_back(item.start, total);
          total += static_cast<std::uint32_t>(item.units);
        }
      for (std::uint32_t column = 0; column <= total + 1; ++column) {
        std::size_t want = end;
        for (const auto& [start, before] : bounds)
          if (before >= column) {
            want = start;
            break;
          }
        CHECK(d.offsetAt({static_cast<std::uint32_t>(line), column},
                         cursiv::kNoCancel) == want);
      }
    }
  }
}

// A line many blocks long, ill-formed bytes included, answers what the
// replacing decoder answers: both ways, and from a cursor that starts far in.
void a_long_line_answers_what_a_replacing_decoder_answers() {
  constexpr std::string_view kPieces[] = {
      "abcdefgh", "a",    "\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\x98\x80",
      "\x80",     "\xc3", "\xe2\x82", "\xf0\x9f\x98", "\xed\xa0\x80",
      "\xff"};
  unsigned x = 11;
  for (int round = 0; round < 8; ++round) {
    std::string text;
    while (text.size() < 5 * 4096 + 77) {
      x = (x * 1103515245U) + 12345U;
      text += kPieces[(x >> 16U) % std::size(kPieces)];
    }
    const std::size_t end = text.size();
    text += "\nz\xc3\xa9";
    cursiv::TextDocument d = doc(text);
    std::uint32_t column = 0;
    std::size_t k = 0;
    for (const Item& item : replacing_decode(text)) {
      if (item.start >= end) break;
      const auto at = static_cast<cursiv::TextOffset>(item.start);
      CHECK(d.positionAt(at, cursiv::kNoCancel) ==
            (cursiv::Position{0, column}));
      CHECK(d.offsetAt({0, column}, cursiv::kNoCancel) == at);
      if (++k % 97 == 0) {
        cursiv::TextDocument::Cursor cursor(d, at, cursiv::kNoCancel);
        CHECK(cursor.positionAt(at) == (cursiv::Position{0, column}));
      }
      column += static_cast<std::uint32_t>(item.units);
    }
    CHECK(d.positionAt(static_cast<cursiv::TextOffset>(end),
                       cursiv::kNoCancel) == (cursiv::Position{0, column}));
    CHECK(d.offsetAt({0, column + 1}, cursiv::kNoCancel) == end);
    // An edit before the marks moves every column after it.
    const cursiv::TextDocumentContentChangeEvent change{
        cursiv::Range{{0, 0}, {0, 0}}, "\xf0\x9f\x98\x80"};
    cursiv::TextDocument::update(d, std::span(&change, 1), 2);
    CHECK(d.positionAt(static_cast<cursiv::TextOffset>(end + 4),
                       cursiv::kNoCancel) == (cursiv::Position{0, column + 2}));
    CHECK(d.offsetAt({0, column + 2}, cursiv::kNoCancel) == end + 4);
  }
}

using cursiv::TextDocument;
using cursiv::TextOffset;
using Cursor = cursiv::TextDocument::Cursor;

void matches_position_at(const std::string& text) {
  const auto document = TextDocument::create("file:///cursor", "test", 1, text);
  const auto size = static_cast<TextOffset>(text.size());
  for (const TextOffset first : {TextOffset{0}, size / 2, size}) {
    Cursor cursor(document, first, cursiv::kNoCancel);
    for (TextOffset offset = first; offset <= size; ++offset) {
      const auto expected = document.positionAt(offset, cursiv::kNoCancel);
      CHECK(cursor.positionAt(offset) == expected);
      CHECK(cursor.positionAt(offset) == expected);
    }
    CHECK(cursor.positionAt(std::numeric_limits<TextOffset>::max()) ==
          document.positionAt(std::numeric_limits<TextOffset>::max(),
                              cursiv::kNoCancel));
  }
}

void unicode_and_line_boundaries() {
  for (const std::string_view text : {
           "",
           "ascii",
           "\n\r\r\n",
           "a\rb\r\nc\nd\r\n",
           "a\xc3\xa9\xf0\x9f\x98\x80z\r\n\xe4\xb8\xad\n",
           "\xe2\x82"
           "A\r\n\xc0\x80\xed\xa0\x80\xf4\x90\x80\x80",
           "abcdefgh\xf0\x9f\x98\x80\xe2\x82\xacijklmnop",
       })
    matches_position_at(std::string(text));

  std::string manyLines;
  for (int i = 0; i < 140; ++i)
    manyLines += i % 3 == 0 ? "\xc3\xa9\xf0\x9f\x98\x80\r\n" : "abcdefgh\r\n";
  matches_position_at(manyLines);
}

// Include every byte offset, even inside a scalar or a malformed subpart.
// Adjacent pieces can also join into a valid sequence, so these exercise both
// the vectorised well-formed path and the replacement decoder.
void generated_texts_match_the_public_conversion() {
  constexpr std::string_view pieces[] = {"abcdefgh",
                                         "a",
                                         "\xc3\xa9",
                                         "\xe2\x82\xac",
                                         "\xf0\x9f\x98\x80",
                                         "\n",
                                         "\r\n",
                                         "\r",
                                         "\x80",
                                         "\xbf",
                                         "\xc3",
                                         "\xe2\x82",
                                         "\xf0\x9f\x98",
                                         "\xc0\x80",
                                         "\xed\xa0\x80",
                                         "\xf5",
                                         "\xff"};
  std::uint32_t state = 7;
  for (int round = 0; round < 1000; ++round) {
    std::string text;
    for (int i = 0; i < 24; ++i) {
      state = state * 1103515245U + 12345U;
      text += pieces[(state >> 16U) % std::size(pieces)];
    }
    matches_position_at(text);
  }
}

void sparse_offsets_and_independent_cursors() {
  std::string text;
  for (int i = 0; i < 10000; ++i) text += "long prefix\r\n";
  text += "\xc3\xa9\xf0\x9f\x98\x80 end\n";
  const auto document = TextDocument::create("file:///sparse", "test", 1, text);
  const auto size = static_cast<TextOffset>(text.size());
  Cursor full(document, 0, cursiv::kNoCancel);
  Cursor range(document, size - 10, cursiv::kNoCancel);
  CHECK(full.positionAt(1) == document.positionAt(1, cursiv::kNoCancel));
  CHECK(range.positionAt(size - 10) ==
        document.positionAt(size - 10, cursiv::kNoCancel));
  CHECK(full.positionAt(size - 7) ==
        document.positionAt(size - 7, cursiv::kNoCancel));
  CHECK(range.positionAt(size - 7) ==
        document.positionAt(size - 7, cursiv::kNoCancel));
  CHECK(full.positionAt(size) == document.positionAt(size, cursiv::kNoCancel));
  CHECK(range.positionAt(size) == document.positionAt(size, cursiv::kNoCancel));
}

void line_ends_and_transitions_match_the_public_conversion() {
  const std::string text = "é😀\r\n\r\nx\r最後";
  const auto document = TextDocument::create("file:///lines", "test", 1, text);
  constexpr auto pastEnd = std::numeric_limits<TextOffset>::max();
  for (const TextOffset first : {0U, 1U, 3U, 7U, 8U, 99U}) {
    Cursor cursor(document, first, cursiv::kNoCancel);
    auto position = cursor.positionAt(first);
    for (;;) {
      const auto end =
          document.offsetAt({position.line, pastEnd}, cursiv::kNoCancel);
      CHECK(cursor.lineEnd() == document.positionAt(end, cursiv::kNoCancel));
      CHECK(cursor.lineEnd() == document.positionAt(end, cursiv::kNoCancel));
      if (position.line + 1 == document.lineCount(cursiv::kNoCancel)) {
        CHECK(!cursor.crossesLine(pastEnd));
        break;
      }
      const auto next =
          document.offsetAt({position.line + 1, 0}, cursiv::kNoCancel);
      CHECK(!cursor.crossesLine(next - 1));
      CHECK(cursor.crossesLine(next));
      position = cursor.nextLine();
      CHECK(position == document.positionAt(next, cursiv::kNoCancel));
    }
  }
}

}  // namespace

int main() {
  identity_is_readonly();
  a_cancelled_line_index_can_be_retried();
  lines_and_columns();
  a_lone_cr_ends_a_line();
  a_moved_from_document_forgets_its_lines();
  columns_count_utf16_units();
  an_ascii_line_answers_in_bytes();
  mixed_line_breaks_at_every_alignment();
  the_flag_holds_past_sixty_four_lines();
  a_far_column_costs_a_block_of_its_line();
  a_line_end_costs_no_count_of_its_line();
  an_ill_formed_subpart_is_one_replacement();
  ill_formed_text_answers_what_a_replacing_decoder_answers();
  a_long_line_answers_what_a_replacing_decoder_answers();
  a_range_is_a_pair();
  changes_apply_in_order();
  ranged_changes_keep_the_lines_right();
  a_moved_document_keeps_its_lines();
  edits_leave_the_document_alone();
  equal_starts_keep_the_array_order();
  an_inverted_range_is_straightened();
  edits_are_sorted_after_normalizing_their_ranges();
  overlapping_edits_are_refused();
  unicode_and_line_boundaries();
  generated_texts_match_the_public_conversion();
  sparse_offsets_and_independent_cursors();
  line_ends_and_transitions_match_the_public_conversion();
  return cursiv::test::report("TextDocument_test");
}
