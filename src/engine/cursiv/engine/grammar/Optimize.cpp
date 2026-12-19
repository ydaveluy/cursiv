#include "cursiv/engine/grammar/Optimize.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "cursiv/engine/parser/Tables.hpp"

namespace cursiv::engine::gen {

namespace {

// Whether `q` carries nothing past its symbols, its scope and its entry.
bool bare(const Production& q) {
  return !q.tested() && !q.start && !q.implied &&
         q.prefixTurn == Production::PrefixTurn::none && q.rank == 0 &&
         q.scopes.empty() && q.takes.empty();
}

// A list read after its first item, `X N` with `N -> | N S X`, takes that
// item as its base, `N -> X | N S X`: no production of it reads nothing.
void seed_lists(Cfg& cfg) {
  const std::size_t nnts = cfg.nonterminals;
  const auto plain = [](const Production& q) {
    return q.entry == kNone && bare(q);
  };
  std::vector<bool> lists(nnts, false);
  for (std::uint32_t nt = 0; nt < nnts; ++nt) {
    const auto& rules = cfg.productionsOf[nt];
    if (rules.size() != 2) continue;
    const Production& base = cfg.productions[rules.front()];
    const Production& turn = cfg.productions[rules.back()];
    lists[nt] = base.rhs.empty() && turn.rhs.size() >= 2 &&
                turn.rhs[0] == nonterminal(nt) && plain(base) && plain(turn) &&
                base.region == turn.region &&
                std::ranges::count(turn.rhs, nonterminal(nt)) == 1;
  }
  const auto list = [&](Symbol s) {
    return !is_terminal(s) && lists[index_of(s)];
  };
  // Per list, the symbols every use reads before it as its turn ends, none
  // of them a list. A list without a use keeps its empty base.
  constexpr std::size_t kUnused = static_cast<std::size_t>(-1);
  std::vector<std::size_t> count(nnts, kUnused);
  for (const Production& user : cfg.productions)
    for (std::size_t at = 0; at < user.rhs.size(); ++at) {
      if (!list(user.rhs[at])) continue;
      const std::uint32_t nt = index_of(user.rhs[at]);
      if (at == 0 && user.lhs == nt) continue;
      const Production& turn = cfg.productions[cfg.productionsOf[nt].back()];
      std::size_t same = 0;
      if (user.region == turn.region && user.scopes.empty() &&
          user.takes.empty() &&
          user.prefixTurn == Production::PrefixTurn::none) {
        const std::size_t most = std::min({count[nt], turn.rhs.size() - 1, at});
        while (same < most &&
               user.rhs[at - 1 - same] ==
                   turn.rhs[turn.rhs.size() - 1 - same] &&
               !list(user.rhs[at - 1 - same]))
          ++same;
      }
      count[nt] = same;
    }
  std::ranges::replace(count, kUnused, std::size_t{0});
  for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
    Production& user = cfg.productions[p];
    if (lists[user.lhs] && p == cfg.productionsOf[user.lhs].front()) {
      const std::vector<Symbol>& turn =
          cfg.productions[cfg.productionsOf[user.lhs].back()].rhs;
      user.rhs.assign(turn.end() - static_cast<std::ptrdiff_t>(count[user.lhs]),
                      turn.end());
      continue;
    }
    std::size_t kept = 0;
    for (const Symbol s : user.rhs) {
      if (kept != 0 && list(s)) kept -= count[index_of(s)];
      user.rhs[kept++] = s;
    }
    user.rhs.resize(kept);
  }
}

// A nonterminal that only gives an entry to the one record of a left
// recursion, `W -> Y`, is read as `Y` where it is used, and the production
// that reads it gives the record that entry: no state reduces `W` for free.
void fold_wrappers(Cfg& cfg) {
  const std::size_t nnts = cfg.nonterminals;
  // Track which productions still need a child known to write one record.
  std::vector<std::uint32_t> waits(nnts, 0);
  std::vector<bool> recursive(nnts, false);
  std::vector<std::vector<std::uint32_t>> readers(nnts);
  for (const Production& q : cfg.productions) {
    if (!q.rhs.empty() && q.rhs[0] == nonterminal(q.lhs))
      recursive[q.lhs] = true;
    if (q.entry != kNone || (q.rhs.size() == 1 && is_terminal(q.rhs[0])))
      continue;
    ++waits[q.lhs];
    if (q.rhs.size() == 1) readers[index_of(q.rhs[0])].push_back(q.lhs);
  }
  // Whether a nonterminal always writes one record.
  std::vector<bool> single(nnts, false);
  std::vector<std::uint32_t> work;
  for (std::uint32_t nt = 0; nt < nnts; ++nt)
    if (waits[nt] == 0) work.push_back(nt);
  while (!work.empty()) {
    const std::uint32_t nt = work.back();
    work.pop_back();
    single[nt] = true;
    for (const std::uint32_t reader : readers[nt])
      if (--waits[reader] == 0) work.push_back(reader);
  }
  const auto folds = [&](std::uint32_t nt) {
    if (cfg.productionsOf[nt].size() != 1) return false;
    const Production& q = cfg.productions[cfg.productionsOf[nt].front()];
    if (q.rhs.size() != 1 || is_terminal(q.rhs[0]) || q.entry == kNone ||
        !bare(q))
      return false;
    const std::uint32_t read = index_of(q.rhs[0]);
    return read != nt && recursive[read] && single[read];
  };
  for (Production& user : cfg.productions) {
    auto taken = user.takes.size() - std::ranges::count(user.takes, kNone);
    for (std::size_t at = 0; at < user.rhs.size(); ++at) {
      if (is_terminal(user.rhs[at]) || !folds(index_of(user.rhs[at]))) continue;
      const Production& wrapper =
          cfg.productions[cfg.productionsOf[index_of(user.rhs[at])].front()];
      if (wrapper.region != user.region || user.scope_at(at) != user.region ||
          (at + 1 < user.rhs.size() && user.scope_at(at + 1) != user.region))
        continue;
      const auto outer = user.takes.empty() ? kNone : user.takes[at];
      if (outer == kNone && taken == kMostTakes) continue;
      user.rhs[at] = wrapper.rhs[0];
      if (user.takes.empty()) user.takes.assign(user.rhs.size(), kNone);
      user.takes[at] = cfg.fuse(wrapper.entry, outer);
      taken += outer == kNone;
    }
  }
}

}  // namespace

void optimize(Cfg& cfg) {
  seed_lists(cfg);
  fold_wrappers(cfg);
}

}  // namespace cursiv::engine::gen
