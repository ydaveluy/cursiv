#include <algorithm>
#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Match.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Repairer.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/engine/recovery/Unclosed.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;

std::uint64_t scanned = 0;

const char* scan(const std::uint8_t* in, const char* p, const char* end) {
  CHECK(p <= end);
  while (p < end) {
    ++scanned;
    if (in[byte_at(p)] == 0) break;
    ++p;
  }
  return p;
}

// Mode 0 reads ID=[a]+ or LONG=a[a ]*!; mode 1 only ID, mode 2 only LONG.
struct Lexer {
  std::array<std::uint8_t, 256> classes{};
  // Eighteen classes per row, with shared full blocks and two-entry tails.
  std::array<std::uint16_t, 52> next{};
  std::array<std::uint32_t, 8> rows{0, 16, 18, 16, 18, 34, 36, 34};
  std::array<LexState, 5> states{
      {{0, 0, 0}, {2, 0, 0}, {4, 1, 0}, {6, 0, 0}, {0, 2, 0}}};
  std::array<std::uint16_t, 9> win{kWinNone, 1,        2,        kWinNone, 1,
                                   kWinNone, kWinNone, kWinNone, 2};
  std::array<std::uint8_t, 3> onward{14, 6, 14};
  std::array<std::uint8_t, 5> runs{0, 0, 0, 1, 0};
  std::array<std::uint8_t, 4 * 256> sets{};
  std::array<RunScanner, 4> scanners{scan, scan, scan, scan};
  std::array<Trivia, 3> trivia{};
  std::array<std::uint8_t, 3> ranks{};
  std::array<LexMode, 3> modes{};
  Tables tables;

  Lexer() {
    classes.fill(3);
    classes['a'] = 0;
    classes[' '] = 16;
    classes['!'] = 17;
    next[18] = 2;
    next[34] = next[36] = 3;
    next[35] = 4;
    for (unsigned b = 0; b < 256; ++b) {
      sets[b] = b == 'a' || b == ' ';
      sets[256 + b] = b >= '0' && b <= '9';
      sets[512 + b] = b != '$' && b != '\\' && b != '`';
      sets[768 + b] = b % 3 != 0;
    }
    tables.byteClass = classes.data();
    tables.lexNext = {next.data(), rows.data()};
    tables.lexStates = states;
    tables.lexRun = runs.data();
    tables.runSets = sets.data();
    tables.runScanners = scanners.data();
    for (std::size_t i = 0; i < modes.size(); ++i)
      modes[i] = {
          nullptr, {win.data() + 3 * i, rows.data()}, onward.data() + i};
    tables.modes = modes;
    tables.terminalTrivia = trivia.data();
    tables.terminalRank = ranks.data();
    tables.terminalCount = 3;
    tables.lexClassCount = 18;
  }
};

// A matcher over the classes other, `a` and `!`: per state where each of the
// two leads, and its ends. State 1 is the start of entry 0.
struct Matcher {
  struct State {
    std::uint16_t onA = 0, onBang = 0;
    std::vector<MatchEnd> ends{};
  };
  std::array<std::uint8_t, 256> classes{};
  std::vector<std::uint16_t> next;
  std::vector<std::uint32_t> rows;
  std::vector<MatchState> states{{kNoRow, 0, 0, 0}};
  std::vector<MatchEnd> ends;
  std::vector<MatchExit> exits;
  std::uint16_t entry = 1;
  MatchScan scan;
  MatchTables tables;

  Matcher(const std::vector<State>& of, std::vector<MatchExit> taken,
          MatchScan scanner = nullptr)
      : exits(std::move(taken)), scan(scanner) {
    classes['a'] = 1;
    classes['!'] = 2;
    for (const State& state : of) {
      const bool leaves = state.onA != 0 || state.onBang != 0;
      const auto first = static_cast<std::uint32_t>(ends.size());
      ends.insert(ends.end(), state.ends.begin(), state.ends.end());
      states.push_back(
          {leaves ? static_cast<std::uint32_t>(rows.size()) : kNoRow, 0, first,
           static_cast<std::uint32_t>(ends.size())});
      if (leaves) {
        rows.push_back(static_cast<std::uint32_t>(next.size()));
        next.insert(next.end(), {0, state.onA, state.onBang});
      }
    }
    tables = {classes.data(), {next.data(), rows.data()},
              states.data(),  ends.data(),
              exits.data(),   &entry,
              nullptr,        &scan};
  }
};

struct Reading {
  Cst tree;
  CstBuilder builder;
  CancellationToken stop;
  Machine machine;

  Reading(const Tables& tables, std::string_view text, CancellationToken token)
      : tree(text),
        builder(tree),
        stop(token),
        machine(tables, tree.text(), builder.stream(), stop) {}
};

void a_resumed_token_keeps_its_longest_ending() {
  Lexer lexer;
  std::array<std::uint8_t, 256> openers{};
  openers['a'] = 1;
  const std::uint8_t bodies[] = {0, 0, 1, 0, 0};
  const std::uint16_t initial = 0;
  const LexResolution shorter{.token = 2, .back = 2};
  lexer.states[2].accept = 0;
  lexer.states[3].accept = 1;
  lexer.win[2] = kWinResolved;
  lexer.tables.lexOpeners = openers.data();
  lexer.tables.lexBodies = bodies;
  lexer.tables.followOf = lexer.tables.stateMode = &initial;
  lexer.tables.resolutions = &shorter;
  Reading input(lexer.tables, "a? !", cursiv::kNoCancel);
  LexWork work{100};
  LexVisits visits;
  const auto token = unclosed(ModeLexer(input.machine, 0, {}), 0, work, visits);
  CHECK(token.closed && token.terminal == 1 && token.open == 1 &&
        token.end == 3);
}

