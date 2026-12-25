// What the constructs a state is in still need to be whole: the tables the
// fewest tokens that complete a stack are read from.
#pragma once

#include <cstdint>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
#include "cursiv/engine/parser/Tables.hpp"

namespace cursiv::engine::gen {

struct Closers {
  // Per state its kernel; per nonterminal what its productions begin with, each
  // with the tokens past it, and the fewest tokens it reads (see
  // `Tables::kernels`).
  std::vector<std::vector<std::uint64_t>> kernels;
  std::vector<std::vector<std::pair<std::uint32_t, std::uint64_t>>> begins;
  std::vector<std::uint16_t> yields;
  // Per nonterminal, whether it may read nothing; per production, whether it
  // goes on from a left operand of its own recursion.
  std::vector<bool> nullable;
  std::vector<bool> turns;

  // Of each nonterminal `asked` names, the nonterminals its derivations begin
  // with that `completed` names, ascending, as `nonterminal | tokens << 16`
  // into `out`; per nonterminal, where its own begin into `cornerAt`.
  void corners(const std::vector<bool>& asked,
               const std::vector<bool>& completed,
               std::vector<std::uint32_t>& cornerAt,
               std::vector<std::uint32_t>& out) const;
};

Closers closers(const Cfg& cfg, const LrAutomaton& automaton);

}  // namespace cursiv::engine::gen
