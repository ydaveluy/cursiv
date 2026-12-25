#include "cursiv/engine/parser/InsertOrder.hpp"

#include <algorithm>
#include <bit>
#include <functional>
#include <ranges>

namespace cursiv::engine::gen {

namespace {

constexpr std::uint64_t kUnread = ~std::uint64_t{0};
constexpr std::uint64_t kStays = std::uint64_t{1} << 32;
constexpr std::uint32_t kNoList = ~std::uint32_t{0};

}  // namespace

InsertOrder::InsertOrder(const Cfg& cfg, const LrAutomaton& automaton,
                         const Closers& needs)
    : _cfg(cfg),
      _lr(automaton),
      _needs(needs),
      _returnsOf(automaton.states.size(), kNoList),
      _read(cfg.terminals.size()) {
  const std::vector<Production>& prods = cfg.productions;
  for (const Production& p : prods) {
    for (const Symbol y : p.rhs)
      if (is_terminal(y)) _read.set(y);
    _nullFrom.push_back(p.nullableSuffix(_needs.nullable));
    _base.push_back(_base.back() + static_cast<std::uint32_t>(p.rhs.size()) +
                    1);
  }
  _preds.resize(automaton.states.size());
  for (std::uint32_t s = 0; s < automaton.states.size(); ++s) {
    for (const auto& [terminal, to] : automaton.states[s].shifts)
      _preds[to].push_back(s);
    for (const auto& [nt, to] : automaton.states[s].gotos)
      _preds[to].push_back(s);
  }
  rank_productions();
}

// Each production's place in a reading of the grammar from its start, a
// nonterminal opened where it is first met; a turn of a left recursion ranks
// before the rules that read what it grew.
void InsertOrder::rank_productions() {
  const std::vector<Production>& prods = _cfg.productions;
  _rank.assign(prods.size(), kUnread);
  std::vector<bool> opened(_cfg.nonterminals, false);
  std::vector<std::pair<std::uint32_t, std::size_t>> todo{{0, 0}};
  std::uint64_t count = 0;
  while (!todo.empty()) {
    auto [p, i] = todo.back();
    todo.pop_back();
    const Production& q = prods[p];
    if (i == 0) _rank[p] = count++;
    for (; i < q.rhs.size(); ++i) {
      const Symbol y = q.rhs[i];
      if (is_terminal(y) || opened[index_of(y)]) continue;
      opened[index_of(y)] = true;
      todo.emplace_back(p, i + 1);
      for (const std::uint32_t arm :
           std::views::reverse(_cfg.productionsOf[index_of(y)]))
        todo.emplace_back(arm, 0);
      break;
    }
  }
  for (std::uint32_t p = 0; p < prods.size(); ++p) {
    if (_rank[p] == kUnread) _rank[p] = count++;
    if (!_needs.turns[p]) _rank[p] |= kStays;
  }
}

std::uint32_t InsertOrder::list_of(std::vector<std::uint32_t> states) {
  sort_unique(states);
  const auto [at, fresh] = _listIds.try_emplace(
      std::move(states), static_cast<std::uint32_t>(_lists.size()));
  if (fresh) _lists.push_back({&at->first});
  return at->second;
}

const InsertOrder::Listed& InsertOrder::filled(std::uint32_t id) {
  if (!std::exchange(_lists[id].filled, true)) {
    Listed& list = _lists[id];
    for (const std::uint32_t s : *list.states) {
      for (const auto& item : _lr.states[s].kernel)
        list.items.emplace_back(item.production, item.dot);
      list.returns.push_back(returns(s));
    }
    sort_unique(list.items);
    sort_unique(list.returns);
  }
  return _lists[id];
}

// Read the items depth first, opening each nonterminal once and continuing
// past nullable symbols. A terminal a rule begun goes on with joins `_ahead`,
// one that begins a rule `out`.
void InsertOrder::read(const Bits& row, std::size_t want,
                       std::vector<std::uint16_t>& out) {
  while (!_todo.empty() && _ahead.size() + out.size() < want) {
    auto [p, j, begun] = _todo.back();
    _todo.pop_back();
    const Production& q = _cfg.productions[p];
    for (; j < q.rhs.size(); ++j) {
      const Symbol y = q.rhs[j];
      if (is_terminal(y)) {
        if (_met.first(y) && row.test(y))
          (begun ? _ahead : out).push_back(static_cast<std::uint16_t>(y));
        break;
      }
      const std::uint32_t b = index_of(y);
      if (_seen.first(b)) {
        if (_needs.nullable[b]) _todo.emplace_back(p, j + 1, begun);
        for (const std::uint32_t arm :
             std::views::reverse(_cfg.productionsOf[b]))
          _todo.emplace_back(arm, 0, false);
        break;
      }
      if (!_needs.nullable[b]) break;
    }
  }
}

// The list of states the rules of the kernel items of `state` that can end
// return to: the goto on the left side of each from the states under its
// frames, walked down once for all items by depth.
std::uint32_t InsertOrder::returns(std::uint32_t state) {
  if (_returnsOf[state] != kNoList) return _returnsOf[state];
  std::vector<std::pair<std::uint32_t, std::uint32_t>> asked;
  for (const auto& [prod, dot, frames] : _lr.states[state].kernel)
    if (dot >= _nullFrom[prod])
      asked.emplace_back(frames, _cfg.productions[prod].lhs);
  sort_unique(asked);
  std::vector<std::uint32_t> out, here{state}, next;
  std::uint32_t depth = 0;
  for (const auto& [frames, lhs] : asked) {
    for (; depth < frames; ++depth) {
      next.clear();
      _under.next();
      for (const std::uint32_t x : here)
        for (const std::uint32_t y : _preds[x])
          if (_under.first(y)) next.push_back(y);
      here.swap(next);
    }
    for (const std::uint32_t below : here) {
      if (const auto* to = find_key(_lr.states[below].gotos, lhs))
        out.push_back(*to);
    }
  }
  const std::uint32_t list = list_of(std::move(out));
  return _returnsOf[state] = list;
}

void InsertOrder::of(std::uint32_t state, const Bits& row,
                     std::vector<std::uint16_t>& out) {
  out.clear();
  _ahead.clear();
  std::size_t want = 0;
  for (std::size_t i = 0; i < row.words().size(); ++i)
    want += std::popcount(row.words()[i] & _read.words()[i]);
  _seen.next();
  _met.next();
  _walked.next();
  _level.assign(1, list_of({state}));
  _walked.first(_level[0]);
  while (!_level.empty() && _ahead.size() + out.size() < want) {
    _placed.next();
    _todo.clear();
    _next.clear();
    for (const std::uint32_t id : _level) {
      const Listed& list = filled(id);
      for (const auto& item : list.items)
        if (_placed.first(_base[item.first] + item.second))
          _todo.emplace_back(item.first, item.second, true);
      for (const std::uint32_t to : list.returns)
        if (_walked.first(to)) _next.push_back(to);
    }
    std::ranges::sort(_todo, std::greater{}, [&](const auto& item) {
      return std::pair{std::get<1>(item), _rank[std::get<0>(item)]};
    });
    read(row, want, out);
    _level.swap(_next);
  }
  out.insert(out.begin(), _ahead.rbegin(), _ahead.rend());
  std::ranges::stable_partition(
      out, [&](std::uint16_t y) { return !_cfg.terminals[y].word; });
}

}  // namespace cursiv::engine::gen