void guards_report_when_the_window_cuts_their_input() {
  Lexer lexer;
  const LexResolution eof{
      .token = 2, .otherwise = 1, .back = 1, .test = LexTest::eof};
  const LexResolution word{.token = 2, .otherwise = 1, .test = LexTest::word};
  const LexResolution resolutions[] = {eof, word};
  std::array<std::uint8_t, 256> wordBytes{};
  wordBytes[0xc3] = 2;
  const unicode::Range accent{U'é', U'é'};
  lexer.tables.resolutions = resolutions;
  lexer.tables.wordBytes = wordBytes.data();
  lexer.tables.wordRanges = &accent;
  lexer.tables.wordRangeCount = 1;
  Reading input(lexer.tables, "xé!", cursiv::kNoCancel);
  Machine& m = input.machine;
  const auto test = [&](unsigned window, unsigned guard, unsigned at,
                        bool holds, bool cut) {
    m.read_to(m.src + window, lexer.tables.terminalCount);
    const auto result = m.on_text(
        [&] { return m.reading(kWinResolved | guard, m.src + at).token == 2; });
    CHECK(result.value == holds && result.atCut == cut);
  };
  test(2, 0, 2, true, true);
  test(3, 0, 2, false, false);
  test(1, 1, 1, true, true);
  test(2, 1, 1, true, true);
  test(3, 1, 1, false, false);

  std::array<std::uint8_t, 256> classes{};
  classes['!'] = 1;
  const std::uint16_t next[] = {0, 0, 1, 2, 0, 0};
  const std::uint8_t ends[] = {0, 0, 1};
  const TextMonitor untilBang{classes.data(), next, ends, 2};
  const std::uint32_t waitAt[] = {0, 3}, waitWord[] = {0, 0, 1};
  lexer.tables.monitors = &untilBang;
  lexer.tables.waitAt = waitAt;
  lexer.tables.waitWord = waitWord;
  for (const unsigned width : {3u, 4u}) {
    m.read_to(m.src + width, lexer.tables.terminalCount);
    for (unsigned read = 0; read < 2; ++read) {
      const auto result = m.on_text([&] { return m.settles(0, m.src); });
      CHECK(result.value == (width == 4) && result.atCut == (width == 3));
    }
  }
}

void repeated_lexical_leads_match_a_token_once() {
  Lexer lexer;
  const Matcher matcher({{.ends = {{0, 0, 0, LexTest::none}}}},
                        {{.action = MatchAction::scan, .ends = true}},
                        [](std::string_view text) {
                          ++scanned;
                          return text.size();
                        });
  lexer.tables.match = &matcher.tables;
  std::array<std::uint8_t, 256> openers{};
  openers['a'] = 1;
  const std::uint8_t bodies[5]{};
  const std::uint16_t initial = 0;
  const LexResolution resolution{
      .token = 1, .otherwise = kWinNone, .test = LexTest::match};
  lexer.tables.lexOpeners = openers.data();
  lexer.tables.lexBodies = bodies;
  lexer.tables.followOf = lexer.tables.stateMode = &initial;
  lexer.tables.resolutions = &resolution;
  lexer.states[3].accept = lexer.states[2].accept;
  lexer.win[1] = kWinResolved;
  const std::string source(32, 'a');
  Reading input(lexer.tables, source, cursiv::kNoCancel);
  LexWork work{3 * source.size()};
  LexVisits visits;
  scanned = 0;
  const auto token = unclosed(ModeLexer(input.machine, 0, {}), 0, work, visits);
  CHECK(token.terminal == kNoToken && !work.cut);
  CHECK(scanned == 1);

  // With only the first lead, the scanner still decides the entire span.
  const std::uint64_t reachable = 1u << 1;
  lexer.tables.terminalSets = &reachable;
  lexer.onward[0] = 1u << 1;
  Machine& m = input.machine;
  CHECK(m.reads_as({m.end, 2}, 0, 1, 0));
  CHECK(!m.reads_as({m.end - 1, 2}, 0, 1, 0));
  lexer.ranks[2] = 1;
  CHECK(!m.reads_as({m.end, 2}, 0, 1, 0));
}

void line_reads_report_when_the_window_ends_in_blanks() {
  Lexer lexer;
  lexer.tables.indentTerminal = 1;
  Reading input(lexer.tables, "  \n", cursiv::kNoCancel);
  Machine& m = input.machine;
  for (const auto end : {lexer.tables.terminalCount, kEndOfInput}) {
    m.read_to(m.src + 2, end);
    for (unsigned read = 0; read < 2; ++read) {
      const auto indent = m.on_text(
          [&] { return m.indentation(m.src, m.indented).end != nullptr; });
      CHECK(indent.atCut && indent.value == (end != kEndOfInput));
      const auto line = m.on_text([&] { return m.walks_to_line(m.end, 0); });
      CHECK(line.atCut && line.value == (end == kEndOfInput));
    }
  }
  m.read_to(m.src + 3, kEndOfInput);
  const auto indent = m.on_text(
      [&] { return m.indentation(m.src, m.indented).end != nullptr; });
  CHECK(!indent.atCut && !indent.value);
}

void section_reads_report_the_caret_even_on_a_cached_suffix() {
  Lexer lexer;
  const LexSection sections[] = {{2, 2}, {}, {}};
  const std::uint64_t reach = 0;
  lexer.tables.sections = sections;
  lexer.tables.terminalSets = &reach;
  lexer.classes['\n'] = lexer.classes['a'];
  const std::string blanks(kQuietSpan, ' ');
  Reading body(lexer.tables, blanks, cursiv::kNoCancel);
  auto& reader = body.machine;
  CHECK(reader.run_on(0, reader.src, sections[0]) == reader.end);
  CHECK(!reader.noted());
  const Token line = reader.line_at(reader.src + 1, 0, Token::kLF);
  CHECK(line.terminal() == 1 && line.end == reader.src + 1);

  const std::string text = "a" + blanks;
  Reading input(lexer.tables, text, cursiv::kNoCancel);
  auto& m = input.machine;
  for (const auto end : {kEndOfInput, lexer.tables.terminalCount}) {
    m.read_to(m.end, end);
    const auto id =
        m.on_text([&] { return m.walk(m.src, 0, 1, m.src).terminal() == 1; });
    CHECK(id.value && id.atCut);
  }
}

