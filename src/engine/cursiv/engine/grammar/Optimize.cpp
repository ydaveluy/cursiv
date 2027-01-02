#include "cursiv/engine/grammar/Optimize.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/Worklist.hpp"

namespace cursiv::engine::gen {

namespace {

// Whether `q` carries nothing past its symbols, its scope and its entry.
bool bare(const Production& q) {
  return !q.tested() && !q.start && !q.implied &&
         q.prefixTurn == Production::PrefixTurn::none && q.rank == 0 &&
         q.scopes.empty() && q.takes.empty();
}

// Productions of a nonterminal that read and write alike become one, reduced
// where either was. Those of a nonterminal it reads alone count among its own,
// and replace that one where one of them changes.
void merge_alike(Cfg& cfg) {
  // An infix node, a turn over a prefix and a left recursion keep a place of
  // their own.
  std::vector<bool> fixed(cfg.nonterminals, false);
  for (const Production& q : cfg.productions)
    if (q.prefixTurn != Production::PrefixTurn::none ||
        (!q.rhs.empty() && q.rhs[0] == nonterminal(q.lhs)))
      fixed[q.lhs] = true;
  for (const Infix& table : cfg.infixes)
    for (const Infix::Level& level : table.levels)
      fixed[cfg.productions[level.node].lhs] = true;
  const auto alike = [](const Production& q) {
    return std::tie(q.rhs, q.entry, q.takes, q.region, q.scopes, q.start,
                    q.implied);
  };
  // A production as the nonterminal under way offers it: through the way `by`,
  // itself one of what its production `top` offers.
  struct Way {
    const Production* read;
    std::vector<Test> tests;
    std::uint32_t by, top;
    bool opened = false, gone = false;
  };
  std::vector<Way> ways;
  std::map<decltype(alike(cfg.productions[0])), std::uint32_t> known;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> todo;
  const auto offer = [&](std::uint32_t nt, std::uint32_t by) {
    const auto from = static_cast<std::ptrdiff_t>(todo.size());
    for (const std::uint32_t p : cfg.productionsOf[nt])
      todo.emplace_back(p, by);
    std::stable_sort(
        todo.begin() + from, todo.end(), [&](const auto& a, const auto& b) {
          return cfg.productions[a.first].rank < cfg.productions[b.first].rank;
        });
    std::reverse(todo.begin() + from, todo.end());
  };
  const auto open = [&](std::uint32_t by) {
    for (; by != kNone && !ways[by].opened; by = ways[by].by)
      ways[by].opened = true;
  };
  // Per nonterminal, its productions where they change.
  std::vector<std::vector<Production>> made(cfg.nonterminals);
  for (std::uint32_t nt = 0; nt < cfg.nonterminals; ++nt) {
    if (fixed[nt] || cfg.productionsOf[nt].size() < 2) continue;
    ways.clear();
    known.clear();
    bool changes = false;
    // The way tried right before the next one.
    std::uint32_t last = kNone;
    offer(nt, kNone);
    while (!todo.empty()) {
      const auto [p, by] = todo.back();
      todo.pop_back();
      const Production& q = cfg.productions[p];
      const auto at = static_cast<std::uint32_t>(ways.size());
      ways.push_back({&q, q.tests, by, by == kNone ? at : ways[by].top});
      const auto [same, fresh] = known.try_emplace(alike(q), at);
      if (fresh) {
        const auto reads = [&](std::uint32_t read) {
          return read != nt && !fixed[read] &&
                 std::ranges::all_of(
                     cfg.productionsOf[read], [&](std::uint32_t of) {
                       return cfg.productions[of].region == q.region;
                     });
        };
        if (q.mute() && q.rhs.size() == 1 && !is_terminal(q.rhs[0]) &&
            q.scopes.empty() && reads(index_of(q.rhs[0])))
          offer(index_of(q.rhs[0]), at);
        else
          last = at;
        continue;
      }
      Way& way = ways[at];
      Way& first = ways[same->second];
      const bool apart = way.top != first.top;
      const auto adds = [&](const Test& test) {
        return std::ranges::find(first.tests, test) == first.tests.end();
      };
      // The one with an end test reads the trivia before the end, the other
      // does not.
      if (first.tests.empty() != way.tests.empty() &&
          (cfg.settlesEnd(first.tests) || cfg.settlesEnd(way.tests))) {
        last = at;
        continue;
      }
      if (!first.tests.empty() &&
          (way.tests.empty() || std::ranges::any_of(way.tests, adds))) {
        // Nothing may come between the two in an election.
        if (!apart || same->second != last) {
          last = at;
          continue;
        }
        if (way.tests.empty())
          first.tests.clear();
        else
          std::ranges::copy_if(way.tests, std::back_inserter(first.tests),
                               adds);
        open(first.by);
      }
      way.gone = true;
      if (!apart) continue;
      changes = true;
      open(by);
    }
    if (!changes) continue;
    for (Way& way : ways) {
      if (way.gone || way.opened || (way.by != kNone && !ways[way.by].opened))
        continue;
      Production& q = made[nt].emplace_back(*way.read);
      q.lhs = nt;
      q.tests = std::move(way.tests);
      q.rank = static_cast<std::uint32_t>(made[nt].size() - 1);
    }
  }
  std::vector<Production> productions;
  std::vector<std::uint32_t> now(cfg.productions.size());
  for (std::uint32_t p = 0; p < now.size(); ++p) {
    now[p] = static_cast<std::uint32_t>(productions.size());
    std::vector<Production>& list = made[cfg.productions[p].lhs];
    if (list.empty())
      productions.push_back(std::move(cfg.productions[p]));
    else if (p == cfg.productionsOf[cfg.productions[p].lhs].front())
      std::ranges::move(list, std::back_inserter(productions));
  }
  cfg.productions = std::move(productions);
  cfg.index_productions();
  for (std::uint32_t& p : cfg.conditions) p = now[p];
  for (Production& q : cfg.productions)
    if (q.copyOf != kNone) q.copyOf = now[q.copyOf];
  for (Infix& table : cfg.infixes)
    for (Infix::Level& level : table.levels) {
      level.node = now[level.node];
      for (auto& past : level.past) past.second = now[past.second];
    }
}

// One test of a production has to hold: those that each ask for one of some
// tokens become a single one, at the place of the first.
void join_tokens(Cfg& cfg) {
  for (Production& q : cfg.productions) {
    Test* first = nullptr;
    std::erase_if(q.tests, [&](Test& test) {
      if (test.unless || test.condition != 0 || test.gap != Test::Gap::any)
        return false;
      if (first == nullptr) {
        first = &test;
        return false;
      }
      first->ahead.insert(first->ahead.end(), test.ahead.begin(),
                          test.ahead.end());
      return true;
    });
    if (first != nullptr) sort_unique(first->ahead);
  }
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
    for (std::size_t at = 0; at < user.rhs.size(); ++at) {
      if (is_terminal(user.rhs[at]) || !folds(index_of(user.rhs[at]))) continue;
      const Production& wrapper =
          cfg.productions[cfg.productionsOf[index_of(user.rhs[at])].front()];
      if (wrapper.region != user.region || user.scope_at(at) != user.region ||
          (at + 1 < user.rhs.size() && user.scope_at(at + 1) != user.region))
        continue;
      const auto outer = user.takes.empty() ? kNone : user.takes[at];
      user.rhs[at] = wrapper.rhs[0];
      if (user.takes.empty()) user.takes.assign(user.rhs.size(), kNone);
      user.takes[at] = cfg.fuse(wrapper.entry, outer);
    }
  }
}

// A nonterminal read only as the end of conditions ends them itself: each
// holds as one of its productions is read.
void end_conditions(Cfg& cfg) {
  std::vector<std::size_t> uses(cfg.nonterminals, 0);
  for (const Production& q : cfg.productions)
    for (const Symbol s : q.rhs)
      if (!is_terminal(s)) ++uses[index_of(s)];
  std::vector<std::uint32_t> ends = cfg.conditions;
  while (!ends.empty()) {
    const Production& q = cfg.productions[ends.back()];
    ends.pop_back();
    if (q.rhs.empty() || is_terminal(q.rhs.back()) ||
        --uses[index_of(q.rhs.back())] != 0)
      continue;
    for (const std::uint32_t p : cfg.productionsOf[index_of(q.rhs.back())])
      if (Production& last = cfg.productions[p];
          !last.tested() && !last.implied) {
        last.start = true;
        ends.push_back(p);
      }
  }
}

}  // namespace

