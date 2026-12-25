#include "cursiv/engine/parser/Closers.hpp"

#include <algorithm>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

namespace cursiv::engine::gen {

namespace {

constexpr std::uint64_t kInf = ~std::uint64_t{0};
std::uint64_t add(std::uint64_t a, std::uint64_t b) {
  return a > kInf - b ? kInf : a + b;
}
std::uint16_t capped(std::uint64_t n) {
  return static_cast<std::uint16_t>(
      std::min<std::uint64_t>(n, KernelCost::kNever));
}
using Cost = std::pair<std::uint64_t, std::uint32_t>;
using Cheapest = std::priority_queue<Cost, std::vector<Cost>, std::greater<>>;

}  // namespace

Closers closers(const Cfg& cfg, const LrAutomaton& automaton) {
  const std::vector<Production>& prods = cfg.productions;
  const std::size_t nnts = cfg.nonterminals;
  const std::size_t nprods = prods.size();
  if (nnts > KernelCost::kNone)
    throw Refused("the grammar has too many nonterminals");

  // The fewest tokens each nonterminal reads, cheapest priced first. An
  // implied token costs the token it stands for, and a production that only
  // tests one costs it, unless the end of input meets the test.
  std::vector<std::uint64_t> yield(nnts, kInf);
  const auto readers = cfg.productionUsers();
  std::vector<std::uint32_t> unpriced(nprods, 0);
  for (const auto& users : readers)
    for (const std::uint32_t p : users) ++unpriced[p];
  const auto yield_of = [&](Symbol s) {
    return is_terminal(s) ? std::uint64_t{1} : yield[index_of(s)];
  };
  Cheapest cheapest;
  const auto price = [&](std::uint32_t p) {
    if (prods[p].implied) return;
    const bool ends =
        std::ranges::any_of(prods[p].tests, [&](const Test& test) {
          return std::ranges::find(test.ahead, kEndOfInput) != test.ahead.end();
        });
    std::uint64_t cost = prods[p].testedOnly() && !ends ? 1 : 0;
    for (const Symbol s : prods[p].rhs) cost = add(cost, yield_of(s));
    if (cost != kInf) cheapest.emplace(cost, prods[p].lhs);
  };
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (unpriced[p] == 0) price(p);
  while (!cheapest.empty()) {
    const auto [cost, nt] = cheapest.top();
    cheapest.pop();
    if (yield[nt] != kInf) continue;
    yield[nt] = cost;
    for (const std::uint32_t reader : readers[nt])
      if (--unpriced[reader] == 0) price(reader);
  }

  // What each item still reads at least.
  std::vector<std::size_t> itemAt(nprods + 1, 0);
  for (std::size_t p = 0; p < nprods; ++p) {
    if (prods[p].rhs.size() >
        std::numeric_limits<decltype(KernelCost::frames)>::max())
      throw Refused("a production has too many symbols");
    itemAt[p + 1] = itemAt[p] + prods[p].rhs.size() + 1;
  }
  std::vector<std::uint64_t> rest(itemAt[nprods], 0);
  for (std::uint32_t p = 0; p < nprods; ++p)
    for (std::size_t i = prods[p].rhs.size(); i-- > 0;)
      rest[itemAt[p] + i] =
          add(yield_of(prods[p].rhs[i]), rest[itemAt[p] + i + 1]);
  const auto rest_of = [&](std::uint32_t p, std::size_t dot) {
    return rest[itemAt[p] + dot];
  };

  Closers out;

  const auto component = left_components(cfg);
  out.turns.resize(nprods);
  for (std::size_t p = 0; p < nprods; ++p) {
    const auto& q = prods[p];
    out.turns[p] = !q.rhs.empty() && !is_terminal(q.rhs[0]) &&
                   component[q.lhs] == component[index_of(q.rhs[0])];
  }
  out.nullable = cfg.nullable();

  // Each state's kernel, its items followed by those past the symbols passed
  // at their dots, and the nonterminals each production begins with, past
  // those it passes.
  out.kernels.reserve(automaton.states.size());
  for (const auto& state : automaton.states) {
    std::vector<std::uint64_t>& kernel = out.kernels.emplace_back();
    kernel.reserve(state.kernel.size());
    for (const auto& [prod, from, frames] : state.kernel) {
      const std::vector<Symbol>& rhs = prods[prod].rhs;
      for (std::uint32_t dot = from;; ++dot) {
        const bool reads = dot < rhs.size() && !is_terminal(rhs[dot]);
        kernel.push_back(KernelCost{
            .lhs = from == 0 ? KernelCost::kAccept
                             : static_cast<std::uint16_t>(prods[prod].lhs),
            .symbol = reads ? static_cast<std::uint16_t>(index_of(rhs[dot]))
                            : KernelCost::kNone,
            .frames = static_cast<std::uint16_t>(frames),
            .tail = capped(rest_of(prod, dot + reads))}
                             .packed());
        if (!reads || !cfg.passes(rhs[dot])) break;
      }
    }
  }
  for (const std::uint64_t n : yield) out.yields.push_back(capped(n));
  out.begins.resize(nnts);
  for (std::uint32_t p = 0; p < nprods; ++p) {
    const auto& rhs = prods[p].rhs;
    for (std::size_t at = 0; at < rhs.size() && !is_terminal(rhs[at]); ++at) {
      if (rest_of(p, at + 1) != kInf)
        out.begins[prods[p].lhs].emplace_back(index_of(rhs[at]),
                                              rest_of(p, at + 1));
      if (!cfg.passes(rhs[at])) break;
    }
  }
  return out;
}

void Closers::corners(const std::vector<bool>& asked,
                      const std::vector<bool>& completed,
                      std::vector<std::uint32_t>& cornerAt,
                      std::vector<std::uint32_t>& out) const {
  Cheapest cheapest;
  std::vector<std::uint64_t> distance(begins.size(), kInf);
  std::vector<std::uint32_t> reached;
  cornerAt.push_back(0);
  for (std::uint32_t nt = 0; nt < begins.size(); ++nt) {
    if (asked[nt]) {
      distance[nt] = 0;
      reached.push_back(nt);
      cheapest.emplace(0, nt);
    }
    while (!cheapest.empty()) {
      const auto [cost, at] = cheapest.top();
      cheapest.pop();
      if (cost != distance[at]) continue;
      for (const auto& [next, more] : begins[at]) {
        const std::uint64_t to = add(cost, more);
        if (to >= distance[next]) continue;
        if (distance[next] == kInf) reached.push_back(next);
        distance[next] = to;
        cheapest.emplace(to, next);
      }
    }
    std::ranges::sort(reached);
    for (const std::uint32_t corner : reached) {
      if (corner != nt && completed[corner])
        out.push_back(corner | std::uint32_t{capped(distance[corner])} << 16);
      distance[corner] = kInf;
    }
    reached.clear();
    cornerAt.push_back(static_cast<std::uint32_t>(out.size()));
  }
}

}  // namespace cursiv::engine::gen