void cached_suffixes_agree_with_complete_walks() {
  Lexer lexer;
  std::mt19937 random(20261118);
  for (unsigned run = 0; run < lexer.scanners.size(); ++run) {
    const auto* in = lexer.sets.data() + 256 * run;
    std::vector<unsigned char> allowed;
    for (unsigned b = 0; b < 256; ++b)
      if (in[b]) allowed.push_back(static_cast<unsigned char>(b));
    std::string text(4096, '\0');
    for (char& byte : text) byte = static_cast<char>(random() % 256);
    for (unsigned i = 100; i < 2000; ++i)
      text[i] = static_cast<char>(allowed[random() % allowed.size()]);
    Reading reading(lexer.tables, text, cursiv::kNoCancel);
    Machine& m = reading.machine;
    for (unsigned i = 0; i < 5000; ++i) {
      const unsigned length = 100 + random() % (text.size() - 100);
      const unsigned begin = random() % length;
      m.end = m.mark = m.src + length;
      const char* want = m.src + begin;
      while (want != m.end && in[byte_at(want)] != 0) ++want;
      CHECK(m.run_on(run, m.src + begin) == want);
    }
  }
}

void many_reads_share_a_long_successful_or_failed_suffix() {
  Lexer lexer;
  for (bool successful : {false, true}) {
    std::string text;
    for (unsigned i = 0; i < 2048; ++i) text += "a ";
    if (successful) text += '!';
    Reading reading(lexer.tables, text, cursiv::kNoCancel);
    Machine& m = reading.machine;
    scanned = 0;
    for (std::size_t at = 0; at < 2048; at += 2) {
      const Token token = m.walk(m.src + at, 0, 1, m.src + at);
      CHECK(token.begin(m) == at);
      CHECK(token.terminal() == (successful ? 2 : 1));
      CHECK(token.end == (successful ? m.end : m.src + at + 1));
    }
    CHECK(scanned < 2 * text.size());
  }
}

void matcher_suffixes_share_the_furthest_end_until_the_cut_changes() {
  Lexer lexer;
  const Matcher matcher({{.onA = 1, .ends = {{0, 0, 0, LexTest::none}}}}, {{}});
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
  const MatchEnd call{0, 0, 0, LexTest::none}, end{1, 0, 0, LexTest::none};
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

void a_short_read_keeps_no_point() {
  Lexer lexer;
  const std::string text = "aaa!";
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  Machine& m = reading.machine;
  scanned = 0;
  CHECK(m.run_on(0, m.src) == m.src + 3);
  const auto once = scanned;
  CHECK(m.run_on(0, m.src) == m.src + 3);
  CHECK(once != 0 && scanned == 2 * once);
}

void a_match_can_end_before_its_last_checkpoint() {
  Lexer lexer;
  const Matcher matcher(
      {{.onA = 1, .onBang = 2}, {.ends = {{0, 0, 4, LexTest::none}}}}, {{}});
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
  Matcher matcher({{.ends = {{0, 0, 0, LexTest::none}}},
                   {.onA = 2, .ends = {{1, 0, 0, LexTest::none}}}},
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
      {{.onA = 2, .ends = {{0, 0, 0, LexTest::none}}}, {.onA = 2}},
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

void a_satisfied_condition_leaves_its_unfinished_calls_undecided() {
  Lexer lexer;
  const std::uint16_t entries[]{1, 2, 3, 4, 5};
  const auto exit = [](std::uint16_t id) {
    return MatchEnd{id, 0, 0, LexTest::none};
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
  Matcher matcher({{.ends = {{0, 0, 0, LexTest::none}}},
                   {.onA = 2, .onBang = 3},
                   {.ends = {{1, 0, 0, LexTest::none}}}},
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

void context_dependent_tokens_keep_the_normal_matcher() {
  Lexer lexer;
  const std::string text = std::string(4096, 'a') + " aa!";
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  Machine& m = reading.machine;
  for (const unsigned mode : {0u, 1u, 2u, 1u, 0u}) {
    const Token token = m.walk(m.src, mode, 1, m.src);
    CHECK(token.begin(m) == 0);
    CHECK(token.terminal() == (mode == 1 ? 1 : 2));
    CHECK(token.end == (mode == 1 ? m.src + 4096 : m.end));
  }
}

void sessions_never_reuse_another_parse() {
  Lexer lexer;
  std::string text(4096, 'a');
  text += " !";
  {
    Reading parent(lexer.tables, text, cursiv::kNoCancel);
    CHECK(parent.machine.run_on(0, parent.machine.src) ==
          parent.machine.end - 1);
    const std::string other(4096, 'b');
    Reading child(lexer.tables, other, cursiv::kNoCancel);
    CHECK(child.machine.run_on(0, child.machine.src) == child.machine.src);
    CHECK(parent.machine.run_on(0, parent.machine.src) ==
          parent.machine.end - 1);
  }
  text[200] = '!';
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  CHECK(reading.machine.run_on(0, reading.machine.src) ==
        reading.machine.src + 200);
}

void cached_runs_follow_shorter_and_longer_input_limits() {
  Lexer lexer;
  const std::string text =
      std::string(1024, 'a') + '!' + std::string(1024, 'a');
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  Machine& m = reading.machine;
  for (const unsigned length : {128u, 512u, 1024u, 64u, 2049u, 100u, 2049u}) {
    m.end = m.mark = m.src + length;
    for (const unsigned at : {0u, 10u, 40u})
      CHECK(m.run_on(0, m.src + at) == m.src + std::min(length, 1024u));
  }
  CHECK(m.run_on(1, m.src) == m.src);
  scanned = 0;
  Reading growing(lexer.tables, text, cursiv::kNoCancel);
  for (unsigned length = 64; length <= 1024; length += 64) {
    growing.machine.end = growing.machine.mark = growing.machine.src + length;
    CHECK(growing.machine.run_on(0, growing.machine.src) ==
          growing.machine.end);
  }
  CHECK(scanned == 1024);
}

void cached_and_uncached_runs_read_the_stop() {
  Lexer lexer;
  const std::string text(2 * kWatchedBytes, 'a');
  for (bool cached : {false, true}) {
    CancellationTokenSource source;
    Reading reading(lexer.tables, text, source.get_token());
    Machine& m = reading.machine;
    if (cached) CHECK(m.run_on(0, m.src) == m.end);
    source.request_stop();
    m.mark = m.src;
    scanned = 0;
    bool cancelled = false;
    try {
      (void)m.run_on(0, m.src);
    } catch (const OperationCancelled&) {
      cancelled = true;
    }
    CHECK(cancelled && scanned == 0);
  }
}

void a_forced_reread_stops_at_the_next_grammar_choice() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    return x.resume == 3 ? split_on(x, x.tok, 4, 2) : refused(x, x.tok);
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), 2, 2, 1);
  CHECK(arm(m) == 3 && m.plan.size() == 1);
}

void lookahead_tokens_follow_the_input_window() {
  Lexer lexer;
  const std::uint64_t reachable = 1u << 1;
  lexer.tables.terminalSets = &reachable;
  static unsigned calls;
  calls = 0;
  lexer.modes[0].read = [](Machine& m, const char* p, std::uint32_t) {
    ++calls;
    m.observe_end(true);
    m.scanReach = static_cast<TextOffset>(m.end - m.src);
    return token(static_cast<TextOffset>(p - m.src), m.end, m.ended);
  };
  lexer.tables.explore = [](Explorer& x) {
    return refused(x, x.text.lookahead_token(x.at, 0));
  };
  Reading input(lexer.tables, "aa", cursiv::kNoCancel);
  Machine& m = input.machine;
  split_on(m, token(0, m.end, 1), 2, 2);
  (void)arm(m);
  CHECK(calls == 1);
  const auto cached =
      m.on_text([&] { return m.lookahead_token(m.src, 0).end == m.end; });
  CHECK(cached.value && cached.atCut && calls == 1);
  m.read_to(m.src + 1, 1);
  CHECK(m.lookahead_token(m.src, 0).end == m.src + 1 && calls == 2);
  m.scanReach = 0;
  const auto same = m.on_text([&] { return m.reads_as({m.end, 2}, 0, 1, 0); });
  CHECK(same.value && same.atCut && m.scanReach == 1 && calls == 2);
  m.read_to(m.end, 2);
  CHECK(m.lookahead_token(m.src, 0).terminal() == 2 && calls == 3);
  Machine empty(lexer.tables, {}, input.builder.stream(), input.stop);
  split_on(empty, token(0, empty.end, 1), 2, 2);
  (void)arm(empty);
  CHECK(calls == 4);
}

void joined_readings_retain_only_a_previous_survivor() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    if (x.at == x.text.end) return Exit::joined;
    // The longer reading waits for the shorter one to catch up.
    const auto* end = x.resume == 3 ? x.at + 1 : x.text.end;
    x.shift(x.resume, 0, token(x.read(), end, 1));
    return x.shifted();
  };
  for (const std::string_view text : {"", "a", "ab"}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    auto& m = input.machine;
    split_on(m, token(0, m.end, 1), 2, 2);
    CHECK(arm(m) == (text.empty() ? kNoStack : 2u));
  }
}

void a_lexical_fallback_cannot_elect_its_own_cycle() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    return x.resume == 2 ? refused(x, x.tok) : split_on(x, x.tok, 2, 2, 1);
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), 2, 2, 1);
  CHECK(arm(m) == kNoStack);
}

