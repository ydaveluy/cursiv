// The LR(1) automaton of a lowered grammar: the states of one core are kept
// apart where their lookaheads change a cell or a token (IELR), then joined
// wherever that changes neither.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/parser/Bits.hpp"

namespace cursiv::engine::gen {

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
  // The terminals the tests of its productions name, and those it reads as
  // its own whatever acts on them: what follows a test that names tokens,
  // and the operators it refuses.
  std::vector<std::uint16_t> named;
  std::vector<std::uint16_t> follow;
  // Whether a bar stands in it: it reads the token that comes, whatever it
  // does with it.
  bool barred = false;
  // The set of trivia scopes its tokens are read under; per terminal it
  // shifts, those of that token; per production it reduces, those of the
  // token after it, ascending.
  Bits scopes;
  std::vector<std::pair<std::uint16_t, Bits>> governs;
  std::vector<std::pair<std::uint32_t, Bits>> behind;
  // The terminals its stack may not take: those a merge of contexts may have
  // given it, and those a test may refuse once it reduced. Ascending.
  std::vector<std::uint16_t> doubted;
  // The terminals only tests of its own reductions may refuse: none does once
  // it reduced. Ascending.
  std::vector<std::uint16_t> settled;
  // The terminals it reduces on only for a token in hand that a gate let
  // through: its lexer reads none of them. Ascending.
  std::vector<std::uint16_t> through;
  // The symbol read into it, none into the start.
  [[nodiscard]] std::optional<Symbol> read(const Cfg& cfg) const {
    const auto& item = kernel.front();
    if (item.dot == 0) return std::nullopt;
    return cfg.productions[item.production].rhs[item.dot - 1];
  }
};

struct LrAutomaton {
  // State 0 is the start.
  std::vector<LrState> states;
  // Per condition of the grammar, the state what it reads is read from.
  std::vector<std::uint32_t> conditions;
  // Per nonterminal, whether it may read nothing.
  std::vector<bool> nullable;
  // Per state, those it is entered from.
  [[nodiscard]] std::vector<std::vector<std::uint32_t>> entered() const;
};

// The left-corner component of each nonterminal, past the `nullable` ones.
std::vector<std::uint32_t> left_components(
    const Cfg& cfg, const std::vector<bool>& nullable = {});

// Where a production's first token may come after symbols that may read
// nothing, and its caller reads otherwise, each of them is told apart as it
// reads something or nothing: the token is then the first or not.
void split_leads(Cfg& cfg);

// Per trivia scope, `Region::shadows`; per test of the token that comes,
// `Test::shadows`. `reads` as `lex_rivals` gives it.
void shadow_tests(Cfg& cfg, const std::vector<RivalRow>& reads);

// The tokens that may read the text of a trivia passed under the set `scopes`.
Bits trivia_shadows(const Cfg& cfg, const Bits& scopes);

// The production a state reduces whatever token comes, kNone where the token
// decides: its one action, with no bar or test but conditions, and no token the
// production waits for; a node that reads nothing waits for the token.
std::uint32_t reduced_alone(const Cfg& cfg, const LrState& state);

// How many states shift each terminal. Those that may read one text count
// together: the patterns, and the literals of one spelling.
std::vector<std::size_t> shift_counts(Cfg& cfg);

// Normalizes left recursions and token bars, then builds.
// `takes` comes from `lex_rivals`; `lalr` splits no state by its lookaheads.
LrAutomaton build_lr1(Cfg& cfg, const std::vector<RivalRow>& takes,
                      bool lalr = false, std::vector<bool> kept = {});

}  // namespace cursiv::engine::gen
