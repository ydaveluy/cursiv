// The LR(1) automaton of a lowered grammar: the states of one core are kept
// apart where their lookaheads change a cell or a token (IELR), then joined
// wherever that changes neither.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/lexer/ByteSet.hpp"
#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/engine/parser/Bits.hpp"

namespace cursiv::engine::gen {

// Per terminal `u`: in `reads`, those that read as far as `u` or further on
// some text of `u`; in `takes`, those whose token may stand in its place: they
// end there and rank first, or read on, past a keyword by no word character.
struct LexRivals {
  std::vector<RivalRow> reads;
  std::vector<RivalRow> takes;
  // Those a lexer of both may tell where `u` ends too.
  std::vector<RivalRow> tells;
  // Terminals that rank alike on some texts, each of `one` with each of
  // `other`: the bytes these texts begin with, and those they have second.
  struct Shared {
    Bits one, other;
    std::array<ByteSet, 2> bytes{};
  };
  std::vector<Shared> shared;
  // Per terminal, the others it shares a text with; of these, those that may
  // read a text a lexer of both told as it, not as the first of them.
  std::vector<Bits> alike, behind;
  // The grammar's word class.
  cursiv::detail::ClassRanges word;
};

struct LrState {
  // Terminal, target; ascending.
  std::vector<std::pair<std::uint16_t, std::uint32_t>> shifts;
  // Production, the terminals it is reduced on; ascending. Reducing
  // production 0 accepts. A terminal with more than one action is a cell the
  // text decides.
  std::vector<std::pair<std::uint32_t, Bits>> reduces;
  // Nonterminal index, target; ascending.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> gotos;
  // Passed symbols advance the dot without pushing a frame.
  struct Item {
    std::uint32_t production, dot, frames;
    bool operator==(const Item&) const = default;
  };
  std::vector<Item> kernel;
  // The frames the reduction of `production` takes off: those of its kernel
  // item whose symbols past the dot are all passed, none where the state
  // opens it. A copy is reduced where its node is.
  [[nodiscard]] std::uint32_t height(const Cfg& cfg,
                                     std::uint32_t production) const {
    const std::uint32_t copied = cfg.productions[production].copyOf;
    const std::uint32_t node = copied == kNone ? production : copied;
    const auto& rhs = cfg.productions[node].rhs;
    for (const auto& item : kernel)
      if (item.production == node &&
          std::all_of(rhs.begin() + item.dot, rhs.end(),
                      [&](Symbol s) { return cfg.passes(s); }))
        return item.frames;
    return 0;
  }
  // The terminals its tests name, those that wait behind a test that names
  // tokens, and those it refuses.
  std::vector<std::uint16_t> named;
  // Per tested production, the tokens that may follow it; ascending.
  std::vector<std::pair<std::uint32_t, Bits>> waits;
  // The tokens the bars that stand in it refuse: with one, it reads the token
  // that comes, whatever it does with it.
  std::vector<std::uint16_t> barred;
  // The set of trivia scopes its tokens are read under; per terminal it
  // shifts, those of that token; per production it reduces, those of the
  // token after it, ascending.
  Bits scopes;
  std::vector<std::pair<std::uint16_t, Bits>> governs;
  std::vector<std::pair<std::uint32_t, Bits>> behind;
  // The tokens it reduces on or only a test names, where it may refuse them:
  // ascending, each with the state that reads its text again for the others:
  // this one where its lexer does not read the token, kNone where its
  // reductions give the text back. `settled` where only tests of its own refuse
  // it, else `again` holds the productions that state leaves out though their
  // tests may hold: they give the text back too. Ascending.
  struct Rest {
    std::uint16_t terminal = 0;
    bool settled = false;
    std::uint32_t state = 0;
    std::vector<std::uint32_t> again{};
    bool operator==(const Rest&) const = default;
  };
  std::vector<Rest> rests;
  // The terminals it reduces on only for a token in hand that a gate let
  // through: its lexer reads none of them. Ascending.
  std::vector<std::uint16_t> through;
  // The terminals it reads for itself: those it shifts or refuses, and those
  // that may follow what it reduces on them.
  [[nodiscard]] Bits own(const Cfg& cfg) const {
    Bits out(cfg.terminals.size());
    for (const auto& [prod, on] : reduces) {
      if (!Cfg::allowsFollowingToken(cfg.productions[prod])) continue;
      const Bits* after = find_key(waits, prod);
      Bits read = on;
      out.merge(after == nullptr ? read : read &= *after);
    }
    for (const std::uint16_t t : through) out.reset(t);
    for (const std::uint16_t t : barred) out.set(t);
    for (const auto& [terminal, to] : shifts) out.set(terminal);
    return out;
  }
  // The symbol read into it, none into the start.
  [[nodiscard]] std::optional<Symbol> read(const Cfg& cfg) const {
    const auto& item = kernel.front();
    if (item.dot == 0) return std::nullopt;
    return cfg.productions[item.production].rhs[item.dot - 1];
  }
};

struct LrAutomaton {
  // State 0 is the start. Those from `stacked` on only read a text again for
  // the state on top of the stack: nothing leads to them.
  std::vector<LrState> states;
  std::size_t stacked = 0;
  // Per condition of the grammar, the state what it reads is read from.
  std::vector<std::uint32_t> conditions;
  // Per nonterminal, whether it may read nothing.
  std::vector<bool> nullable;
  // Per state, those it is entered from.
  [[nodiscard]] std::vector<std::vector<std::uint32_t>> entered() const;
};

// The left-corner component of each nonterminal, past the `nullable` ones and
// the conditions asked before a token.
std::vector<std::uint32_t> left_components(
    const Cfg& cfg, const std::vector<bool>& nullable = {});

// Where a production's first token may come after symbols that may read
// nothing, and its caller reads otherwise, each of them is told apart as it
// reads something or nothing: the token is then the first or not.
void split_leads(Cfg& cfg);

// Per trivia scope, `Region::shadows`; per test of the token that comes,
// `Test::shadows`. `reads` as `lex_rivals` gives it.
void shadow_tests(Cfg& cfg, const std::vector<RivalRow>& reads);

// The trivia passed under the set `scopes`, and the tokens that may read the
// text of one.
Bits trivia_of(const Cfg& cfg, const Bits& scopes);
Bits trivia_shadows(const Cfg& cfg, const Bits& scopes);

// The production a state reduces whatever token comes, kNone where the token
// decides: its one action, with no bar, and no test but conditions, which read
// the text themselves; a node that reads nothing waits for the token.
std::uint32_t reduced_alone(const Cfg& cfg, const LrState& state);

// How many states shift each terminal. Those that may read one text count
// together: the patterns, and the literals of one spelling.
std::vector<std::size_t> shift_counts(Cfg& cfg);

// Normalizes left recursions and token bars, then builds.
// `lalr` splits no state by its lookaheads.
LrAutomaton build_lr1(Cfg& cfg, const LexRivals& rivals, bool lalr = false,
                      std::vector<bool> kept = {});

}  // namespace cursiv::engine::gen