void a_split_keeps_the_bytes_consumed_by_a_repair() {
  Lexer lexer;
  Reading reading(lexer.tables, "abc", cursiv::kNoCancel);
  auto& m = reading.machine;
  m.at = m.src + 2;
  m.hide(0, m.at, kSkippedElement);
  CHECK(split_on(m, token(2, m.end, 1), 4, 2) == Exit::split);
  CHECK(m.at == m.src + 2);
}

void refused_readings_keep_the_preferred_derivation() {
  Lexer lexer;
  constexpr std::uint32_t empty[]{0, 0}, order[]{0, 8};
  lexer.tables.productionSize = empty;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    x.push(1, x.resume - 2, x.tok);
    return refused(x, x.tok);
  };
  Reading reading(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = reading.machine;
  split_on(m, token(0, m.end, 1), 2, 2);
  CHECK(arm(m) == 2);
}

// A refused reading keeps the split it took after its last node, read from
// its path, or from the forest once the other arm makes that node too.
void a_refused_reading_keeps_the_split_past_its_last_node() {
  static bool forest;
  Lexer lexer;
  constexpr std::uint32_t empty[]{0, 0}, order[]{0, 8};
  lexer.tables.productionSize = empty;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) {
      x.push(1, 0, x.tok);
      return split_on(x, x.tok, 4, 2);
    }
    if (x.resume == 3 && forest) x.push(1, 1, x.tok);
    return x.resume == 4 ? refused(x, x.tok) : Exit::joined;
  };
  for (const bool made : {false, true}) {
    forest = made;
    Reading reading(lexer.tables, "a", cursiv::kNoCancel);
    auto& m = reading.machine;
    split_on(m, token(0, m.end, 1), 2, 2);
    CHECK(arm(m) == 2);
    CHECK((m.plan == std::vector<std::uint32_t>{2, 4}));
  }
}

void a_fully_refused_split_keeps_its_furthest_plan_without_replaying() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    const auto i = static_cast<TextOffset>(x.at - x.text.src);
    if (x.at == x.text.end) return refused(x, token(i, x.at, kEndOfInput));
    x.shift(x.resume == 2 || x.resume == 8 ? 4 : 5, 0, token(i, x.at + 1, 1));
    return x.shifted();
  };
  for (const std::string_view text : {"aa", "aaa"}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    auto& m = input.machine;
    split_on(m, token(0, m.src + 1, 1), 2, 2);
    resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms,
            m.armCount, m.rereads, m.plan, {.limit = 1});
    CHECK(m.explored == 4 && m.plan.empty() && !follow_furthest(m));
    Owed owed{};
    CHECK(arm(m, nullptr, &owed) == kNoStack);
    const auto explored = m.explored;
    CHECK(follow_furthest(m) == (text.size() >= kValidateShifts));
    CHECK(m.explored == explored && m.split_steps() == explored);
    if (text.size() >= kValidateShifts)
      CHECK(m.plan.size() == 1 && m.plan.front() == 2);
  }
}

void consecutive_splits_survive_a_forest_election() {
  Lexer lexer;
  constexpr std::uint32_t empty[]{0, 0, 0}, order[]{0, 8, 16};
  lexer.tables.productionSize = empty;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) return split_on(x, x.tok, 4, 3);
    if (x.resume == 5) return split_on(x, x.tok, 7, 3);
    if (x.resume == 4 || x.resume == 7 || x.resume == 8)
      return refused(x, x.tok);
    x.push(1, x.resume == 9 ? 0 : x.resume == 6 ? 1 : 2, x.tok);
    return Exit::accepted;
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), 2, 2);
  CHECK(arm(m) == 2);
  CHECK((m.plan == std::vector<std::uint32_t>{2, 5, 9}));
}

