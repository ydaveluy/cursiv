#include "cursiv/engine/parser/Closers.hpp"

#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
#include "cursiv/engine/parser/Tables.hpp"

namespace {

using namespace cursiv::engine::gen;

void kernel_costs_fit_their_packed_fields() {
  using cursiv::engine::KernelCost;
  Cfg cfg;
  cfg.nonterminals = KernelCost::kNone;
  const auto last = cfg.nonterminals - 1;
  cfg.terminals.resize(2);
  cfg.productions.resize(2);
  cfg.productionsOf.resize(cfg.nonterminals);
  cfg.productionsOf[0] = {0};
  cfg.productionsOf[last] = {1};
  cfg.productions[0].rhs = {nonterminal(last), 1, 1};
  cfg.productions[1].lhs = last;
  cfg.productions[1].rhs.assign(65535, 1);
  LrAutomaton lr;
  lr.states.emplace_back().kernel = {{0, 0, 0}, {1, 65535, 65535}};
  lr.stacked = 1;
  const auto costs = closers(cfg, lr);
  const auto start = KernelCost::of(costs.kernels[0][0]);
  CHECK(start.symbol == last && start.tail == 2);
  const auto completed = KernelCost::of(costs.kernels[0][1]);
  CHECK(completed.lhs == last && completed.frames == 65535);
  const auto refused = [&](std::string_view message) {
    try {
      (void)closers(cfg, lr);
      CHECK(false);
    } catch (const Refused& error) {
      CHECK(error.what() == message);
    }
  };
  cfg.productions[1].rhs.push_back(1);
  refused("a production has too many symbols");
  ++cfg.nonterminals;
  cfg.productions[1].rhs.pop_back();
  cfg.productionsOf.emplace_back();
  refused("the grammar has too many nonterminals");
}

}  // namespace

int main() {
  kernel_costs_fit_their_packed_fields();
  return cursiv::test::report("Closers_test");
}
