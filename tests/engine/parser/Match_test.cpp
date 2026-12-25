#include "cursiv/engine/parser/Match.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/HandTables.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;
using support::hand::Lexer;
using support::hand::Matcher;
using support::hand::Reading;
using support::hand::scanned;

void matcher_suffixes_share_the_furthest_end_until_the_cut_changes() {
  Lexer lexer;
  const Matcher matcher({{.onA = 1, .ends = {{0, 0, LexTest::none}}}}, {{}});
  lexer.tables.match = &matcher.tables;
  const std::string text = std::string(4096, 'a') + "!more";
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  Machine& m = reading.machine;
  for (const unsigned length : {4097u, 1030u, 4097u}) {
    m.read_to(m.src + length, lexer.tables.terminalCount);
    const auto matched = std::min(length, 4096u);
    for (unsigned at = 0; at < matched; at += kQuietSpan) {
      const auto result =
          m.on_text([&] { return m.match(0, m.src + at) == m.src + matched; });
      CHECK(result.value && result.atCut == (matched == length));
    }
    // A suffix known from a checkpoint is not read again.
    char& later = const_cast<char&>(m.src[200]);
    later = '!';
    CHECK(m.match(0, m.src) == m.src + matched);
    later = 'a';
  }
}

void accepting_runs_share_suffixes_and_keep_intermediate_ends() {
  Lexer lexer;
  // Entry 0 calls entry 1 (a*) before a!, so it needs the penultimate end.
  const MatchEnd call{0, 0, LexTest::none}, end{1, 0, LexTest::none};
  Matcher matcher({{.ends = {call}},
                   {.onA = 2, .ends = {end}},
                   {.onA = 4},
                   {.onBang = 5},
                   {.ends = {end}}},
                  {{.action = MatchAction::call, .to = 2, .arg = 1}, {}});
  const std::uint16_t entries[]{1, 2, 3};
  matcher.tables.entries = entries;
  matcher.states[2].run = 1;
  lexer.sets[' '] = 0;
  lexer.tables.match = &matcher.tables;
  const std::string text = std::string(64 * kQuietSpan, 'a') + '!';
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  auto& m = reading.machine;
  scanned = 0;
  for (auto p = m.src; p < m.end - 1; p += kQuietSpan)
    CHECK(m.match(1, p) == m.end - 1);
  CHECK(scanned < 3 * text.size());
  for (auto p : {m.src, m.src + kQuietSpan - 1, m.end - 1})
    CHECK(m.match(1, m.src, p) == p);
  CHECK(m.match(0, m.src) == m.end);
}

void a_run_that_ends_nothing_is_read_once_from_every_place() {
  Lexer lexer;
  Matcher matcher({{.onA = 1, .onBang = 2}, {.ends = {{0, 0, LexTest::none}}}},
                  {{}});
  matcher.states[1].run = 1;
  lexer.tables.match = &matcher.tables;
  const std::string text = std::string(64 * kQuietSpan, 'a') + '!';
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  auto& m = reading.machine;
  scanned = 0;
  for (auto p = m.src; p < m.end - 1; p += kQuietSpan / 2)
    CHECK(m.match(0, p) == m.end);
  CHECK(scanned < 3 * text.size());
}

void a_match_can_end_before_its_last_checkpoint() {
  Lexer lexer;
  const Matcher matcher(
      {{.onA = 1, .onBang = 2}, {.ends = {{0, 4, LexTest::none}}}}, {{}});
  lexer.tables.match = &matcher.tables;
  const std::string text = std::string(kQuietSpan, 'a') + '!';
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  auto& m = reading.machine;
  for (int i = 0; i < 2; ++i)
    CHECK(m.match(0, m.src) == m.src + kQuietSpan - 3);
}

// A token the matcher read at a place by its full search is not read again
// there.
void a_matched_token_is_read_once_per_place() {
  Lexer lexer;
  // Entry 0 opens a mark, which its lone read cannot take; entry 1 reads `a`s.
  Matcher matcher({{.ends = {{0, 0, LexTest::none}}},
                   {.onA = 2, .ends = {{1, 0, LexTest::none}}}},
                  {{.action = MatchAction::open, .to = 1, .arg = 0}, {}});
  const std::uint16_t entries[]{1, 2};
  matcher.tables.entries = entries;
  lexer.tables.match = &matcher.tables;
  const std::string text = std::string(64, 'a') + '!';
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  auto& m = reading.machine;
  CHECK(m.match(0, m.src) == m.src + 64);
  char& later = const_cast<char&>(m.src[10]);
  later = '!';
  CHECK(m.match(0, m.src) == m.src + 64);
  later = 'a';
  CHECK(m.match(0, m.src, m.src + 11) == m.src + 11);
  const auto* empty = m.end - 1;
  CHECK(m.match(0, empty) == empty);
  CHECK(m.match(0, empty, m.end) == nullptr);
  CHECK(m.match(0, empty) == empty);
  m.read_to(m.src + 12, lexer.tables.terminalCount);
  CHECK(m.match(0, m.src) == m.end);
  m.read_to(m.src + text.size(), kEndOfInput);
  CHECK(m.match(0, m.src) == m.src + 64);
}

void a_scanner_end_does_not_belong_to_a_checkpoint_it_jumped_over() {
  Lexer lexer;
  const Matcher matcher(
      {{.onA = 2, .ends = {{0, 0, LexTest::none}}}, {.onA = 2}},
      {{.action = MatchAction::scan, .ends = true}}, [](std::string_view in) {
        return in.size() == 2 * kQuietSpan ? in.size() : 0;
      });
  lexer.tables.match = &matcher.tables;
  const std::string text(2 * kQuietSpan, 'a');
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  auto& m = reading.machine;
  CHECK(m.match(0, m.src) == m.end);
  CHECK(m.match(0, m.src + kQuietSpan / 2) == nullptr);
}