void an_election_compares_each_ambiguous_child_before_the_last_decides() {
  Lexer lexer;
  constexpr unsigned width = 256;
  constexpr std::uint32_t sizes[]{width, 0, 0, 0}, order[]{0, 8, 16, 24};
  lexer.tables.productionSize = sizes;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    for (unsigned i = 0; i < width; ++i) {
      const auto parent = x.node;
      const auto preferred = i + 1 == width && x.resume == 3 ? 2u : 1u;
      x.stacks.push(x.resume, parent, {i}, 0, 0, {.production = preferred}, 0);
      x.node =
          x.stacks.push(x.resume, parent, {i}, 0, 0, {.production = 3}, 0).node;
    }
    x.push(1, x.pop(width, 0), x.tok);
    return Exit::accepted;
  };
  Reading reading(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = reading.machine;
  split_on(m, token(0, m.end, 1), 2, 2);
  CHECK(arm(m) == 2);
}

void lexical_probes_charge_their_actions_and_keep_all_fallbacks() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) return split_on(x, x.tok, 10, 2);
    if (x.resume == 10) return refused(x, x.tok);
    CHECK(x.resume == 11);
    x.shift(1, 0, x.tok);
    return x.shifted();
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  Repairer writer(m, true);
  split_on(writer, token(0, m.end, 1), 2, 4, 3);
  CHECK(m.rereads == 3);
  resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms, m.armCount,
          m.rereads, m.plan);
  CHECK(m.explored == 4 && m.plan.size() == 1 && m.plan.front() == 2);
}

void prefix_predictions_require_a_unique_shift() {
  Lexer lexer;
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), 2, 2);
  static unsigned reads;
  const Reader read = [](Machine& m, const char*, std::uint32_t) {
    ++reads;
    return m.tok;
  };
  const Reader grouped = [](Machine& m, const char*, std::uint32_t) {
    return m.grouped(m.tok, {1, 2});
  };
  lexer.modes[1].read = read;
  lexer.modes[2].read = grouped;
  static constexpr std::uint8_t rows[]{0, 0, 0, 1, 0, 2};
  constexpr unsigned absent = 0, unknown = 2, shifts = 4;
  PrefixArm arms[]{{1, unknown, 0}, {kNoPlan, absent, 1}};
  const auto predict = [&] {
    return predict_prefix(m, arms, rows, m.tok.end, true);
  };
  CHECK(predict().arm == kNoStack);
  arms[0].shifts = absent;
  CHECK(predict().arm == kNoStack);
  arms[1].shifts = shifts;
  reads = 0;
  CHECK(predict().arm == 3 && reads == 1);
  arms[0].mode = 2;
  CHECK(predict().arm == kNoStack);
  lexer.modes[0].read = grouped;
  static constexpr std::array<std::uint16_t, 2> through[]{{0, 1}};
  static constexpr PrefixRoute route{{kPlanReplay, 2}, {}, through};
  static constexpr std::uint16_t wayOf[]{1};
  static constexpr PrefixWay way{0, {kPlanRoute}, 0, 0};
  static constexpr PrefixArm routed[]{{1, absent, 0}, {kNoPlan, shifts, 1}};
  static constexpr PrefixTable table{2,       wayOf, &way,   nullptr,
                                     nullptr, rows,  routed, &route};
  CHECK(predict_cell<table>(m).arm == kNoStack);

  static constexpr PrefixWay nested{0, {kPlanReplay, 3}, 0, 0};
  static PrefixArm leaves[]{
      {1, absent, 0}, {kNoPlan, absent, 1}, {kNoPlan, shifts, 0}};
  static constexpr PrefixTable fork{2,       wayOf, &nested, nullptr,
                                    nullptr, rows,  leaves,  nullptr};
  reads = 0;
  const auto predicted = predict_cell<fork>(m);
  CHECK(predicted.arm == 2 && predicted.soleEnd == 0 && reads == 1);
  leaves[0].shifts = shifts;
  CHECK(predict_cell<fork>(m).arm == 2);
  leaves[1].shifts = shifts;
  CHECK(predict_cell<fork>(m).arm == kNoStack);

  static constexpr PrefixWay miss{0, {1, 0}, 0, 0};
  static constexpr PrefixTable fallback{2,       wayOf,   &miss,   nullptr,
                                        nullptr, nullptr, nullptr, nullptr};
  CHECK(predict_cell<fallback>(m).arm == kNoStack);
  lexer.modes[1].read = [](Machine& m, const char* p, std::uint32_t) {
    return token(p - m.src, p, m.t.terminalCount);
  };
  const auto reduced = predict_cell<fallback>(m);
  CHECK(reduced.arm == 3 && !reduced.through && !reduced.soleEnd);
  m.tok = grouped(m, m.at, 0);
  CHECK(predict_cell<fallback>(m).arm == kNoStack);

  Reading longer(lexer.tables, "abc", cursiv::kNoCancel);
  auto& many = longer.machine;
  split_on(many, token(0, many.end, 1), 7, 3);
  lexer.modes[1].read = [](Machine& m, const char*, std::uint32_t) {
    return token(0, m.src + 1, 1);
  };
  lexer.modes[2].read = [](Machine& m, const char*, std::uint32_t) {
    return token(0, m.end, 1);
  };
  // Arms that each shift the token they read leave the text to tell, the
  // longer token as the shorter.
  PrefixArm rivals[]{{1, shifts, 0}, {kNoPlan, absent, 2}, {2, shifts, 1}};
  const auto choose = [&] {
    return predict_prefix(many, rivals, rows, many.tok.end, true);
  };
  CHECK(choose().arm == kNoStack);
  rivals[0].shifts = absent;
  CHECK(choose().arm == 8);
  rivals[0].shifts = shifts;
  rivals[2].shifts = absent;
  CHECK(choose().arm == 7);
}

