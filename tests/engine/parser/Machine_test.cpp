#include "cursiv/engine/parser/Machine.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Match.hpp"
#include "cursiv/engine/parser/Split.hpp"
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

// Keywords of one to fourteen bytes, read in either case or not.
constexpr std::array<KeywordText, 7> kTexts{{{},
                                             {"x"},
                                             {"if"},
                                             {"abcdefgh"},
                                             {"interface"},
                                             {"fourteen_bytes"},
                                             {"\xc3\xa9t\xc3\xa9"}}};
constexpr std::array<KeywordText, kTexts.size()> kFolds = [] {
  std::array<KeywordText, kTexts.size()> folds{};
  for (std::size_t i = 0; i < kTexts.size(); ++i)
    std::ranges::transform(kTexts[i].bytes, folds[i].bytes.begin(), [](char c) {
      return 'a' <= c && c <= 'z' ? '\x20' : '\0';
    });
  return folds;
}();

template <const std::array<KeywordText, 7>* Folds>
struct Keywords {
  static constexpr KeywordTable kHash{
      .folds = Folds != nullptr ? Folds->data() : nullptr,
      .multiplier = 0x9E3779B97F4A7C15ull,
      .shift = 56};
  static constexpr auto kSlots = [] {
    std::array<std::uint16_t, 256> slots{};
    for (std::uint16_t i = 1; i < kTexts.size(); ++i) {
      auto& slot = slots[kHash.slot(kTexts[i].half(0), kTexts[i].half(1))];
      if (slot != 0) throw std::logic_error("two keywords in one slot");
      slot = i;
    }
    return slots;
  }();
  static constexpr KeywordTable kTable{.texts = kTexts.data(),
                                       .folds = kHash.folds,
                                       .slots = kSlots.data(),
                                       .multiplier = kHash.multiplier,
                                       .shift = kHash.shift};

  static std::uint32_t at(std::string_view word) {
    const std::string text = std::string(word) + std::string(16, 'x');
    return keyword_at<kTable>(text.data(), text.data() + word.size());
  }
};

void a_keyword_is_its_whole_word() {
  using Exact = Keywords<nullptr>;
  using Folded = Keywords<&kFolds>;
  for (std::uint32_t i = 1; i < kTexts.size(); ++i) {
    const std::string word(kTexts[i].bytes.data(),
                           static_cast<std::size_t>(kTexts[i].bytes.back()));
    CHECK(Exact::at(word) == i && Folded::at(word) == i);
    std::string upper = word;
    std::ranges::transform(upper, upper.begin(), [](char c) {
      return 'a' <= c && c <= 'z' ? static_cast<char>(c - 0x20) : c;
    });
    CHECK(Exact::at(upper) == 0 && Folded::at(upper) == i);
    for (const char next : {'\0', 'a', '_', '\x0f'})
      for (const std::size_t more : {1u, 2u, 7u, 15u, 40u}) {
        const std::string longer = word + std::string(more, next);
        CHECK(Exact::at(longer) == 0 && Folded::at(longer) == 0);
      }
    CHECK(Exact::at(std::string_view(word).substr(1)) == 0);
  }
  CHECK(Exact::at("") == 0 && Folded::at("") == 0);
  CHECK(Folded::at("fourteen\x7f"
                   "bytes") == 0);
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
}

void a_condition_reads_on_and_reports_the_cut() {
  Lexer lexer;
  const LexResolution ahead{
      .token = 2, .otherwise = 1, .test = LexTest::ahead, .entry = 1};
  // The matcher reads up to a `!`.
  const Matcher matcher(
      {{.onA = 1, .onBang = 2}, {.ends = {{0, 0, LexTest::none}}}}, {{}});
  lexer.tables.resolutions = &ahead;
  lexer.tables.match = &matcher.tables;
  Reading input(lexer.tables, "aaa!", cursiv::kNoCancel);
  Machine& m = input.machine;
  for (const unsigned width : {3u, 4u}) {
    m.read_to(m.src + width, lexer.tables.terminalCount);
    for (unsigned read = 0; read < 2; ++read) {
      const auto token =
          m.on_text([&] { return m.reading(kWinResolved, m.src).token == 2; });
      CHECK(token.value == (width == 4) && token.atCut == (width == 3));
    }
  }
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

void walks_report_the_caret_even_on_a_cached_suffix() {
  Lexer lexer;
  const std::uint64_t reach = 0;
  lexer.tables.terminalSets = &reach;
  lexer.classes['\n'] = lexer.classes['a'];
  const std::string blanks(kQuietSpan, ' ');
  Reading body(lexer.tables, blanks, cursiv::kNoCancel);
  auto& reader = body.machine;
  CHECK(reader.run_on(0, reader.src) == reader.end);
  CHECK(!reader.failed(reader.src));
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
      m.read_to(m.src + length, kEndOfInput);
      const char* want = m.src + begin;
      while (want != m.end && in[byte_at(want)] != 0) ++want;
      CHECK(m.run_on(run, m.src + begin) == want);
    }
  }
}

