// The order a repair tries the terminals a state acts on: those that go on with
// a rule begun, the outermost first, then those that begin one, as the grammar
// reads them from left to right. Keywords go last of all.
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/Closers.hpp"
#include "cursiv/engine/parser/Lr1.hpp"

namespace cursiv::engine::gen {

class InsertOrder {
 public:
  InsertOrder(const Cfg& cfg, const LrAutomaton& automaton,
              const Closers& needs);

  // The terminals of `row` that `state` reaches, in the order a repair tries
  // them: the walk stops once it met all of those that a rule reads.
  void of(std::uint32_t state, const Bits& row,
          std::vector<std::uint16_t>& out);

 private:
  using Item = std::pair<std::uint32_t, std::uint32_t>;

  // A list of states, kept once: the states ending a rule return to all its
  // callers, so few lists stand for many states. Once read, it holds its
  // kernel items and the lists they return to.
  struct Listed {
    const std::vector<std::uint32_t>* states;
    std::vector<Item> items{};
    std::vector<std::uint32_t> returns{};
    bool filled = false;
  };
  void rank_productions();
  std::uint32_t list_of(std::vector<std::uint32_t> states);
  const Listed& filled(std::uint32_t id);
  void read(const Bits& row, std::size_t want, std::vector<std::uint16_t>& out);
  std::uint32_t returns(std::uint32_t state);

  const Cfg& _cfg;
  const LrAutomaton& _lr;
  const Closers& _needs;
  // Per production, the dot from which what is left may read nothing.
  std::vector<std::uint32_t> _nullFrom;
  std::vector<std::uint64_t> _rank;
  // Per production, its first item number.
  std::vector<std::uint32_t> _base{0};
  std::vector<std::vector<std::uint32_t>> _entered;
  std::vector<std::uint32_t> _returnsOf;
  // The terminals some rule reads.
  Bits _read;
  std::map<std::vector<std::uint32_t>, std::uint32_t> _listIds;
  std::deque<Listed> _lists;
  VisitMarks _seen, _met, _walked, _placed, _under;
  std::vector<std::uint32_t> _level, _next;
  // The items to read, and whether their rule is begun.
  std::vector<std::tuple<std::uint32_t, std::uint32_t, bool>> _todo;
  std::vector<std::uint16_t> _ahead;
};

}  // namespace cursiv::engine::gen