void a_repeated_prefix_needs_one_surviving_arm() {
  Lexer lexer;
  std::array<LexMode, 5> modes{};
  lexer.tables.modes = modes;
  static constexpr std::uint8_t shifts[]{0, 3, 2, 0};
  modes[0].read = [](Machine& m, const char* p, std::uint32_t) {
    const auto at = static_cast<TextOffset>(p - m.src);
    return p == m.end ? token(at, p, kEndOfInput)
                      : token(at, p + 1, *p == ';' ? 1 : m.t.terminalCount);
  };
  modes[1].read =
      modes[2].read = [](Machine& m, const char* p, std::uint32_t mode) {
        const auto at = static_cast<TextOffset>(p - m.src);
        if (p == m.end) return token(at, p, kEndOfInput);
        const bool word = *p == (mode == 1 ? 'e' : 'l');
        return token(at, p + 1, *p == ';' ? 3 : word ? 2 : 1);
      };
  modes[3].read =
      modes[4].read = [](Machine& m, const char* p, std::uint32_t mode) {
        return read_prefix(m, p, mode - 2, shifts, 0);
      };
  const PrefixArm arms[]{{3, 0, 0}, {4, 0, 1}};
  const auto arm = [&](std::string_view text) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    auto& m = input.machine;
    split_on(m, token(0, m.src + 1, 1), 2, 2);
    const auto predicted = predict_prefix(m, arms, shifts, m.tok.end, false);
    CHECK(predicted.soleEnd == 0);
    return predicted.arm;
  };
  CHECK(arm("axxxe;") == 2);
  CHECK(arm("axxxl;") == 3);
  CHECK(arm("axxxel;") == 3);
  CHECK(arm("axxxle;") == 2);
  CHECK(arm("axxx;") == kNoStack);
  CHECK(arm("axxx") == kNoStack);
}

void a_typed_reread_returns_the_longest_eligible_shift() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 4) return split_on(x, x.tok, 7, 2, 1);
    if (x.resume == 7) return refused(x, x.tok);
    const auto length = x.resume % 2 + 1;
    x.shift(1, 0, token(0, x.text.src + length, 1));
    return x.shifted();
  };
  Reading input(lexer.tables, "aa", cursiv::kNoCancel);
  auto& m = input.machine;
  Cactus stacks;
  stacks.clear({m.frames, m.top});
  const cursiv::engine::Reading from{0, 0, m.src, token(0, m.src + 1, 2)};
  for (unsigned first : {2u, 3u, 4u}) {
    Token shifted{};
    CHECK(takes(m, stacks, from, first, 2, 1, &shifted));
    CHECK(shifted.terminal() == 1 && shifted.end == m.end);
  }
}

void predictions_before_one_shift_are_replayed_together() {
  Lexer lexer;
  lexer.modes[1].read = [](Machine& m, const char*, std::uint32_t) {
    return token(1, m.end, 1);
  };
  lexer.tables.drive = [](Machine& m) {
    if (m.resume == 0) return split_on(m, token(0, m.src + 1, 1), 2, 2);
    if (m.resume == 2) return split_on(m, m.tok, 4, 2);
    return *m.src == 'a' ? Exit::accepted : refused(m, m.tok);
  };
  lexer.tables.predict = [](Machine& m) {
    const PrefixArm arm{
        1, 0, static_cast<std::uint16_t>(m.arms == 4 && *m.src == 'c')};
    constexpr std::uint8_t shifts[]{0, 2};
    return predict_prefix(m, {&arm, 1}, shifts, m.tok.end, false);
  };
  lexer.tables.explore = [](Explorer& x) {
    CHECK(*x.text.src != 'a');
    if (x.resume == 2) return split_on(x, x.tok, 4, 2);
    return x.resume == 4 ? refused(x, x.tok) : Exit::joined;
  };
  for (const std::string_view text : {"aa", "ba", "ca"}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    bool retry = false;
    CHECK(run(input.machine, &retry) ==
          (text == "aa" ? Exit::accepted : Exit::refused));
    CHECK(retry == (text == "ca"));
  }
}

void predictions_restore_the_stack_across_a_reduced_prefix() {
  Lexer lexer;
  static std::vector<std::vector<std::uint32_t>> states;
  states.clear();
  lexer.tables.drive = [](Machine& m) {
    if (m.at == m.end) return refused(m, m.tok);
    const auto i = static_cast<std::uint32_t>(m.at - m.src);
    m.make_room();
    auto open = m.tape.records();
    if (i == 100) open = m.pop(80);
    m.tape.leaf(i, i + 1, 0);
    m.push(i + 1, open);
    m.make_room();
    m.push(0, m.tape.records());
    auto& expected = states.emplace_back();
    for (const Frame* f = m.frames; f != m.top; ++f)
      expected.push_back(f->state);
    ++m.at;
    return split_on(m, token(i, m.at, 1), 2, 2, 1);
  };
  lexer.tables.predict = [](Machine&) { return Prediction{2}; };
  lexer.tables.explore = [](Explorer& x) {
    const auto& expected = states.at(x.tok.begin(x.text));
    CHECK(x.stacks.base() == expected.size());
    for (std::uint32_t i = 0; i < x.stacks.base(); ++i)
      CHECK(x.stacks.state(i) == expected.at(i));
    return Exit::accepted;
  };
  const std::string text(128, 'a');
  Reading input(lexer.tables, text, cursiv::kNoCancel);
  bool retry = true;
  CHECK(run(input.machine, &retry) == Exit::refused && !retry);
}