void walks_follow_the_input_window() {
  Lexer lexer;
  Reading input(lexer.tables, "aa", cursiv::kNoCancel);
  Machine& m = input.machine;
  const auto reads = [&](std::ptrdiff_t length) {
    return m.on_text([&] {
      const Token token = m.walk(m.src, 0, 1, m.src);
      return token.terminal() == 1 && token.end == m.src + length;
    });
  };
  // Once the text is read ahead a token is kept, and still tells that it met
  // the end of the text.
  std::vector<std::uint32_t> plan;
  resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, {}, plan, 0);
  for (int again = 0; again < 2; ++again) {
    const auto whole = reads(2);
    CHECK(whole.value && whole.atCut);
  }
  // A state the text does not lead to reads another token.
  CHECK(m.walk_on(m.src, 0, 4, m.src).terminal() == 2 && reads(2).value);
  m.read_to(m.src + 1, 1);
  const auto cut = reads(1);
  CHECK(cut.value && cut.atCut);
  m.read_to(m.src + 2, 2);
  CHECK(reads(2).value);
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
      CHECK(token.begin() == at);
      CHECK(token.terminal() == (successful ? 2 : 1));
      CHECK(token.end == (successful ? m.end : m.src + at + 1));
    }
    CHECK(scanned < 2 * text.size());
    // A token past every failed read has none to look for.
    CHECK(m.failed(m.src) == !successful && !m.failed(m.end));
  }
}

void a_nearer_failed_read_keeps_the_furthest_end() {
  Lexer lexer;
  const std::string half = 'a' + std::string(2047, ' ');
  const std::string text = half + '$' + half;
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  Machine& m = reading.machine;
  for (const char* const at : {m.src + 2049, m.src}) (void)m.walk(at, 0, 1, at);
  CHECK(m.failed(m.end - 1) && !m.failed(m.end));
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

void context_dependent_tokens_keep_the_normal_matcher() {
  Lexer lexer;
  const std::string text = std::string(4096, 'a') + " aa!";
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  Machine& m = reading.machine;
  for (const unsigned mode : {0u, 1u, 2u, 1u, 0u}) {
    const Token token = m.walk(m.src, mode, 1, m.src);
    CHECK(token.begin() == 0);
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
    m.read_to(m.src + length, kEndOfInput);
    for (const unsigned at : {0u, 10u, 40u})
      CHECK(m.run_on(0, m.src + at) == m.src + std::min(length, 1024u));
  }
  CHECK(m.run_on(1, m.src) == m.src);
  scanned = 0;
  Reading growing(lexer.tables, text, cursiv::kNoCancel);
  for (unsigned length = 64; length <= 1024; length += 64) {
    growing.machine.read_to(growing.machine.src + length, kEndOfInput);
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
    m.watchedTo = m.src;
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

void a_stand_holds_what_each_symbol_left_on_the_tape() {
  Lexer lexer;
  Reading input(lexer.tables, "abc de", cursiv::kNoCancel);
  Machine& m = input.machine;
  const auto read = [&](TextOffset begin, TextOffset end) {
    return token(begin, m.src + end, 1);
  };
  m.tape.makeRoom(8);
  // One record, several, then none, with a blank after the last of them.
  m.shift(1, 7, read(0, 1));
  m.shift(2, 8, read(1, 2));
  m.leaf(9, read(2, 3));
  m.push(3, m.tape.records());
  m.tape.hidden(3, 4, kSkippedElement);
  m.shift(4, 10, read(4, 6));
  m.at = m.end;
  std::vector<std::uint32_t> stands;
  m.stood(stands, 0, 0);
  m.stood_in(stands);

  Reading again(lexer.tables, "abc de", cursiv::kNoCancel);
  Machine& other = again.machine;
  CHECK(other.stand(stands, 6, 7));
  CHECK(other.top - other.frames == 5);
  const auto count = [&](std::size_t frame) {
    const NodeCount next = other.frames + frame + 1 == other.top
                               ? other.tape.records()
                               : other.frames[frame + 1].open;
    return next - other.frames[frame].open;
  };
  CHECK(count(0) == 0);
  CHECK(count(1) == 1 && other.tape.at(other.frames[1].open).element() == 7);
  CHECK(count(2) == 2);
  CHECK(count(3) == 0);
  CHECK(count(4) == 1 && other.tape.at(other.frames[4].open).element() == 10);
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
  CHECK(tokenMachine.match(1, tokenMachine.src) == nullptr);
  Matching matching;
  matching.start(m, {}, false);
  for (TextOffset at = 0; at < 2048; ++at) matching.go({.entry = 1, .at = at});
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
  a_keyword_is_its_whole_word();
  guards_report_when_the_window_cuts_their_input();
  a_condition_reads_on_and_reports_the_cut();
  line_reads_report_when_the_window_ends_in_blanks();
  walks_report_the_caret_even_on_a_cached_suffix();
  cached_suffixes_agree_with_complete_walks();
  walks_follow_the_input_window();
  many_reads_share_a_long_successful_or_failed_suffix();
  a_nearer_failed_read_keeps_the_furthest_end();
  a_short_read_keeps_no_point();
  context_dependent_tokens_keep_the_normal_matcher();
  sessions_never_reuse_another_parse();
  cached_runs_follow_shorter_and_longer_input_limits();
  cached_and_uncached_runs_read_the_stop();
  readings_share_the_same_indentation_opening();
  a_stand_holds_what_each_symbol_left_on_the_tape();
  long_token_and_trivia_scans_read_the_stop();
  return cursiv::test::report("Machine_test");
}