void a_filtered_lookahead_keeps_the_shorter_match() {
  Lexer lexer;
  // Match "a" or "a" followed by a guarded "!".
  Matcher matcher(
      {{.onA = 2},
       {.ends = {{0, 0, LexTest::none}, {1, 0, LexTest::none}}},
       {.onBang = 4},
       {.ends = {{0, 0, LexTest::none}}}},
      {{}, {.action = MatchAction::ahead, .to = 1, .arg = 1, .first = 1}});
  const std::uint16_t entries[]{1, 3};
  const std::uint64_t bang[]{std::uint64_t{1} << '!', 0, 0, 0};
  matcher.tables.entries = entries;
  matcher.tables.sets = bang;
  lexer.tables.match = &matcher.tables;
  for (const std::string_view text : {"aa", "a!"}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    auto& m = input.machine;
    m.read_to(m.src + 1, lexer.tables.terminalCount);
    const auto cut = m.on_text([&] { return m.match(0, m.src) == m.end; });
    CHECK(cut.value && cut.atCut && !m.matchings);
    m.read_to(m.src + 2, kEndOfInput);
    const char* expected = text == "aa" ? m.src + 1 : m.end;
    CHECK(m.match(0, m.src) == expected);
    if (text == "aa") CHECK(!m.matchings);
    CHECK(m.match(0, m.src, expected) == expected);
  }
}

void a_satisfied_condition_leaves_its_unfinished_calls_undecided() {
  Lexer lexer;
  const std::uint16_t entries[]{1, 2, 3, 4, 5};
  const auto exit = [](std::uint16_t id) {
    return MatchEnd{id, 0, LexTest::none};
  };
  // The first condition can return immediately or call entry 2.
  // The second asks entry 2 at the same place before consuming one byte.
  for (const auto test : {MatchAction::ahead, MatchAction::unless}) {
    Matcher matcher({{.ends = {exit(0)}},
                     {.ends = {exit(1), exit(2)}},
                     {.onA = 6},
                     {.ends = {exit(3)}},
                     {.onA = 6, .onBang = 6},
                     {.ends = {exit(2)}}},
                    {{.action = MatchAction::ahead, .to = 3, .arg = 1},
                     {.action = MatchAction::call, .to = 4, .arg = 2},
                     {},
                     {.action = test, .to = 4, .arg = 2}});
    matcher.tables.entries = entries;
    lexer.tables.match = &matcher.tables;
    for (const std::string_view text : {"a", "!"})
      for (const bool exact : {false, true}) {
        Reading reading(lexer.tables, text, cursiv::kNoCancel);
        auto& m = reading.machine;
        const auto expected =
            (text == "a") == (test == MatchAction::ahead) ? m.end : nullptr;
        CHECK(m.match(0, m.src, exact ? m.end : nullptr) == expected);
      }
  }
}

void a_matcher_run_resumes_after_a_scanned_prefix() {
  Lexer lexer;
  Matcher matcher({{.ends = {{0, 0, LexTest::none}}},
                   {.onA = 2, .onBang = 3},
                   {.ends = {{1, 0, LexTest::none}}}},
                  {{.action = MatchAction::scan, .to = 1}, {}},
                  [](std::string_view text) { return text.find(' '); });
  const std::uint16_t entries[] = {1, 2};
  matcher.classes[' '] = matcher.classes['a'];
  matcher.states[2].run = 1;
  matcher.tables.entries = entries;
  lexer.tables.match = &matcher.tables;
  const std::string text = std::string(2 * kQuietSpan, 'a') + " !";
  CancellationTokenSource stop;
  Reading reading(lexer.tables, text, stop.get_token());
  auto& m = reading.machine;
  m.read_to(m.end - 1, lexer.tables.terminalCount);
  CHECK(m.match(0, m.src) == nullptr);
  m.read_to(m.src + text.size(), kEndOfInput);
  CHECK(m.match(0, m.src) == m.end);
}

void a_scanner_reads_again_where_the_text_ends_elsewhere() {
  Lexer lexer;
  Matcher matcher(
      {{.ends = {{0, 0, LexTest::none}}}, {.ends = {{1, 0, LexTest::none}}}},
      {{.action = MatchAction::scan, .to = 1}, {}},
      [](std::string_view text) { return text.size(); });
  const std::uint16_t entries[] = {1, 2};
  matcher.tables.entries = entries;
  lexer.tables.match = &matcher.tables;
  Reading reading(lexer.tables, "aaaaa", cursiv::kNoCancel);
  auto& m = reading.machine;
  for (const unsigned length : {3u, 5u, 3u}) {
    m.read_to(m.src + length, lexer.tables.terminalCount);
    CHECK(m.match(0, m.src) == m.src + length);
  }
}

}  // namespace

int main() {
  matcher_suffixes_share_the_furthest_end_until_the_cut_changes();
  accepting_runs_share_suffixes_and_keep_intermediate_ends();
  a_run_that_ends_nothing_is_read_once_from_every_place();
  a_match_can_end_before_its_last_checkpoint();
  a_matched_token_is_read_once_per_place();
  a_scanner_end_does_not_belong_to_a_checkpoint_it_jumped_over();
  a_filtered_lookahead_keeps_the_shorter_match();
  a_satisfied_condition_leaves_its_unfinished_calls_undecided();
  a_matcher_run_resumes_after_a_scanned_prefix();
  a_scanner_reads_again_where_the_text_ends_elsewhere();
  return cursiv::test::report("Match_test");
}
