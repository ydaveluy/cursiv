// The LR(1) automaton of a lowered grammar: the states of one core are kept
// apart where their lookaheads change a cell or a token (IELR), then joined
// wherever that changes neither.
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"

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
  // Its kernel's items: production, dot.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> kernel;
  // The terminals the tests of its productions name, and those it reads as
  // its own whatever acts on them: what follows a test that names tokens,
  // and the operators it refuses.
  std::vector<std::uint16_t> named;
  std::vector<std::uint16_t> follow;
  // Whether a bar stands in it: it reads the token that comes, whatever it
  // does with it.
  bool barred = false;
  // The trivia scopes its tokens are read under, a bit a scope; per terminal
  // it shifts, those of that token; per production it reduces, those of the
  // token after it, ascending.
  std::uint64_t scopes = 1;
  std::vector<std::pair<std::uint16_t, std::uint64_t>> governs;
  std::vector<std::pair<std::uint32_t, std::uint64_t>> behind;
  // The terminals a merge of contexts may have given it, which may stand
  // where a terminal it reads does: its stack may not take them. Ascending.
  std::vector<std::uint16_t> doubted;
  // The terminals it reduces on only for a token in hand that a gate let
  // through: its lexer reads none of them. Ascending.
  std::vector<std::uint16_t> through;
};

struct LrAutomaton {
  // State 0 is the start.
  std::vector<LrState> states;
  // Per condition of the grammar, the state what it reads is read from.
  std::vector<std::uint32_t> conditions;
};

// The left-corner component of each nonterminal, past any given leading conditions.
std::vector<std::uint32_t> left_components(const Cfg& cfg, std::span<const std::uint32_t> prefix = {},
                                           const std::vector<bool>& nullable = {});

// Where a production's first token may come after symbols that may read
// nothing, and its caller reads otherwise, each of them is told apart as it
// reads something or nothing: the token is then the first or not.
void split_leads(Cfg& cfg);

// Per trivia scope, `Region::shadows`; per test of the token that comes,
// `Test::shadows`. `reads` as `lex_rivals` gives it.
void shadow_tests(Cfg& cfg, const std::vector<RivalRow>& reads);

// The tokens that may read the text of a trivia passed under `scopes`, a bit
// a scope.
Bits trivia_shadows(const Cfg& cfg, std::uint64_t scopes);

// The production a state reduces whatever token comes, kNone where the token
// decides: its one action, no bar in it, no test but conditions, which read
// the text in their own mode, and no token the production waits for. A node
// that reads nothing waits for the token, to stand where it begins.
std::uint32_t reduced_alone(const Cfg& cfg, const LrState& state);

// Normalizes guarded prefixes, recursive omissions and token bars before building.
// `takes` comes from `lex_rivals`; `always` names the trivia every state reads.
// Rebuilding is stable; nonzero `maxStates` limits refinement to the hottest cells.
LrAutomaton build_lr1(Cfg& cfg, const std::vector<RivalRow>& takes, const Bits& always,
                      std::uint32_t maxStates = 0);

}  // namespace cursiv::engine::gen
