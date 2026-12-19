// The lexer's automaton as the mode of one state reads it: a step is dead
// where no terminal of the mode ends there or past it.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "cursiv/engine/parser/Machine.hpp"

namespace cursiv::engine {

// What a mode reads where the automaton stands: the terminal, where its
// token ends, and the terminal a keyword read there keeps the spelling from.
struct Ending {
  std::uint16_t terminal = kNoToken;
  std::uint16_t reserved = kNoToken;
  TextOffset end = 0;
  // Whether the lexer read past the end to end the token there: a guard of
  // its own, or a keyword's word test.
  bool bounded = false;
  bool literal = false;
};

struct ModeLexer {
  Machine& m;
  // A fault mode has no LR follow set.
  std::uint16_t mode, followSet;

  ModeLexer(Machine& machine, std::uint32_t state, Indented where)
      : m(machine),
        mode(m.t.readMode(state, where.muted())),
        followSet(m.t.followOf[state]) {}
  ModeLexer fault() const {
    ModeLexer fault = *this;
    fault.mode = m.t.modeFault[mode];
    fault.followSet = kNoToken;
    return fault;
  }
  std::uint64_t key(TextOffset at) const {
    return std::uint64_t{mode} << 48 | std::uint64_t{followSet} << 32 | at;
  }
  // Whether a terminal of the mode ends in `s` or past it.
  [[nodiscard]] bool lives(std::uint16_t s) const {
    return s != 0 && (accepts(s) || lex_continues(m.t.modes[mode].onward, s));
  }
  // Whether mode `other` reads in `s` as this one does.
  [[nodiscard]] bool alike(std::uint16_t other, std::uint16_t s) const {
    const auto& here = m.t.modes[mode];
    const auto& there = m.t.modes[other];
    const std::uint16_t accept = m.t.lexStates[s].accept;
    return here.win.at(0, accept) == there.win.at(0, accept) &&
           lex_continues(here.onward, s) == lex_continues(there.onward, s);
  }
  // Whether the mode reads `terminal`.
  [[nodiscard]] bool reads(std::uint16_t terminal) const {
    return followSet == kNoToken ||
           m.t.terminalTrivia[terminal] != Trivia::none ||
           m.t.inSet(followSet, terminal);
  }
  // The terminal of the mode that `s` leads to, the one the lexer ranks
  // first: what a token's body waits for. `kNoToken` for none.
  [[nodiscard]] std::uint16_t leads_to(std::uint16_t s) const {
    const Tables& t = m.t;
    const std::uint64_t* reach = t.setOf(t.lexStates[s].reach);
    std::uint16_t first = kNoToken;
    for (std::uint32_t w = 0; w < t.followWords; ++w)
      for (std::uint64_t bits = reach[w]; bits != 0; bits &= bits - 1) {
        const auto terminal =
            static_cast<std::uint16_t>(w * 64 + std::countr_zero(bits));
        if (reads(terminal) && (first == kNoToken || t.terminalRank[terminal] <
                                                         t.terminalRank[first]))
          first = terminal;
      }
    return first;
  }
  // Whether a terminal of `set` ends in `s` or past it.
  [[nodiscard]] bool reaches(std::uint16_t s,
                             const std::vector<std::uint64_t>& set) const {
    const Tables& t = m.t;
    const std::uint64_t* reach = t.setOf(t.lexStates[s].reach);
    for (std::uint32_t w = 0; w < t.followWords; ++w)
      if ((reach[w] & set[w]) != 0) return true;
    return false;
  }
  // The state byte `b` leads to from `s`, none where the mode reads nothing
  // through it.
  [[nodiscard]] std::uint16_t step(std::uint16_t s, unsigned char b) const {
    const std::uint16_t to = m.t.transition(s, m.t.byteClass[b]);
    return lives(to) ? to : std::uint16_t{0};
  }
  std::uint16_t winner(std::uint16_t s) const {
    return m.t.modes[mode].win.at(0, m.t.lexStates[s].accept);
  }
  // The byte alone wins as trivia without a guard or a matcher.
  [[nodiscard]] bool trivia(const char* p) const {
    if (mode == kNoToken) return false;
    const auto token = winner(m.t.transition(1, m.t.byteClass[byte_at(p)]));
    return token < kWinNone && m.t.terminalTrivia[token] != Trivia::none;
  }
  // Whether a terminal of the mode ends in `s`.
  [[nodiscard]] bool accepts(std::uint16_t s) const {
    return winner(s) != kWinNone;
  }
  // Visit matchers in lexical rank order and return the first ordinary ending.
  template <class Match>
  Ending ending(std::uint16_t s, TextOffset p, LexWork& work,
                Match match) const {
    auto r = m.reading(winner(s), m.src + p, &work);
    while (r.test == LexTest::match && !work.cut) {
      match(r);
      r = m.reading(r.otherwise, m.src + p, &work);
    }
    if (work.cut || r.token == kNoToken || r.back > p) return {};
    return {r.token,
            r.test == LexTest::word && r.otherwise < kWinNone ? r.otherwise
                                                              : kNoToken,
            p - r.back, r.back != 0 || r.test != LexTest::none, r.literal};
  }
  Ending ending(std::uint16_t s, TextOffset p, LexWork& work) const {
    return ending(s, p, work, [](const LexResolution&) {});
  }
};

}  // namespace cursiv::engine
