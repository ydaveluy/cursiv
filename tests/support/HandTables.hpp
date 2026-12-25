// Tables written by hand for the tests of the reader, and a text read with
// them.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Match.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"

namespace support::hand {

using namespace cursiv;
using namespace cursiv::engine;

// The bytes `scan` was asked about.
inline std::uint64_t scanned = 0;

inline const char* scan(const std::uint8_t* in, const char* p,
                        const char* end) {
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
  // Eighteen classes per row, two blocks, shared where equal.
  std::array<std::uint16_t, 80> next{};
  std::array<std::uint16_t, 10> rows{0, 1, 2, 1, 2, 3, 4, 3, 0, 1};
  std::array<LexState, 5> states{{{0, 0}, {0, 0}, {1, 0}, {0, 0}, {2, 0}}};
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
    next[32] = 2;
    next[48] = next[64] = 3;
    next[49] = 4;
    for (unsigned b = 0; b < 256; ++b) {
      sets[b] = b == 'a' || b == ' ';
      sets[256 + b] = b >= '0' && b <= '9';
      sets[512 + b] = b != '$' && b != '\\' && b != '`';
      sets[768 + b] = b % 3 != 0;
    }
    tables.byteClass = classes.data();
    tables.lexNext = {next.data(), rows.data(), 2};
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
  std::vector<std::uint16_t> next = std::vector<std::uint16_t>(16);
  std::vector<std::uint16_t> rows{0};
  std::vector<MatchState> states{{0, 0, 0, false}};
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
      const bool leads = state.onA != 0 || state.onBang != 0;
      const auto first = static_cast<std::uint32_t>(ends.size());
      ends.insert(ends.end(), state.ends.begin(), state.ends.end());
      states.push_back(
          {first, static_cast<std::uint32_t>(ends.size()), 0, leads});
      rows.push_back(static_cast<std::uint16_t>(rows.size()));
      next.insert(next.end(), {0, state.onA, state.onBang});
      next.resize(16 * rows.size());
    }
    tables = {classes.data(), {next.data(), rows.data(), 1},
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

}  // namespace support::hand
