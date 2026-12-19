#include "cursiv/engine/parser/Closers.hpp"

#include <algorithm>
#include <functional>
#include <limits>
#include <queue>
#include <utility>

#include "cursiv/engine/grammar/Worklist.hpp"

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
  const std::size_t nterms = cfg.terminals.size();
  const std::size_t nnts = cfg.nonterminals;
  const std::size_t nprods = prods.size();
  if (nnts > KernelCost::kNone)
    throw Refused("the grammar has too many nonterminals");

  // The fewest tokens each nonterminal reads. The cheapest one not priced yet
  // gets no cheaper, so a production is read once, when the last nonterminal
  // it names is priced. A condition is the text's to meet, not a repair's: an
  // implied token costs the token it stands for, a test of the token that
  // comes costs that token, and a test the end of input or of a section
  // meets costs none.
  std::vector<std::uint64_t> yield(nnts, kInf);
  std::vector<bool> ending(nterms, false);
  for (const Region& region : cfg.regions) ending[region.end] = true;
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
          return std::ranges::any_of(
              test.ahead, [&](std::uint16_t t) { return ending[t]; });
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
        std::numeric_limits<decltype(KernelCost::dot)>::max())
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

  // The first terminals of each nonterminal's shortest readings: those of
  // the first symbol that reads anything in each. A set only grows.
  std::vector<Bits> first(nnts, Bits(nterms));
  const auto first_from = [&](std::uint32_t p, std::size_t dot, Bits& out) {
    for (; dot < prods[p].rhs.size(); ++dot) {
      const Symbol s = prods[p].rhs[dot];
      if (yield_of(s) == 0) continue;
      if (!is_terminal(s)) return out.merge(first[index_of(s)]);
      const bool fresh = !out.test(s);
      out.set(s);
      return fresh;
    }
    return false;
  };
  {
    Worklist work(nprods);
    std::vector<bool> shortest(nprods, false);
    for (std::uint32_t p = 0; p < nprods; ++p)
      if (yield[prods[p].lhs] != kInf && rest_of(p, 0) == yield[prods[p].lhs]) {
        work.add(p);
        shortest[p] = true;
      }
    while (!work.empty()) {
      const std::uint32_t p = work.take();
      if (!first_from(p, 0, first[prods[p].lhs])) continue;
      for (const std::uint32_t reader : readers[prods[p].lhs])
        if (shortest[reader]) work.add(reader);
    }
  }

  Closers out;

  // What an item needs: nothing counted for one that may have read nothing
  // yet, the options it begins with left out, nor for a list's continuation.
  // A list read stands before the dot even where it read no item.
  const auto component = left_components(cfg);
  out.turns.resize(nprods);
  for (std::size_t p = 0; p < nprods; ++p) {
    const auto& q = prods[p];
    out.turns[p] = !q.rhs.empty() && !is_terminal(q.rhs[0]) &&
                   component[q.lhs] == component[index_of(q.rhs[0])];
  }
  out.nullable = cfg.nullable();
  const std::vector<bool>& turns = out.turns;
  std::vector<bool> list(nnts, false);
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (turns[p]) list[prods[p].lhs] = true;
  std::vector<std::size_t> skippable(nprods, 0);
  for (std::uint32_t p = 1; p < nprods; ++p)
    for (const Symbol s : prods[p].rhs) {
      if (is_terminal(s) || !out.nullable[index_of(s)] || list[index_of(s)])
        break;
      ++skippable[p];
    }
  const auto needed = [&](std::uint32_t prod, std::uint32_t dot) {
    if (prod != 0 && dot <= skippable[prod]) return kInf;
    if (dot == 1 && turns[prod]) return kInf;
    return rest_of(prod, dot);
  };
  VisitMarks opened;
  std::vector<std::uint32_t> open;
  std::vector<Symbol> shortest;
  out.rows.assign(automaton.states.size(), Bits(nterms));
  for (std::size_t s = 0; s < automaton.states.size(); ++s) {
    const auto& kernel = automaton.states[s].kernel;
    std::uint64_t need = kInf;
    for (const auto& [prod, dot] : kernel)
      need = std::min(need, needed(prod, dot));
    if (need == 0 || need == kInf) continue;
    Bits& row = out.rows[s];
    for (const auto& [prod, dot] : kernel)
      if (needed(prod, dot) == need) first_from(prod, dot, row);
    if (need == 1) continue;
    // Only a shorter direct shift in the closure can narrow this row.
    opened.next();
    shortest.clear();
    std::uint64_t least = need;
    const auto visit = [&](std::uint32_t prod, std::uint32_t dot) {
      if (dot == prods[prod].rhs.size()) return;
      const Symbol symbol = prods[prod].rhs[dot];
      if (!is_terminal(symbol)) {
        if (opened.first(index_of(symbol))) open.push_back(index_of(symbol));
        return;
      }
      const auto cost = rest_of(prod, dot);
      if (cost >= need || cost > least || !row.test(symbol)) return;
      if (cost < least) shortest.clear();
      least = cost;
      shortest.push_back(symbol);
    };
    for (const auto& [prod, dot] : kernel) visit(prod, dot);
    while (!open.empty()) {
      const auto nt = open.back();
      open.pop_back();
      for (const auto prod : cfg.productionsOf[nt]) visit(prod, 0);
    }
    if (!shortest.empty()) {
      row.clear();
      for (const Symbol t : shortest) row.set(t);
    }
  }

  // Each state's kernel, and the nonterminals each production begins with.
  out.kernels.reserve(automaton.states.size());
  for (const auto& state : automaton.states) {
    std::vector<std::uint64_t>& kernel = out.kernels.emplace_back();
    kernel.reserve(state.kernel.size());
    for (const auto& [prod, dot] : state.kernel) {
      const std::vector<Symbol>& rhs = prods[prod].rhs;
      const bool reads = dot < rhs.size() && !is_terminal(rhs[dot]);
      kernel.push_back(KernelCost{
          .lhs = dot == 0 ? KernelCost::kAccept
                          : static_cast<std::uint16_t>(prods[prod].lhs),
          .symbol = reads ? static_cast<std::uint16_t>(index_of(rhs[dot]))
                          : KernelCost::kNone,
          .dot = static_cast<std::uint16_t>(dot),
          .tail = capped(rest_of(prod, dot + reads))}
                           .packed());
    }
  }
  for (const std::uint64_t n : yield) out.yields.push_back(capped(n));
  out.begins.resize(nnts);
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (const auto& rhs = prods[p].rhs;
        !rhs.empty() && !is_terminal(rhs[0]) && rest_of(p, 1) != kInf)
      out.begins[prods[p].lhs].emplace_back(index_of(rhs[0]), rest_of(p, 1));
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