void lexical_refusals_expire_only_after_real_shifts() {
  Lexer lexer;
  lexer.modes[1].read = [](Machine& m, const char* p, std::uint32_t) {
    return token(p - m.src, p + 1, m.t.terminalCount);
  };
  lexer.modes[2].read = [](Machine& m, const char* p, std::uint32_t) {
    return token(p - m.src, p + 1, 1);
  };
  lexer.tables.predict = [](Machine& m) {
    static constexpr std::uint8_t shifts[]{0, 2, 0, 0};
    const PrefixArm arms[]{{1, 0, 0}, {2, 0, 1}};
    return predict_prefix(m, arms, shifts, m.tok.end, true);
  };
  lexer.tables.drive = [](Machine& m) {
    if (!m.resume) return split_on(m, token(0, m.src + 1, 1), 2, 2);
    for (; m.at != m.end; ++m.at) {
      const auto i = static_cast<TextOffset>(m.at - m.src);
      if (m.src[i] == '?' && i != m.tok.begin(m))
        return split_on(m, token(i, m.src + i + 1, 1), 6, 2);
      m.tape.leaf(i, i, 0);
      if (m.src[i] == ' ')
        m.tape.hidden(i, i + 1, 0);
      else
        m.tape.leaf(i, i + 1, 0);
    }
    return refused(m, token(m.end - m.src, m.end, 0));
  };
  lexer.tables.explore = [](Explorer& x) {
    auto p = x.at;
    while (p != x.text.end && *p == ' ') ++p;
    const auto i = static_cast<TextOffset>(p - x.text.src);
    if (p == x.text.end || x.resume == 8) return refused(x, token(i, p, 0));
    if (*p == '?' && x.resume == 10)
      return split_on(x, token(i, p + 1, 1), 6, 2);
    x.shift(x.resume == 2 || x.resume == 6 ? 4 : 5, 0,
            token(i, p + 1, *p == '\t' ? 2 : 1));
    return x.shifted();
  };
  std::string chain = "ab";
  for (unsigned i = 0; i < 4096; ++i) chain += "?b";
  chain += "cd";
  // Where the language has indentation, a tab is an indent: no real token.
  const std::string indentedOne = "ab\tc";
  const std::string indentedTwo = "ab\tcd";
  const std::pair<std::string_view, std::uint16_t> sources[]{
      {"ab  c", 0},     {"ab  cd", 0},    {"ab?b  c", 0},
      {indentedOne, 2}, {indentedTwo, 2}, {chain, 0}};
  for (const auto& [source, indent] : sources) {
    lexer.tables.indentTerminal = indent;
    Reading input(lexer.tables, source, cursiv::kNoCancel);
    bool retry = false;
    CHECK(run(input.machine, &retry) == Exit::refused);
    CHECK(retry == (source.back() == 'c'));
    CHECK((input.machine.explored == 0) == !retry);
  }
}

void the_reader_checks_its_stop_only_at_a_split() {
  Lexer lexer;
  lexer.tables.drive = [](Machine& m) {
    ++m.explored;
    if (m.at == m.end) return Exit::accepted;
    if (*m.at == '?') return refused(m, m.tok);
    return split_on(m, token(0, m.end, 1), 2, 2);
  };
  for (auto [text, expected] : {std::pair{"", Exit::accepted},
                                {"?", Exit::refused},
                                {"a", Exit::split}}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    unsigned stops = 0;
    bool retry = true;
    CHECK(run(input.machine, &retry, [&] {
            ++stops;
            return true;
          }) == expected);
    CHECK(input.machine.explored == 1);
    CHECK(stops == (expected == Exit::split));
    CHECK(!retry);
  }
}

void only_divergent_predictions_restart_before_repair() {
  Lexer lexer;
  lexer.modes[1].read = [](Machine& m, const char*, std::uint32_t) {
    return m.tok;
  };
  static std::array<unsigned, 3> predictions;
  lexer.tables.drive = [](Machine& m) {
    const auto first = (m.resume & ~1u) + 2;
    if (first > 6) return refused(m, m.tok);
    const auto at = (first - 2) / 2;
    m.make_room();
    m.tape.leaf(at, at + 1, 0);
    m.at = m.src + at + 1;
    return split_on(m, token(at, m.at, 1), first, 2, 1);
  };
  lexer.tables.explore = [](Explorer& x) { return refused(x, x.tok); };
  lexer.tables.predict = [](Machine& m) {
    ++predictions[(m.arms - 2) / 2];
    if (m.arms == 4) {
      constexpr std::uint8_t unknown[]{0, 1};
      const PrefixArm arm{1, 0, 0};
      return predict_prefix(m, {&arm, 1}, unknown, m.tok.end, true);
    }
    const bool diverges = m.arms == 2 ? *m.src == 'b' : *m.src == 'c';
    return Prediction{m.arms + !diverges};
  };
  for (const std::string_view text : {"aaa", "bbb", "ccc"}) {
    Reading full(lexer.tables, text, cursiv::kNoCancel),
        predicted(lexer.tables, text, cursiv::kNoCancel);
    CHECK(run(full.machine) == Exit::refused);
    predictions = {};
    bool retry = false;
    CHECK(run(predicted.machine, &retry) == Exit::refused);
    CHECK((predictions == std::array{1u, 1u, 1u}));
    CHECK(retry == (text != "aaa"));
  }
}

void a_predicate_can_read_the_whole_suffix() {
  Lexer lexer;
  const std::uint16_t mode[]{kNoToken};
  lexer.tables.stateMode = mode;
  lexer.tables.explore = [](Explorer& x) {
    if (x.at == x.text.end) return Exit::accepted;
    x.taken = token(static_cast<TextOffset>(x.at - x.text.src), x.at + 1, 1);
    ++x.at;
    return Exit::shifted;
  };
  const std::string text(1'050'000, 'a');
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  auto& m = reading.machine;
  CHECK(m.reads(0, m.src, token(0, m.src + 1, 1), {}));
}

void nested_predicates_settle_each_request_before_retrying_the_step() {
  Lexer lexer;
  const std::uint16_t modes[]{kNoToken, kNoToken};
  lexer.tables.stateMode = modes;
  lexer.tables.explore = [](Explorer& x) {
    if (x.under() == 1) return Exit::accepted;
    if (x.text.observe_end(x.at == x.text.end))
      return x.text.ended == kEndOfInput ? Exit::accepted : Exit::refused;
    const char* next = x.at + 1;
    const Token look = token(static_cast<TextOffset>(next - x.text.src),
                             next == x.text.end ? next : next + 1,
                             next == x.text.end ? x.text.ended : 1);
    const bool rest = x.text.reads(0, next, look, {});
    const bool sibling = x.text.reads(1, x.at, x.tok, {});
    return rest && sibling ? Exit::accepted : Exit::refused;
  };
  const std::string text(4096, 'a');
  Reading input(lexer.tables, text, cursiv::kNoCancel);
  auto& m = input.machine;
  const Token first = token(0, m.src + 1, 1);
  for (const bool whole : {false, true}) {
    m.read_to(m.src + (whole ? text.size() : text.size() / 2),
              whole ? kEndOfInput : lexer.tables.terminalCount);
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
      const auto explored = m.explored;
      const auto result =
          m.on_text([&] { return m.reads(0, m.src, first, {}); });
      CHECK(result.value == whole && result.atCut);
      CHECK(m.split_steps() == 0);
      if (attempt != 0) CHECK(m.explored == explored);
    }
  }
}