void optimize(Cfg& cfg) {
  merge_alike(cfg);
  join_tokens(cfg);
  seed_lists(cfg);
  fold_wrappers(cfg);
  end_conditions(cfg);
}

void order_terminals(Cfg& cfg, const std::vector<std::size_t>& uses) {
  const std::size_t nterms = cfg.terminals.size();
  // The end of input stays first.
  std::vector<std::uint16_t> order(nterms), now(nterms);
  std::iota(order.begin(), order.end(), std::uint16_t{0});
  std::stable_sort(order.begin() + 1, order.end(),
                   [&](auto a, auto b) { return uses[a] > uses[b]; });
  std::vector<Terminal> terminals;
  for (const std::uint16_t t : order) {
    now[t] = static_cast<std::uint16_t>(terminals.size());
    terminals.push_back(std::move(cfg.terminals[t]));
  }
  cfg.terminals = std::move(terminals);
  const auto renumber = [&](std::uint16_t& t) { t = now[t]; };
  const auto renumber_all = [&](std::vector<std::uint16_t>& list) {
    std::ranges::for_each(list, renumber);
    std::ranges::sort(list);
  };
  for (Terminal& t : cfg.terminals) renumber(t.twin);
  for (Production& p : cfg.productions) {
    for (Symbol& s : p.rhs)
      if (is_terminal(s)) s = now[s];
    for (Test& test : p.tests) renumber_all(test.ahead);
  }
  for (Region& region : cfg.regions)
    for (auto* list : {&region.ignored, &region.hidden}) renumber_all(*list);
  for (Infix& table : cfg.infixes)
    for (Infix::Level& level : table.levels) {
      for (auto& past : level.past) renumber(past.first);
      std::ranges::sort(level.past);
    }
  for (auto* t : {&cfg.indent, &cfg.dedent, &cfg.newline}) renumber(*t);
}

}  // namespace cursiv::engine::gen