void a_predicate_leaves_a_cyclic_reread_and_tries_its_sibling() {
  Lexer lexer;
  const std::uint16_t mode[]{kNoToken};
  lexer.tables.stateMode = mode;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) return Exit::refused;
    if (x.resume == 3) return Exit::accepted;
    x.arms = 2;
    x.armCount = 3;
    x.rereads = 2;
    return Exit::split;
  };
  Reading reading(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = reading.machine;
  CHECK(m.reads(0, m.src, token(0, m.end, 1), {}));
}

void readings_share_the_same_indentation_opening() {
  Lexer lexer;
  Reading reading(lexer.tables, "a:\n  b\n", cursiv::kNoCancel);
  auto& m = reading.machine;
  const auto indent = token(3, m.src + 5, 1);
  Indented first, again, muted;
  m.indent(first, indent);
  m.indent(again, indent);
  m.indent(muted, indent, true);
  CHECK(first == again && first != muted && m.levels.opened.size() == 2);
  Reading edited(lexer.tables, "a:\n  c\n", cursiv::kNoCancel);
  auto& trial = edited.machine;
  trial.levels.base = &m.levels;
  Indented shared;
  const auto blanks = token(3, trial.src + 5, 1);
  trial.indent(shared, blanks, true);
  CHECK(shared == muted && trial.levels.opened.empty());
  trial.indent(shared, blanks);
  CHECK(trial.levels.opened.size() == 1 && m.levels.opened.size() == 2);
  trial.dedent(shared);
  CHECK(shared == muted);
  trial.levels.close(shared.level, 77);
  CHECK(trial.levels.closes(shared.level, 77) &&
        !m.levels.closes(shared.level, 77));
}

void long_token_and_trivia_scans_read_the_stop() {
  Lexer lexer;
  const std::array<std::uint8_t, 256> classes{};
  const std::uint16_t next[] = {0, 1};
  const std::uint8_t flags[] = {0, 6};
  const TextMonitor monitor{classes.data(), next, flags, 1};
  lexer.tables.monitors = &monitor;
  std::string text(kWatchedBytes + 2, ' ');
  text.back() = '\n';
  CancellationTokenSource stop;
  Reading reading(lexer.tables, text, stop.get_token());
  auto& m = reading.machine;
  CHECK(m.line_between(m.src, m.end, m.indented) &&
        m.gap_reads(0, m.src, m.end, true));
  const std::string word(kWatchedBytes + 2, 'a');
  Reading tokenReading(lexer.tables, word, stop.get_token());
  auto& tokenMachine = tokenReading.machine;
  // An echo reads what the matcher's searches keep, made by a first search.
  const Matcher matcher({{.onA = 1}}, {{}});
  lexer.tables.match = &matcher.tables;
  CHECK(tokenMachine.match(0, tokenMachine.src) == nullptr);
  Matching matching;
  matching.start(m, {}, false);
  for (TextOffset at = 0; at < 2048; ++at) matching.go({.at = at});
  stop.request_stop();
  const auto cancelled = [&](auto scan) {
    try {
      scan();
      CHECK(false);
    } catch (const OperationCancelled&) {
    }
  };
  cancelled([&] { (void)m.line_between(m.src, m.end, m.indented); });
  cancelled([&] { (void)m.gap_reads(0, m.src, m.end, true); });
  cancelled([&] { (void)m.indentation(m.src, m.indented); });
  cancelled([&] { (void)tokenMachine.ending(token(0, tokenMachine.end, 1)); });
  const auto half = static_cast<TextOffset>(word.size() / 2);
  cancelled([&] { (void)matching.echoes(tokenMachine, {0, half}, half); });
  cancelled([&] { matching.remember(m); });
}

}  // namespace

int main() {
  a_resumed_token_keeps_its_longest_ending();
  repeated_lexical_leads_match_a_token_once();
  guards_report_when_the_window_cuts_their_input();
  line_reads_report_when_the_window_ends_in_blanks();
  section_reads_report_the_caret_even_on_a_cached_suffix();
  cached_suffixes_agree_with_complete_walks();
  many_reads_share_a_long_successful_or_failed_suffix();
  matcher_suffixes_share_the_furthest_end_until_the_cut_changes();
  accepting_runs_share_suffixes_and_keep_intermediate_ends();
  a_match_can_end_before_its_last_checkpoint();
  a_scanner_end_does_not_belong_to_a_checkpoint_it_jumped_over();
  a_matched_token_is_read_once_per_place();
  a_satisfied_condition_leaves_its_unfinished_calls_undecided();
  a_matcher_run_resumes_after_a_scanned_prefix();
  a_short_read_keeps_no_point();
  context_dependent_tokens_keep_the_normal_matcher();
  sessions_never_reuse_another_parse();
  cached_runs_follow_shorter_and_longer_input_limits();
  cached_and_uncached_runs_read_the_stop();
  a_forced_reread_stops_at_the_next_grammar_choice();
  lookahead_tokens_follow_the_input_window();
  joined_readings_retain_only_a_previous_survivor();
  a_lexical_fallback_cannot_elect_its_own_cycle();
  a_split_keeps_the_bytes_consumed_by_a_repair();
  refused_readings_keep_the_preferred_derivation();
  a_refused_reading_keeps_the_split_past_its_last_node();
  a_fully_refused_split_keeps_its_furthest_plan_without_replaying();
  consecutive_splits_survive_a_forest_election();
  an_election_compares_each_ambiguous_child_before_the_last_decides();
  lexical_probes_charge_their_actions_and_keep_all_fallbacks();
  prefix_predictions_require_a_unique_shift();
  a_repeated_prefix_needs_one_surviving_arm();
  a_typed_reread_returns_the_longest_eligible_shift();
  lexical_refusals_expire_only_after_real_shifts();
  the_reader_checks_its_stop_only_at_a_split();
  only_divergent_predictions_restart_before_repair();
  predictions_before_one_shift_are_replayed_together();
  predictions_restore_the_stack_across_a_reduced_prefix();
  a_predicate_can_read_the_whole_suffix();
  nested_predicates_settle_each_request_before_retrying_the_step();
  a_predicate_leaves_a_cyclic_reread_and_tries_its_sibling();
  readings_share_the_same_indentation_opening();
  long_token_and_trivia_scans_read_the_stop();
  return cursiv::test::report("LexSuffixSession_test");
}
