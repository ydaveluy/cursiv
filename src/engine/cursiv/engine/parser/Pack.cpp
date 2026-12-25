#include "cursiv/engine/parser/Pack.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "cursiv/engine/grammar/StatePartition.hpp"
#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/engine/parser/Closers.hpp"
#include "cursiv/engine/parser/InsertOrder.hpp"

namespace cursiv::engine::gen {

namespace {

// The sets of bytes the lexer runs over, each written once.
using RunSets = Interned<std::vector<ByteSet>>;

// Each state's run: the bytes that keep an automaton where it is, as one
// more than their set of `runs`.
std::vector<std::uint8_t> runs_of(const auto& dfa, RunSets& runs,
                                  auto canSkip) {
  if (dfa.nclasses == 0) return {};
  const std::size_t n = dfa.next.size() / dfa.nclasses;
  std::vector<ByteSet> classBytes(dfa.nclasses);
  for (unsigned b = 0; b < 256; ++b) classBytes[dfa.classOf[b]].add(b);
  // Only unconditional ends at the current byte can be skipped inside a run.
  std::vector<bool> skippable;
  for (const auto& ends : dfa.acceptSets)
    skippable.push_back(std::ranges::all_of(ends, [&](const LexAccept& a) {
      return a.guard == LexTest::none && a.back == 0 && canSkip(a);
    }));
  std::vector<std::uint8_t> out(n, 0);
  for (std::size_t s = 1; s < n; ++s) {
    if (!skippable[dfa.acceptSet[s]]) continue;
    ByteSet self;
    for (unsigned c = 0; c < dfa.nclasses; ++c)
      if (dfa.next[s * dfa.nclasses + c] == s) self |= classBytes[c];
    if (!self.any()) continue;
    if (const auto run = runs.at({self}); run < 255)
      out[s] = static_cast<std::uint8_t>(run + 1);
  }
  return out;
}

// Refuses a nonterminal that derives itself with only symbols beside it that
// can read nothing: that cycle reads no input.
void refuse_empty_cycles(const Cfg& cfg, const std::vector<bool>& nullable) {
  const std::size_t nnts = cfg.nonterminals;
  std::vector<std::vector<std::uint32_t>> parents(nnts);
  std::vector<std::uint32_t> waits(nnts, 0);
  for (const Production& q : cfg.productions) {
    const auto solid = std::ranges::count_if(q.rhs, [&](Symbol s) {
      return is_terminal(s) || !nullable[index_of(s)];
    });
    for (const Symbol s : q.rhs) {
      if (is_terminal(s) || solid > !nullable[index_of(s)]) continue;
      parents[index_of(s)].push_back(q.lhs);
      ++waits[q.lhs];
    }
  }
  std::vector<std::uint32_t> work;
  for (std::uint32_t nt = 0; nt < nnts; ++nt)
    if (waits[nt] == 0) work.push_back(nt);
  std::size_t done = 0;
  for (; !work.empty(); ++done) {
    const std::uint32_t nt = work.back();
    work.pop_back();
    for (const std::uint32_t parent : parents[nt])
      if (--waits[parent] == 0) work.push_back(parent);
  }
  if (done != nnts) throw Refused("a cycle of rules reads no input");
}

void remember_fusion(Cfg& cfg, Packed::Fusions& table, std::uint32_t outer,
                     std::uint32_t inner) {
  const auto [it, fresh] = table.try_emplace({outer, inner});
  if (fresh) it->second = cfg.fuse(inner, outer);
}

// What the records a production closes over can be: the entries of a lone
// record it takes over, and whether it can close over nothing or over several.
std::vector<std::set<std::uint32_t>> record_shapes(Cfg& cfg, Packed& out) {
  const std::size_t nnts = cfg.nonterminals;
  const std::size_t nprods = cfg.productions.size();
  const auto users = cfg.productionUsers();
  std::vector<std::uint32_t> loud(nprods), writers(nprods);
  for (std::uint32_t p = 0; p < nprods; ++p) {
    const auto& rhs = cfg.productions[p].rhs;
    loud[p] = static_cast<std::uint32_t>(rhs.size());
    for (const Symbol s : rhs) writers[p] += is_terminal(s);
  }

  // Counts saturate at two. A production can yield nothing once every child
  // can be silent; an entry always yields one record to its caller.
  struct Change {
    std::uint32_t nt;
    std::uint8_t more;
    bool silent;
  };
  std::vector<Change> changes;
  std::vector<bool> silent(nnts, false);
  std::vector<std::uint8_t> most(nnts);
  const auto update = [&](std::uint32_t p) {
    const Production& q = cfg.productions[p];
    const auto count = q.entry == kNone ? std::min(writers[p], 2u) : 1u;
    const bool hush = q.entry == kNone && loud[p] == 0 && !silent[q.lhs];
    const auto more = static_cast<std::uint8_t>(
        count > most[q.lhs] ? count - most[q.lhs] : 0);
    if (!hush && more == 0) return;
    changes.push_back({q.lhs, more, hush});
    most[q.lhs] += more;
    if (hush) silent[q.lhs] = true;
  };
  for (std::uint32_t p = 0; p < nprods; ++p) update(p);
  while (!changes.empty()) {
    const Change change = changes.back();
    changes.pop_back();
    for (const auto p : users[change.nt]) {
      loud[p] -= change.silent;
      writers[p] += change.more;
      update(p);
    }
  }
  // A child is lone where its siblings can all write nothing: the only loud
  // one, or any child where there is none.
  const auto may_be_lone = [&](std::uint32_t p, Symbol s) {
    return loud[p] == 0 ||
           (loud[p] == 1 && (is_terminal(s) || !silent[index_of(s)]));
  };
  // A nonterminal is worked out once those its record can take over are.
  std::vector<std::uint32_t> waits(nnts, 0);
  for (std::uint32_t nt = 0; nt < nnts; ++nt)
    for (const std::uint32_t p : users[nt])
      if (may_be_lone(p, nonterminal(nt))) ++waits[cfg.productions[p].lhs];
  std::vector<std::uint32_t> work;
  for (std::uint32_t nt = 0; nt < nnts; ++nt)
    if (waits[nt] == 0) work.push_back(nt);
  // Per nonterminal, the entries its record carries where it is one record.
  std::vector<std::set<std::uint32_t>> records(nnts), childrenOf(nprods);
  out.shapes.resize(nprods);
  while (!work.empty()) {
    const std::uint32_t nt = work.back();
    work.pop_back();
    for (const std::uint32_t p : cfg.productionsOf[nt]) {
      const Production& prod = cfg.productions[p];
      std::set<std::uint32_t>& children = childrenOf[p];
      for (std::size_t at = 0; at < prod.rhs.size(); ++at) {
        const Symbol s = prod.rhs[at];
        if (!may_be_lone(p, s)) continue;
        // A record the production gives an entry to carries the two.
        const std::uint32_t take = prod.takes.empty() ? kNone : prod.takes[at];
        if (is_terminal(s)) {
          children.insert(cfg.terminals[s].entry);
          continue;
        }
        for (const std::uint32_t child : records[index_of(s)])
          children.insert(cfg.fuse(child, take));
      }
      out.shapes[p] = (loud[p] == 0 ? kRecordEmpty : 0u) |
                      (children.empty() ? 0u : kRecordLone) |
                      (writers[p] >= 2 ? kRecordSeveral : 0u);
      if (prod.entry == kNone) {
        records[nt].insert(children.begin(), children.end());
        continue;
      }
      // Its own entry stands alone only over nothing or over several.
      if ((out.shapes[p] & (kRecordEmpty | kRecordSeveral)) != 0)
        records[nt].insert(prod.entry);
      for (const std::uint32_t child : children)
        records[nt].insert(cfg.fuse(child, prod.entry));
    }
    for (const std::uint32_t p : users[nt])
      if (may_be_lone(p, nonterminal(nt)) &&
          --waits[cfg.productions[p].lhs] == 0)
        work.push_back(cfg.productions[p].lhs);
  }
  // A copy of an infix node writes what its node does.
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (const std::uint32_t node = cfg.productions[p].copyOf; node != kNone) {
      out.shapes[p] = out.shapes[node];
      childrenOf[p] = childrenOf[node];
    }
  // What the one record of a symbol becomes under the entry its production
  // gives it.
  for (const Production& prod : cfg.productions)
    for (std::size_t at = 0; at < prod.takes.size(); ++at) {
      const std::uint32_t take = prod.takes[at];
      if (take == kNone) continue;
      for (const std::uint32_t child : records[index_of(prod.rhs[at])])
        remember_fusion(cfg, out.fused, take, child);
    }
  return childrenOf;
}

// The grammar's word class.
cursiv::detail::ClassRanges word_of(const GrammarImage& image) {
  return class_of(image.bound.props, image.bound.complement,
                  image.bound.scalars);
}

// The word class, for a keyword's guard: its scalars past ASCII and, per byte,
// 0 where no word goes on with it, 1 where one does, 2 where the scalar it
// leads is to be read.
void word_class(const cursiv::detail::ClassRanges& word, Packed& out) {
  for (const unicode::Range r : word.r)
    if (r.hi >= 0x80)
      out.wordRanges.push_back({std::max<char32_t>(r.lo, 0x80), r.hi});
  out.wordInvalid = word.holdsInvalid;
  const bool wide = word.holdsInvalid || !out.wordRanges.empty();
  for (unsigned b = 0; b < 256; ++b)
    out.wordBytes[b] =
        b < 0x80 ? (unicode::within(word.r.data(), word.r.size(), b) ? 1 : 0)
        : b >= 0xC2 && b <= 0xF4 ? (wide ? 2 : 0)
                                 : (word.holdsInvalid ? 1 : 0);
}

// Per production, how it stands among those that read one text. A left
// recursion, prefix turns on it included, reads as its fold: its bases, its
// turns from the inner loop out, then the prefix turns that leave it.
std::vector<std::uint32_t> election_order(const Cfg& cfg,
                                          const std::vector<bool>& turns) {
  const std::size_t nnts = cfg.nonterminals;
  const std::size_t nprods = cfg.productions.size();
  // Each nonterminal's productions, the lowest rank first.
  std::vector<std::vector<std::uint32_t>> of = cfg.productionsOf;
  for (std::vector<std::uint32_t>& list : of)
    std::ranges::stable_sort(
        list, {}, [&](std::uint32_t p) { return cfg.productions[p].rank; });
  std::vector<bool> loop(nnts, false), outside(nnts, false), seen(nnts, false),
      nested(nnts, false);
  for (std::uint32_t p = 0; p < nprods; ++p) {
    const Production& q = cfg.productions[p];
    if (turns[p]) {
      loop[q.lhs] = true;
      if (q.rhs.size() > 1 && !is_terminal(q.rhs[1]))
        nested[index_of(q.rhs[0])] = true;
    }
    for (std::size_t i = turns[p] ? 1 : 0; i < q.rhs.size(); ++i)
      if (!is_terminal(q.rhs[i])) outside[index_of(q.rhs[i])] = true;
  }
  std::vector<std::uint32_t> order(nprods, 0);
  for (std::uint32_t p = 0; p < nprods; ++p) {
    const auto turn = cfg.productions[p].prefixTurn;
    const bool led = turn != Production::PrefixTurn::none;
    const auto rank = cfg.productions[p].rank + (led ? nprods : 0);
    order[p] = static_cast<std::uint32_t>(rank) << 4 |
               (turn == Production::PrefixTurn::reads ? 4u : 0u) |
               (led ? 9u : 0u);
  }
  std::uint32_t bases = 0, turned = 0;
  std::vector<std::pair<std::uint32_t, std::size_t>> walk;
  const auto visit = [&](std::uint32_t root) {
    seen[root] = true;
    walk.assign(1, {root, 0});
    while (!walk.empty()) {
      const auto [nt, i] = walk.back();
      if (i == of[nt].size()) {
        walk.pop_back();
        continue;
      }
      const std::uint32_t p = of[nt][i];
      // The turns that go on with a left operand come before one that takes it.
      if (const std::uint32_t lead =
              turns[p] ? index_of(cfg.productions[p].rhs[0]) : nt;
          !seen[lead]) {
        seen[lead] = true;
        walk.emplace_back(lead, 0);
        continue;
      }
      ++walk.back().second;
      if (cfg.productions[p].prefixTurn == Production::PrefixTurn::none ||
          turns[p])
        order[p] =
            (turns[p] ? turned++ : bases++) << 4 | 2u | (turns[p] ? 1u : 0u);
    }
  };
  for (const bool called : {true, false})
    for (std::uint32_t nt = 0; nt < nnts; ++nt)
      if (loop[nt] && !seen[nt] && outside[nt] == called) visit(nt);
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (nested[cfg.productions[p].lhs]) order[p] |= 8u;
  // A copy of an infix node stands where its node does.
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (const std::uint32_t node = cfg.productions[p].copyOf; node != kNone)
      order[p] = order[node];
  return order;
}

struct MixedScopes : Refused {
  Bits scopes;

  MixedScopes(const Bits& scopes, const std::string& message)
      : Refused(message), scopes(scopes) {}
};

// A lexer's scopes contribute their trivia. A shared shift needs one policy.
Bits trivia_of(const Cfg& cfg, const Bits& scopes,
               std::uint16_t shift = kNoToken) {
  Bits passed(cfg.terminals.size());
  const Region* first = nullptr;
  scopes.each([&](std::size_t r) {
    const Region& region = cfg.regions[r];
    if (shift != kNoToken && first && region.trivia() != first->trivia())
      throw MixedScopes(scopes, "the trivia before " +
                                    cfg.terminals[shift].name +
                                    " could follow either setting");
    first = &region;
    for (const auto t : region.ignored) passed.set(t);
    for (const auto t : region.hidden) passed.set(t);
  });
  return passed;
}

// Refuses a text read as trivia of one scope and as a token of another where
// the first scope governs a token of the state other than the text's own;
// elsewhere a token of the text wins, as over any trivia.
void refuse_either_way(const Cfg& cfg,
                       const std::vector<std::vector<std::uint16_t>>& shared,
                       const LrState& from, const PackedState& state) {
  const auto root = [&](std::uint16_t t) {
    return cfg.terminals[t].twin != 0 ? cfg.terminals[t].twin : t;
  };
  // Per spelling, the scopes its actions are governed by, and those every
  // action of another of its terminals is.
  struct Use {
    std::uint16_t first;
    Bits governed, common;
    bool other = false;
  };
  std::map<std::uint16_t, Use> uses;
  std::vector<std::pair<std::uint16_t, std::size_t>> passed;
  from.scopes.each([&](std::size_t r) {
    for (const auto t : shared[r]) {
      uses.try_emplace(root(t),
                       Use{t, Bits(shared.size()), Bits(shared.size())});
      passed.emplace_back(t, r);
    }
  });
  if (passed.empty()) return;
  const auto governs = [&](const auto& list, auto key) -> const Bits& {
    const auto* scopes = find_key(list, key);
    return scopes ? *scopes : from.scopes;
  };
  Bits governed(shared.size()), several(shared.size()), less;
  for (const PackedAction& a : state.actions) {
    const Bits& scopes = a.kind == PackedAction::Kind::shift
                             ? governs(from.governs, a.terminal)
                             : governs(from.behind, a.value);
    const auto at = uses.find(root(a.terminal));
    if (at == uses.end()) {
      governed.merge(scopes);
      continue;
    }
    Use& use = at->second;
    use.governed.merge(scopes);
    if (a.terminal == use.first) continue;
    if (std::exchange(use.other, true))
      use.common &= scopes;
    else
      use.common.merge(scopes);
  }
  // A scope governs another spelling if it governs several or only a different
  // one.
  for (const auto& [t, use] : uses) {
    less = governed;
    less &= use.governed;
    several.merge(less);
    governed.merge(use.governed);
  }
  for (const auto& [t, r] : passed) {
    const Use& use = uses.at(root(t));
    const bool outside = use.other && !use.common.test(r);
    if (t != use.first ||
        (outside &&
         (several.test(r) || (governed.test(r) && !use.governed.test(r)))))
      throw MixedScopes(from.scopes, cfg.terminals[root(t)].name +
                                         " is read both inside a trivia scope "
                                         "and outside it, as a token and "
                                         "as "
                                         "trivia or kept and dropped: the "
                                         "trivia before a token could follow "
                                         "either setting");
  }
}

// Transitions through the states that only reduce a unit production, and
// hold no bar, are taken in one step: the entry such a production closes is
// composed into the transition.
std::vector<bool> reached_states(Cfg& cfg, const LrAutomaton& automaton,
                                 Packed& out, std::vector<Bits>& gaps) {
  const std::size_t nnts = cfg.nonterminals;
  const std::size_t nstates = automaton.states.size();
  std::vector<std::uint32_t> unit(nstates, kNone);
  for (std::size_t s = 0; s < nstates; ++s) {
    const LrState& state = automaton.states[s];
    if (!state.gotos.empty() || !state.shifts.empty() ||
        state.reduces.size() != 1 || state.barred)
      continue;
    const std::uint32_t prod = state.reduces.front().first;
    if (prod != 0 && cfg.productions[prod].rhs.size() == 1 &&
        state.height(cfg, prod) == 1 && !cfg.productions[prod].tested() &&
        !cfg.productions[prod].start && cfg.productions[prod].takes.empty())
      unit[s] = prod;
  }
  struct Hop {
    std::uint32_t target;
    std::uint32_t entry;
    std::uint32_t hops;
  };
  // A goto followed by several unit reductions shares its target and outer
  // chain.
  struct Suffix {
    std::uint32_t target = kNone, chain = 0;
  };
  std::vector<std::vector<Suffix>> suffixes(nstates);
  std::vector<std::pair<std::uint32_t, Suffix*>> taken;
  std::vector<std::uint32_t> first(cfg.productions.size()), stamped{0};
  std::unordered_map<std::uint64_t, std::uint32_t> alternatives;
  const auto hop = [&](std::uint32_t from, std::uint32_t to,
                       std::uint32_t entry) {
    if (unit[to] == kNone) return Hop{to, entry, 0};
    std::uint32_t chain = 0;
    taken.clear();
    const auto& gotos = automaton.states[from].gotos;
    auto& row = suffixes[from];
    while (unit[to] != kNone) {
      const auto p = unit[to], nt = cfg.productions[p].lhs;
      const auto next = std::ranges::lower_bound(
          gotos, nt, {}, [](const auto& g) { return g.first; });
      to = next->second;
      Suffix* tail = nullptr;
      if (unit[to] != kNone) {
        if (row.empty()) row.resize(gotos.size());
        tail = &row[static_cast<std::size_t>(next - gotos.begin())];
      }
      taken.emplace_back(p, tail);
      if (tail && tail->target != kNone) {
        to = tail->target;
        chain = tail->chain;
        break;
      }
    }
    for (const auto& [p, tail] : std::views::reverse(taken)) {
      if (tail) *tail = {to, chain};
      auto& id = !first[p] || out.hops[first[p]].outer == chain
                     ? first[p]
                     : alternatives[std::uint64_t{chain} << 32 | p];
      if (!id) {
        id = static_cast<std::uint32_t>(out.hops.size());
        out.hops.push_back({chain, p});
        stamped.push_back(cfg.productions[p].entry == kNone ? stamped[chain]
                                                            : id);
      }
      chain = id;
    }
    for (auto at = stamped[chain]; at; at = stamped[out.hops[at].outer])
      entry = cfg.fuse(entry, cfg.productions[out.hops[at].production].entry);
    return Hop{to, entry, chain};
  };

  // The states reached and what each does, numbered as the automaton has
  // them. A goto is followed once a reached state reduces a production of
  // its nonterminal: no other is ever taken.
  std::vector<PackedState> states(nstates);
  const bool scoped = cfg.regions.size() > 1;
  std::vector<std::vector<std::uint16_t>> shared;
  // Per state, the trivia a lexer may have passed before the token it acts on:
  // its own, and where a goto reaches it, those of the states that reduce the
  // nonterminal. `gapOf` numbers the trivia sets a shift's gap is read with.
  std::vector<Bits> passed;
  std::map<Bits, std::uint16_t> gapOf;
  if (scoped) {
    // Only terminals with twins can be read under different trivia roles.
    Bits roots(cfg.terminals.size());
    for (const Terminal& t : cfg.terminals)
      if (t.twin != 0) roots.set(t.twin);
    if (roots.any()) {
      shared.resize(cfg.regions.size());
      for (std::size_t r = 0; r < shared.size(); ++r)
        for (const auto* list :
             {&cfg.regions[r].ignored, &cfg.regions[r].hidden})
          for (const auto t : *list)
            if (cfg.terminals[t].twin != 0 || roots.test(t))
              shared[r].push_back(t);
    }
    std::vector<std::vector<std::uint32_t>> targets(nnts);
    std::vector<Bits> scopes(nstates),
        reducedUnder(nnts, Bits(cfg.regions.size()));
    Bits added;
    std::vector<std::uint32_t> todo;
    for (std::uint32_t s = 0; s < nstates; ++s) {
      const LrState& state = automaton.states[s];
      for (const auto& [nt, to] : state.gotos) targets[nt].push_back(to);
      scopes[s] = state.scopes;
      if (scopes[s].any() && !state.reduces.empty()) todo.push_back(s);
    }
    while (!todo.empty()) {
      const auto s = todo.back();
      todo.pop_back();
      for (const auto& [prod, la] : automaton.states[s].reduces) {
        const auto nt = cfg.productions[prod].lhs;
        added = scopes[s];
        if (!added.remove(reducedUnder[nt]).any()) continue;
        reducedUnder[nt].merge(added);
        for (const auto to : targets[nt])
          if (scopes[to].merge(added) && !automaton.states[to].reduces.empty())
            todo.push_back(to);
      }
    }
    for (const Bits& mask : scopes) passed.push_back(trivia_of(cfg, mask));
  }
  Closers needs = closers(cfg, automaton);
  refuse_empty_cycles(cfg, needs.nullable);
  out.yields = std::move(needs.yields);
  for (std::size_t s = 0; s < nstates; ++s) {
    states[s].kernel = std::move(needs.kernels[s]);
    for (const auto& [terminal, target] : automaton.states[s].shifts)
      states[target].symbol = terminal;
    for (const auto& [nt, target] : automaton.states[s].gotos)
      states[target].symbol = nonterminal(nt);
  }
  InsertOrder order(cfg, automaton, needs);
  Bits acted(cfg.terminals.size());
  std::vector<std::uint16_t> inserts, terminals;
  out.gotos.resize(nnts);
  std::vector<bool> reached(nstates, false);
  std::vector<bool> reduced(cfg.productions.size(), false);
  std::vector<bool> closed(nnts, false);
  {
    // Per nonterminal no production of which is reduced yet, the gotos over
    // it: the state below and the automaton's target.
    std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> waiting(
        nnts);
    std::vector<std::uint32_t> work{0};
    reached[0] = true;
    for (const std::uint32_t reads : automaton.conditions) {
      if (!reached[reads]) work.push_back(reads);
      reached[reads] = true;
    }
    const auto visit = [&](std::uint32_t to) {
      if (reached[to]) return;
      reached[to] = true;
      work.push_back(to);
    };
    const auto follow = [&](std::uint32_t nt, std::uint32_t below,
                            std::uint32_t to) {
      const Hop site = hop(below, to, kNone);
      visit(site.target);
      out.gotos[nt].push_back({below, site.target, site.entry, site.hops});
    };
    Bits testScope(cfg.regions.size());
    while (!work.empty()) {
      const std::uint32_t s = work.back();
      work.pop_back();
      const LrState& from = automaton.states[s];
      PackedState& state = states[s];
      state.named = from.named;
      state.follow = from.follow;
      state.doubted = from.doubted;
      state.settled = from.settled;
      state.through = from.through;
      state.scopes = from.scopes;
      // A token or the end of the text read under scopes that pass less than
      // some lexer does stands after their trivia alone: its gap is read again
      // with that trivia and with a token it may spell.
      const auto own_of = [&](const Bits* governed,
                              std::uint16_t shift) -> std::optional<Bits> {
        if (!scoped || !governed) return std::nullopt;
        Bits own = trivia_of(cfg, *governed, shift);
        if (Bits more = passed[s]; !more.remove(own).any()) return std::nullopt;
        return own;
      };
      const auto gap_of = [&](std::optional<Bits> own, std::uint16_t terminal) {
        if (!own) return kAnyGap;
        if (!own->any()) return kNoGap;
        if (terminal != kEndOfInput) own->set(terminal);
        return gapOf
            .try_emplace(std::move(*own),
                         static_cast<std::uint16_t>(gapOf.size()))
            .first->second;
      };
      for (const auto& [terminal, to] : from.shifts) {
        const Hop site = hop(s, to, cfg.terminals[terminal].entry);
        visit(site.target);
        const std::uint16_t gap = gap_of(
            own_of(find_key(from.governs, terminal), terminal), terminal);
        state.actions.push_back({terminal, PackedAction::Kind::shift,
                                 site.target, site.entry, site.hops, gap});
      }
      for (const auto& [prod, la] : from.reduces) {
        const PackedAction::Kind kind = prod == 0 || cfg.productions[prod].start
                                            ? PackedAction::Kind::accept
                                            : PackedAction::Kind::reduce;
        // The end of the text is accepted under the scopes behind the start,
        // and a reduction's tests read it under the reduction's own scope.
        const Bits* under = prod == 0 ? find_key(from.behind, prod) : nullptr;
        if (kind == PackedAction::Kind::reduce &&
            cfg.productions[prod].tested()) {
          testScope.clear();
          testScope.set(cfg.productions[prod].region);
          under = &testScope;
        }
        const std::uint16_t gap =
            la.test(kEndOfInput)
                ? gap_of(own_of(under, kEndOfInput), kEndOfInput)
                : kAnyGap;
        const std::uint32_t frames = from.height(cfg, prod);
        la.each([&](std::size_t t) {
          state.actions.push_back({static_cast<std::uint16_t>(t), kind, prod,
                                   kNone, 0, t == kEndOfInput ? gap : kAnyGap,
                                   0, frames});
        });
        reduced[prod] = true;
        const std::uint32_t nt = cfg.productions[prod].lhs;
        if (prod == 0 || cfg.productions[prod].start || closed[nt]) continue;
        closed[nt] = true;
        for (const auto& [below, to] : waiting[nt]) follow(nt, below, to);
        waiting[nt] = {};
      }
      if (!shared.empty()) refuse_either_way(cfg, shared, from, state);
      const auto leaves_out = [&](const PackedAction& a) {
        return a.kind == PackedAction::Kind::reduce &&
               cfg.productions[a.value].implied;
      };
      // A terminal with several actions is a cell the text decides: its shift
      // first, then its reductions in the order of their productions, those of
      // implied tokens last.
      std::ranges::stable_sort(state.actions, {}, [&](const PackedAction& a) {
        return std::pair(a.terminal, leaves_out(a));
      });
      // An implied token is left out only where the state has nothing else to
      // do with the token that comes; beside actions that may refuse it, by
      // tests or the trivia before it, it stays and is taken where they refuse.
      const auto checks = [&](const PackedAction& a) {
        return a.kind == PackedAction::Kind::reduce &&
               cfg.productions[a.value].checks();
      };
      // A reduction there that the token cannot fail refuses the trivia no
      // scope of its next token passes.
      const auto trails = [&](const PackedAction& a) {
        return a.kind == PackedAction::Kind::reduce &&
               a.terminal != kEndOfInput && !leaves_out(a) && !checks(a);
      };
      const auto refusable = [&](const PackedAction& a) {
        return leaves_out(a) || checks(a) ||
               (a.kind != PackedAction::Kind::reduce && a.gap != kAnyGap) ||
               (trails(a) && own_of(find_key(from.behind, a.value), kNoToken));
      };
      auto kept = state.actions.begin();
      for (auto first = kept; first != state.actions.end();) {
        auto next = first + 1;
        while (next != state.actions.end() && next->terminal == first->terminal)
          ++next;
        const bool stays = std::any_of(first, next, leaves_out) &&
                           std::all_of(first, next, refusable);
        for (; first != next; ++first)
          if (stays || !leaves_out(*first)) {
            if (stays && trails(*first))
              first->gap =
                  gap_of(own_of(find_key(from.behind, first->value), kNoToken),
                         first->terminal);
            if (kept != first) *kept = *first;
            ++kept;
          }
      }
      state.actions.erase(kept, state.actions.end());
      // A state that reduces alone reads no token, unless its production is
      // tested: the tests start from the token in hand.
      if (const std::uint32_t lone = reduced_alone(cfg, from);
          lone != kNone && !cfg.productions[lone].tested()) {
        state.reduce = lone;
        state.height = from.height(cfg, lone);
        state.actions.clear();
      }
      // A condition read whole holds whatever token follows: its state reads
      // none.
      state.whole = from.shifts.empty() && from.reduces.size() == 1 &&
                    !from.barred && from.reduces.front().first != 0 &&
                    cfg.productions[from.reduces.front().first].start &&
                    !cfg.productions[from.reduces.front().first].tested();
      // The terminals a repair may insert, those of `followOf` but the end of
      // input: in the order the grammar reaches them, then in the grammar's.
      // Kept where that parts from their numbers'.
      acted.clear();
      terminals.clear();
      for (const PackedAction& action : state.actions)
        if (action.terminal != kEndOfInput &&
            (terminals.empty() || terminals.back() != action.terminal)) {
          terminals.push_back(action.terminal);
          acted.set(action.terminal);
        }
      if (terminals.size() > 1) {
        order.of(s, acted, inserts);
        const auto reached = static_cast<std::ptrdiff_t>(inserts.size());
        for (const std::uint16_t terminal : inserts) acted.reset(terminal);
        acted.each([&](std::size_t terminal) {
          inserts.push_back(static_cast<std::uint16_t>(terminal));
        });
        std::ranges::sort(
            inserts.begin() + reached, inserts.end(), {},
            [&](std::uint16_t t) { return cfg.terminals[t].place; });
        if (inserts != terminals) state.inserts = inserts;
      }
      for (const auto& [nt, to] : from.gotos) {
        if (closed[nt])
          follow(nt, s, to);
        else
          waiting[nt].emplace_back(s, to);
      }
    }
  }

  // The states numbered in their order, and what names a state with them.
  {
    std::vector<std::uint32_t> number(nstates, kNone);
    std::uint32_t count = 0;
    for (std::size_t s = 0; s < nstates; ++s)
      if (reached[s]) number[s] = count++;
    out.states.resize(count);
    for (std::size_t s = 0; s < nstates; ++s) {
      if (!reached[s]) continue;
      PackedState& state = out.states[number[s]] = std::move(states[s]);
      for (PackedAction& action : state.actions)
        if (action.kind == PackedAction::Kind::shift)
          action.value = number[action.value];
    }
    for (auto& sites : out.gotos) {
      for (PackedGoto& site : sites) {
        site.from = number[site.from];
        site.target = number[site.target];
      }
      std::ranges::sort(sites, {}, &PackedGoto::from);
    }
    for (const std::uint32_t reads : automaton.conditions)
      out.conditions.push_back(number[reads]);
    out.order = election_order(cfg, needs.turns);
  }
  // The left corners a completion looks up: of each nonterminal a kernel item
  // of a state kept reads after its dot, those such an item completes.
  std::vector<bool> asked(nnts, false), completed(nnts, false);
  for (const PackedState& state : out.states)
    for (const std::uint64_t packed : state.kernel) {
      const KernelCost item = KernelCost::of(packed);
      if (item.symbol != KernelCost::kNone) asked[item.symbol] = true;
      if (item.lhs != KernelCost::kAccept) completed[item.lhs] = true;
    }
  needs.corners(asked, completed, out.cornerAt, out.corners);
  out.nullable = std::move(needs.nullable);
  gaps.resize(gapOf.size());
  for (auto& [set, at] : gapOf) gaps[at] = set;
  return reduced;
}

// The record each production reduced leaves at each of its call sites, and
// what a lone child's entry becomes under it.
std::set<std::uint32_t> record_closes(Cfg& cfg,
                                      const std::vector<bool>& reduced,
                                      Packed& out) {
  std::set<std::uint32_t> stamped;
  const std::size_t nnts = cfg.nonterminals;
  const auto children = record_shapes(cfg, out);
  out.siteEntries.resize(nnts);
  for (std::size_t nt = 0; nt < nnts; ++nt) {
    auto& entries = out.siteEntries[nt];
    for (const PackedGoto& site : out.gotos[nt])
      if (entries.empty() || entries.back() != site.entry)
        entries.push_back(site.entry);
    sort_unique(entries);
    if (entries.size() >= GotoCell::kRereads)
      throw Refused("a rule is called from too many kinds of places");
  }
  for (std::uint32_t p = 1; p < cfg.productions.size(); ++p) {
    if (!reduced[p]) continue;
    const std::uint32_t own = cfg.productions[p].entry;
    for (const std::uint32_t site : out.siteEntries[cfg.productions[p].lhs]) {
      if (own != kNone && site != kNone)
        remember_fusion(cfg, out.composed, site, own);
      const std::uint32_t record = out.closed(own, site);
      if (record == kNone) continue;
      stamped.insert(record);
      for (const std::uint32_t child : children[p])
        remember_fusion(cfg, out.fused, record, child);
    }
  }
  return stamped;
}

// The entries the drive stamps on records, numbered as the tape names them:
// those of the leaves, of the records closed, and of what a lone child's
// becomes under them.
void stamped_elements(const Cfg& cfg, std::set<std::uint32_t> stamped,
                      Packed& out) {
  const auto stamp = [&](std::uint32_t entry) {
    if (entry != kNone) stamped.insert(entry);
  };
  for (const Terminal& term : cfg.terminals) stamp(term.entry);
  for (const PackedState& state : out.states)
    for (const PackedAction& action : state.actions)
      if (action.kind == PackedAction::Kind::shift) stamp(action.entry);
  for (const auto& [pair, result] : out.fused) {
    stamp(pair.second);
    stamp(result);
  }
  if (stamped.size() >= kNoElement)
    throw Refused("the grammar has too many records");
  // Deferred member writes, other tree actions, then records with no action.
  enum class Work { none, write, run };
  std::vector<Work> work;
  work.reserve(cfg.entries.size());
  for (const auto& e : cfg.entries) {
    Work kind = e.before == kNone ? Work::none : work[e.before];
    const RowDesc& row = *cfg.rows[e.action];
    if (runs(row.kind)) {
      kind = kind == Work::none && writes_member(row.kind) && !row.node
                 ? Work::write
                 : Work::run;
    }
    work.push_back(kind);
  }
  std::vector<std::uint32_t> order(stamped.begin(), stamped.end());
  const auto end =
      std::stable_partition(order.begin(), order.end(),
                            [&](auto e) { return work[e] != Work::none; });
  const auto writes = std::stable_partition(
      order.begin(), end, [&](auto e) { return work[e] == Work::write; });
  out.deferred = static_cast<std::size_t>(writes - order.begin());
  for (const std::uint32_t entry : order) {
    out.elementOf.emplace(entry, static_cast<ElementId>(out.elements.size()));
    out.elements.push_back(entry);
  }
  for (const Terminal& term : cfg.terminals)
    out.terminalElement.push_back(out.element(term.entry));
}

// The sets of terminals the runtime asks of a lexer state and of a state.
void terminal_sets(const Cfg& cfg, const LexDfa& dfa, Packed& out) {
  Interned<std::vector<std::uint64_t>> known(out.terminalSets);
  const auto set_of = [&](const Bits& set) {
    const auto n = known.number({set.words().begin(), set.words().end()});
    if (n > 0xFFFF) throw Refused("the grammar has too many sets of terminals");
    return static_cast<std::uint16_t>(n - 1);
  };
  for (const Bits& set : dfa.reach) out.lexReachOf.push_back(set_of(set));
  Bits follow(cfg.terminals.size());
  Interned<std::vector<std::uint64_t>> kernels(out.kernels);
  for (const PackedState& state : out.states) {
    follow.clear();
    for (const PackedAction& action : state.actions)
      follow.set(action.terminal);
    out.followOf.push_back(set_of(follow));
    const auto kernel = kernels.number(state.kernel);
    if (kernel > 0xFFFF) throw Refused("the grammar has too many kernels");
    out.kernelOf.push_back(static_cast<std::uint16_t>(kernel - 1));
  }
  out.kernelAt = kernels.offsets();
  for (auto [from, to] :
       {std::pair{&cfg.lines, &out.lines}, {&cfg.newlineIn, &out.newlineIn}}) {
    if (from->empty()) continue;
    follow.clear();
    for (const std::uint16_t t : *from) follow.set(t);
    *to = set_of(follow);
  }
}

// Intern the modes for states, lexical retries, gaps and tests.
void lexer_modes(Cfg& cfg, const LexDfa& dfa,
                 const std::vector<RivalRow>& takes, Packed& out,
                 const std::vector<Bits>& gaps, const Bits& checked) {
  const std::size_t nterms = cfg.terminals.size();
  // Per mode, the terminals whose token may stand where one it reads does,
  // once a doubting state reads in it.
  std::vector<Bits> rivalsOf;
  std::vector<std::uint16_t> level;
  Interned<std::vector<std::vector<std::uint16_t>>> peerLists(
      out.retryTerminals);
  std::vector<std::vector<std::uint16_t>> peers(nterms);
  std::vector<PackedAction> actions;
  Bits trivia(nterms), passed(nterms);
  for (std::size_t t = 1; t < nterms; ++t) {
    const auto& term = cfg.terminals[t];
    if (!term.twin && term.trivia != Trivia::none) trivia.set(t);
    if (term.trivia != Trivia::none) passed.set(t);
  }
  // A muted bracket passes the line terminal where ordinary trivia may leave
  // a line ending unread. Name it only as a fallback where trivia can read it.
  bool lines = false, yields = false;
  for (const unsigned char end : {'\n', '\r'}) {
    const std::uint16_t at = dfa.next[dfa.nclasses + dfa.classOf[end]];
    yields = yields || dfa.reach[at].intersects(passed);
    lines =
        lines || std::ranges::none_of(dfa.endings(at), [&](const LexAccept& a) {
          return passed.test(a.term);
        });
  }
  lines = lines && cfg.newline != 0;
  // The bytes trivia or the line's terminal may read first past a line's
  // blanks, starting at any blank or past them; any byte where that terminal
  // reads blanks alone.
  if (cfg.newline != 0 && (cfg.indent != 0 || cfg.dedent != 0)) {
    Bits lineish = passed;
    lineish.set(cfg.newline);
    std::vector<std::uint16_t> blanks{1};
    std::vector<bool> seen(dfa.nstates());
    out.lineLeads.assign(256, 0);
    for (std::size_t i = 0; i < blanks.size(); ++i) {
      const std::uint16_t s = blanks[i];
      if (i != 0 &&
          std::ranges::any_of(dfa.endings(s), [&](const LexAccept& a) {
            return a.term == cfg.newline;
          }))
        out.lineLeads.assign(256, 1);
      for (unsigned b = 0; b < 256; ++b) {
        const std::uint16_t to = dfa.next[s * dfa.nclasses + dfa.classOf[b]];
        if (to == 0) continue;
        if (indent_blank(static_cast<char>(b)) && !seen[to]) {
          seen[to] = true;
          blanks.push_back(to);
        }
        if (dfa.reach[to].intersects(lineish)) out.lineLeads[b] = 1;
      }
    }
  }
  // The spellings only tests name: no production reads them.
  Bits spelled(nterms);
  for (const Production& p : cfg.productions)
    for (const Test& test : p.tests)
      for (const std::uint16_t t : test.ahead) spelled.set(t);
  spelled.reset(kEndOfInput);
  for (const Production& p : cfg.productions)
    for (const Symbol s : p.rhs)
      if (is_terminal(s)) spelled.reset(s);
  auto& modeTerminals = out.modeTerminals;
  std::map<std::pair<Bits, Bits>, std::uint16_t> modes;
  const Bits none(nterms);
  const auto intern = [&](Bits terminals, Bits only) {
    const auto [it, fresh] =
        modes.try_emplace(std::pair(std::move(terminals), std::move(only)),
                          static_cast<std::uint16_t>(modes.size()));
    if (fresh) {
      // Reserve the highest mode numbers for lexer scans.
      if (modes.size() >= 0xFFFD)
        throw Refused("the grammar has too many lexer modes");
      modeTerminals.push_back(it->first.first);
      out.modeNamed.push_back(it->first.second);
    }
    return it->second;
  };
  const auto one_mode = [&](std::uint16_t terminal) {
    Bits one(nterms);
    one.set(terminal);
    return intern(std::move(one), none);
  };
  for (PackedState& state : out.states) {
    if (state.reduce != kNone) continue;
    // The end of input is no token of the lexer's: it tells no mode apart.
    // A state passes the trivia of the scopes its tokens are read under.
    Bits read = cfg.regions.size() > 1 ? trivia_of(cfg, state.scopes) : trivia;
    Bits named(nterms);
    for (std::size_t i = 0; i < state.actions.size(); ++i) {
      const auto& a = state.actions[i];
      if (a.terminal == kEndOfInput) continue;
      if (spelled.test(a.terminal))
        named.set(a.terminal);
      else if (a.kind != PackedAction::Kind::reduce ||
               (!cfg.productions[a.value].testedOnly() &&
                !std::ranges::binary_search(state.through, a.terminal)))
        read.set(a.terminal);
      if ((i != 0 && state.actions[i - 1].terminal == a.terminal) ||
          (i + 1 < state.actions.size() &&
           state.actions[i + 1].terminal == a.terminal))
        continue;
      // A refused reduction leaves its terminal out of the next reading.
      if (a.kind == PackedAction::Kind::reduce &&
          cfg.productions[a.value].checks())
        state.tested.push_back(a.terminal);
    }
    const bool bracketLine =
        lines && !read.test(cfg.newline) && !named.test(cfg.newline) &&
        !std::ranges::binary_search(state.named, cfg.newline) &&
        !std::ranges::binary_search(state.follow, cfg.newline);
    if (lines && !yields) read.set(cfg.newline);
    // What only its tests name is read too, but the parse reads its own.
    for (const std::uint16_t terminal : state.named)
      if (!read.test(terminal)) named.set(terminal);
    if (lines && yields && !read.test(cfg.newline)) named.set(cfg.newline);
    for (const std::uint16_t terminal : state.follow) {
      read.set(terminal);
      named.reset(terminal);
    }
    read.merge(named);
    if (cfg.indent || cfg.dedent || bracketLine) {
      const bool layout = read.intersects(passed) || read.test(cfg.indent) ||
                          read.test(cfg.dedent);
      state.indents = (cfg.indent || cfg.dedent) && layout;
      if (bracketLine && !layout) {
        read.reset(cfg.newline);
        named.reset(cfg.newline);
      }
    }
    trivia_shadows(cfg, state.scopes).each([&](std::size_t t) {
      if (!read.test(t) && !std::ranges::binary_search(
                               state.actions, static_cast<std::uint16_t>(t), {},
                               &PackedAction::terminal))
        state.passes.push_back(static_cast<std::uint16_t>(t));
    });
    state.mode = intern(std::move(read), std::move(named));
    // Mode `mode` without the tested terminals.
    const auto untested = [&](std::uint16_t mode) {
      Bits without = modeTerminals[mode], only = out.modeNamed[mode];
      for (const std::uint16_t t : state.tested) {
        without.reset(t);
        only.reset(t);
      }
      return intern(std::move(without), std::move(only));
    };
    if (!state.tested.empty()) state.again = untested(state.mode);
    // The terminals the text is read again without where the stack refuses
    // them: the doubted it only reduces on and the tested, when they read over
    // the text of another it reads. The one read over the other goes first.
    Bits left(nterms);
    for (const std::uint16_t t : state.tested) {
      Bits one(nterms);
      one.set(t);
      if (std::ranges::any_of(state.tested, [&](std::uint16_t u) {
            return one.intersects(takes[u]) &&
                   state.on(u).front().value != state.on(t).front().value;
          }))
        left.merge(one);
    }
    if (!state.doubted.empty()) {
      if (rivalsOf.size() <= state.mode) rivalsOf.resize(state.mode + 1);
      Bits& rivals = rivalsOf[state.mode];
      if (rivals.words().empty()) {
        rivals = Bits(nterms);
        modeTerminals[state.mode].each([&](std::size_t u) {
          if (!out.modeNamed[state.mode].test(u)) rivals.merge(takes[u]);
        });
      }
      for (const std::uint16_t t : state.doubted) {
        const auto found = state.on(t);
        if (!found.empty() && rivals.test(t) &&
            std::ranges::all_of(found, [](const PackedAction& a) {
              return a.kind == PackedAction::Kind::reduce;
            }))
          left.set(t);
      }
    }
    if (!left.any()) continue;
    Bits without = modeTerminals[state.mode], only = out.modeNamed[state.mode];
    std::vector<std::pair<std::uint16_t, std::uint16_t>> reread;
    while (left.any()) {
      level.clear();
      left.each([&](std::size_t t) {
        if (!left.intersects(takes[t]))
          level.push_back(static_cast<std::uint16_t>(t));
      });
      if (level.empty()) {
        // A longer match can outrank a literal which wins their equal-length
        // tie. Keep the actual competitors for a stack-dependent retry. Those
        // their own tests refused go first: the others may read their text.
        Bits first(nterms);
        for (const std::uint16_t t : state.tested)
          if (left.test(t) &&
              !cfg.productions[state.on(t).front().value].implied)
            first.set(t);
        (first.any() ? first : left).each([&](std::uint16_t candidate) {
          level.push_back(candidate);
          for (const auto& [block, mask] : takes[candidate])
            for (auto bits = left.words()[block] & mask; bits;
                 bits &= bits - 1) {
              const auto winner = block * 64u + std::countr_zero(bits);
              peers[winner].push_back(candidate);
              if (out.solo[candidate] == kNoMode)
                out.solo[candidate] = one_mode(candidate);
            }
        });
      }
      for (const std::uint16_t t : level) {
        without.reset(t);
        only.reset(t);
        left.reset(t);
      }
      const std::uint16_t mode = intern(without, only);
      for (const std::uint16_t t : level) reread.emplace_back(t, mode);
    }
    std::ranges::sort(reread);
    actions.clear();
    std::size_t next = 0;
    for (std::size_t i = 0; i < state.actions.size(); ++i) {
      actions.push_back(state.actions[i]);
      const std::uint16_t t = state.actions[i].terminal;
      if (next < reread.size() && reread[next].first == t &&
          (i + 1 == state.actions.size() ||
           state.actions[i + 1].terminal != t)) {
        auto& retry = actions.emplace_back(
            PackedAction{t, PackedAction::Kind::reread, reread[next++].second});
        if (state.again != kNoMode &&
            !std::ranges::binary_search(state.tested, t))
          retry.again = untested(static_cast<std::uint16_t>(retry.value));
        if (!peers[t].empty()) {
          retry.rivals = peerLists.at({peers[t]});
          peers[t].clear();
        }
      }
    }
    state.actions.swap(actions);
  }
  // What a fault is read with: under each scope, its trivia and what the states
  // that read one text there shift; in a grammar of one scope, every terminal.
  // `texts` holds those a blank may begin or that go on past one: left out.
  const std::size_t nregions = cfg.regions.size(), nstates = out.states.size();
  std::vector<Bits> texts;
  for (const Region& scope : cfg.regions) {
    Bits trivia(nterms), shadows(nterms), past(nterms);
    for (const std::uint16_t t : scope.ignored) trivia.set(t);
    for (const std::uint16_t t : scope.hidden) trivia.set(t);
    for (const std::uint16_t t : scope.shadows) shadows.set(t);
    Bits& text = texts.emplace_back(nterms);
    std::vector<bool> seen(dfa.nclasses);
    for (unsigned b = 0; b < 0x80; ++b) {
      const std::size_t c = dfa.classOf[b];
      const auto begun = dfa.next[dfa.nclasses + c];
      if (seen[c] ||
          std::ranges::none_of(dfa.endings(begun), [&](const LexAccept& a) {
            return a.guard == LexTest::none && trivia.test(a.term);
          }))
        continue;
      seen[c] = true;
      text.merge(dfa.reach[begun]);
      for (std::size_t s = 2; s < dfa.nstates(); ++s)
        for (const LexAccept& a : dfa.endings(s))
          if (cfg.terminals[a.term].trivia == Trivia::none &&
              dfa.reach[dfa.next[s * dfa.nclasses + c]].test(a.term))
            past.set(a.term);
    }
    text &= shadows;
    text.merge(past);
  }
  const std::size_t stateModes = modeTerminals.size();
  if (nregions == 1 && stateModes != 0) {
    Bits all(nterms);
    for (std::size_t t = 1; t < nterms; ++t) all.set(t);
    texts[0].each([&](std::size_t t) { all.reset(t); });
    out.modeFault.assign(stateModes, intern(std::move(all), none));
  } else {
    std::vector<std::uint32_t> place(nregions * nstates);
    for (std::size_t at = 0; at < place.size(); ++at)
      place[at] = static_cast<std::uint32_t>(at % nstates);
    const auto place_of = [&](std::size_t r, std::uint32_t state) {
      std::uint32_t* const of = place.data() + r * nstates;
      while (of[state] != state) state = of[state] = of[of[state]];
      return state;
    };
    const auto join = [&](std::uint32_t a, std::uint32_t b) {
      out.states[a].scopes.each([&](std::size_t r) {
        if (out.states[b].scopes.test(r))
          place[r * nstates + place_of(r, a)] = place_of(r, b);
      });
    };
    for (std::uint32_t s = 0; s < nstates; ++s)
      for (const PackedAction& action : out.states[s].actions)
        if (action.kind == PackedAction::Kind::shift) join(s, action.value);
    for (const std::vector<PackedGoto>& sites : out.gotos)
      for (const PackedGoto& site : sites) join(site.from, site.target);
    std::map<std::pair<std::size_t, std::uint32_t>, Bits> shifted;
    Bits every(nregions);
    for (std::size_t r = 0; r < nregions; ++r) every.set(r);
    std::vector<Bits> faults(stateModes, trivia_of(cfg, every));
    for (const bool gathered : {false, true})
      for (std::uint32_t s = 0; s < nstates; ++s) {
        const PackedState& state = out.states[s];
        if (state.reduce != kNone) continue;
        state.scopes.each([&](std::size_t r) {
          Bits& own =
              shifted.try_emplace({r, place_of(r, s)}, nterms).first->second;
          if (gathered) {
            faults[state.mode].merge(own);
            return;
          }
          for (const PackedAction& action : state.actions)
            if (action.kind == PackedAction::Kind::shift)
              own.set(action.terminal);
          texts[r].each([&](std::size_t t) { own.reset(t); });
        });
      }
    for (Bits& fault : faults)
      out.modeFault.push_back(intern(std::move(fault), none));
  }
  for (auto& state : out.states)
    for (auto& action : state.actions)
      if (action.gap < kNoGap) action.gap = intern(gaps[action.gap], none);
  Bits region(cfg.regions.size());
  for (auto& p : cfg.productions)
    for (auto& test : p.tests) {
      if (test.shadows.empty()) continue;
      region.clear();
      region.set(p.region);
      Bits alphabet = trivia_of(cfg, region);
      for (const auto t : test.ahead)
        if (t != kEndOfInput) alphabet.set(t);
      test.alphabet = intern(std::move(alphabet), none);
    }
  checked.each([&](std::uint16_t t) { out.solo[t] = one_mode(t); });
  out.modeCount = static_cast<std::uint16_t>(modeTerminals.size());
}

// Each end of a terminal that a state tells `back` bytes past it: `visit`
// reads the states `left` bytes before the token is told, from those that
// tell it down to those where it ends.
void each_late_end(const LexDfa& dfa, const auto& visit) {
  std::map<std::tuple<std::uint16_t, bool, std::uint8_t>,
           std::vector<std::uint16_t>>
      sources;
  for (std::size_t s = 1; s < dfa.nstates(); ++s)
    for (const LexAccept& a : dfa.endings(s))
      if (a.back != 0)
        sources[{a.term, a.literal, a.back}].push_back(
            static_cast<std::uint16_t>(s));
  std::vector<std::uint16_t> previous;
  VisitMarks seen;
  for (auto& [end, states] : sources) {
    const auto [term, literal, back] = end;
    for (unsigned left = back;; --left) {
      visit(term, literal, left, states);
      if (left == 0) break;
      previous.clear();
      seen.next();
      for (const auto state : states)
        for (const auto pred : dfa.predecessors[state])
          if (seen.first(pred)) previous.push_back(pred);
      states.swap(previous);
    }
  }
}

// Terminals that can tie at a guarded end, or where `late` lists, per DFA
// state, the tokens told past their end that end there.
std::map<std::uint16_t, Bits> guarded_rivals(
    const Cfg& cfg, const LexDfa& dfa,
    std::map<std::uint16_t, std::vector<LexAccept>> late) {
  std::map<std::uint16_t, Bits> rivals;
  const auto conditional = [](const auto& ends) {
    return ends.size() > 1 && std::ranges::any_of(ends, [](const LexAccept& a) {
             return a.back == 0 && a.guard > LexTest::match;
           });
  };
  const auto n = cfg.terminals.size();
  const auto group = [&](const auto& ends, bool guarded) {
    std::array<std::vector<std::uint16_t>, 4> groups;
    for (const LexAccept& a : ends)
      if (a.guard != LexTest::match && a.back == 0)
        groups[lexical_rank(cfg.terminals[a.term].trivia, a.literal)].push_back(
            a.term);
    for (auto& terms : groups) {
      sort_unique(terms);
      if (terms.size() < 2) continue;
      Bits members(n);
      for (const auto t : terms) members.set(t);
      for (const auto t : terms)
        if (guarded || rivals.contains(t))
          rivals.try_emplace(t, n).first->second.merge(members);
    }
  };
  for (auto& [there, ends] : late) {
    for (const LexAccept& a : dfa.endings(there))
      if (a.back == 0) ends.push_back(a);
    group(ends, true);
  }
  for (const auto& ends : dfa.acceptSets)
    if (conditional(ends)) group(ends, true);
  if (rivals.empty()) return rivals;
  for (const auto& ends : dfa.acceptSets) group(ends, false);
  if (!dfa.matcher.entries.empty()) {
    Bits matched(n);
    for (std::size_t t = 0; t < n; ++t)
      if (dfa.matcher.matched[t]) matched.set(t);
    for (unsigned c = 0; c < dfa.nclasses; ++c) {
      const Bits& opening = dfa.reach[dfa.next[dfa.nclasses + c]];
      if (!opening.intersects(matched)) continue;
      Bits possible = matched;
      possible &= opening;
      for (auto& [t, peers] : rivals)
        if (opening.test(t)) peers.merge(possible);
    }
  }
  for (auto& [t, peers] : rivals) peers.reset(t);
  return rivals;
}

// The number of the block of an automaton's rows at `offset`.
static std::uint16_t block_number(std::uint32_t offset) {
  if (offset / LexBlocks::kWidth > UINT16_MAX)
    throw Refused("the lexer has too many states");
  return static_cast<std::uint16_t>(offset / LexBlocks::kWidth);
}

// How each set of terminals ending together reads in each mode: a row per
// mode, the terminal itself where nothing more is asked.
void mode_wins(const Cfg& cfg, const LexDfa& dfa,
               const std::map<std::uint16_t, Bits>& rivals, Packed& out,
               const std::vector<std::vector<std::uint16_t>>& endsOf) {
  const std::size_t nsets = dfa.acceptSets.size();
  // The keywords some trivia reads on past: read, they keep their token.
  std::vector<bool> beside(cfg.terminals.size(), false);
  {
    Bits trivia(cfg.terminals.size());
    for (std::size_t t = 1; t < cfg.terminals.size(); ++t)
      if (cfg.terminals[t].trivia != Trivia::none) trivia.set(t);
    for (const Bits& reach : dfa.reach)
      out.lexTrivia.push_back(reach.intersects(trivia));
    for (std::size_t s = 1; s < dfa.nstates(); ++s)
      if (out.lexTrivia[s])
        for (const LexAccept& a : dfa.endings(s))
          if (a.keyword) beside[a.term] = true;
  }
  Interned<std::vector<LexResolution>> known(out.resolutions);
  // Build just one row at a time, sharing equal blocks as they are written.
  Interned<std::vector<std::uint16_t>> blocks(out.lexWin);
  Interned<std::vector<std::uint16_t>> rows(out.winBlocks);
  std::vector<std::uint16_t> block;
  std::vector<std::uint16_t> row;
  Bits active(nsets);
  out.modeTies.assign(out.modeCount, {});
  // A common shift consumes the token. A reduction keeps it for a later
  // state, where two readings of the same spelling may still differ.
  std::vector<std::vector<std::uint32_t>> statesOf(out.modeCount);
  for (std::uint32_t s = 0; s < out.states.size(); ++s)
    if (out.states[s].reduce == kNone)
      out.states[s].eachMode([&](std::uint16_t mode) {
        auto& states = statesOf[mode];
        if (states.empty() || states.back() != s) states.push_back(s);
      });
  const auto told_apart = [&](std::uint16_t mode, std::uint16_t a,
                              std::uint16_t b) {
    const auto same = [&](const PackedAction& x, const PackedAction& y) {
      return x.kind == PackedAction::Kind::shift && x.key(cfg) == y.key(cfg);
    };
    return std::ranges::any_of(statesOf[mode], [&](std::uint32_t s) {
      return !std::ranges::equal(out.states[s].on(a), out.states[s].on(b),
                                 same);
    });
  };
  // Longer first; then what the parse reads over what only tests name, a
  // token over trivia, a literal over a pattern.
  const auto rank = [&](std::uint16_t mode, const LexAccept& a) {
    return std::tuple(a.back, out.modeNamed[mode].test(a.term),
                      lexical_rank(cfg.terminals[a.term].trivia, a.literal));
  };
  // Splits the terminals of `mode` ending together in `set`: `read`, in reading
  // order by rank, a tested one first among equals, trivia after a keyword that
  // cuts it; and `matched`, left to the matcher.
  std::vector<LexAccept> read, matched;
  const auto ending = [&](std::uint16_t mode, std::size_t set) {
    read.clear();
    matched.clear();
    std::optional<decltype(rank(mode, LexAccept{}))> cut;
    for (const LexAccept& a : dfa.acceptSets[set])
      if (!out.modeTerminals[mode].test(a.term)) {
        continue;
      } else if (a.guard == LexTest::match) {
        matched.push_back(a);
      } else {
        read.push_back(a);
        if (a.keyword && beside[a.term] && !out.modeNamed[mode].test(a.term))
          cut = std::max(cut.value_or(rank(mode, a)), rank(mode, a));
      }
    std::ranges::stable_sort(read, {}, [&](const LexAccept& a) {
      const bool after = cut && cfg.terminals[a.term].trivia != Trivia::none &&
                         rank(mode, a) <= *cut;
      return std::tuple(after ? *cut : rank(mode, a), after,
                        a.guard == LexTest::none);
    });
  };
  // A tie is the terminal delivered by the lexer followed by its alternatives.
  std::map<std::pair<std::vector<std::uint16_t>, bool>, std::uint32_t> ties;
  std::vector<std::uint16_t> lastMode, tied;
  const auto tie = [&](std::uint16_t mode, std::size_t set, bool checked) {
    const auto [it, fresh] = ties.try_emplace({tied, checked}, out.ties.size());
    if (fresh) {
      const auto row =
          checked ? kNone : static_cast<std::uint32_t>(out.tieSets.size());
      out.ties.push_back({tied, row});
      if (!checked) out.tieSets.emplace_back(nsets);
      lastMode.push_back(kNoMode);
    }
    const auto id = it->second;
    if (!checked) out.tieSets[out.ties[id].row].set(set);
    if (std::exchange(lastMode[id], mode) != mode)
      out.modeTies[mode].push_back(id);
  };
  std::vector<std::size_t> tiedIn(cfg.terminals.size());
  std::vector<std::size_t> chain;
  for (std::uint16_t mode = 0; mode < out.modeCount; ++mode) {
    for (const auto& [first, peers] : rivals) {
      if (!out.modeTerminals[mode].test(first)) continue;
      tied.assign(1, first);
      peers.each([&](std::uint16_t t) {
        if (out.modeTerminals[mode].test(t) &&
            out.modeNamed[mode].test(t) == out.modeNamed[mode].test(first) &&
            told_apart(mode, first, t))
          tied.push_back(t);
      });
      if (tied.size() > 1) tie(mode, 0, true);
    }
    active.clear();
    out.modeTerminals[mode].each([&](auto t) {
      for (auto s : endsOf[t]) active.set(dfa.acceptSet[s]);
    });
    row.clear();
    const auto advance = [&](std::size_t set) {
      const auto index = set / LexBlocks::kWidth;
      if (row.size() == index) return;
      row.push_back(block_number(blocks.at(block)));
      std::ranges::fill(block, kWinNone);
      if (row.size() < index) row.resize(index, block_number(blocks.at(block)));
    };
    const auto resolve = [&](const LexAccept& a, std::uint16_t otherwise) {
      LexResolution r;
      r.token = a.term;
      r.otherwise = otherwise;
      r.back = a.back;
      r.test = a.guard;
      r.named = out.modeNamed[mode].test(a.term);
      r.keyword = a.keyword && beside[a.term] && !r.named;
      r.literal = a.literal && out.mixed[a.term];
      r.entry = a.entry;
      if (r.test == LexTest::none && !r.back && !r.keyword && !r.named &&
          !r.literal)
        return a.term;
      const auto at = known.at({r});
      if (at >= kWinNone)
        throw Refused("the terminals end in too many ways for one lexer");
      return static_cast<std::uint16_t>(kWinResolved | at);
    };
    block.assign(LexBlocks::kWidth, kWinNone);
    active.each([&](std::size_t set) {
      ending(mode, set);
      // Where every state of the mode does the same with all, the first is
      // read.
      if (!read.empty() && read[0].back == 0 &&
          !rivals.contains(read[0].term)) {
        const auto first = read[0].term;
        tied.assign(1, first);
        const auto group = mode * nsets + set;
        tiedIn[first] = group;
        for (std::size_t k = 1;
             k < read.size() && rank(mode, read[k]) == rank(mode, read[0]);
             ++k) {
          const auto term = read[k].term;
          if (std::exchange(tiedIn[term], group) != group &&
              told_apart(mode, first, term))
            tied.push_back(term);
        }
        if (tied.size() > 1) tie(mode, set, false);
      }
      // Each is read where its test holds, else the next: none past the
      // first that asks nothing, and one alone of those the end of input
      // lets through.
      chain.clear();
      bool ends = false;
      for (std::size_t k = 0; k < read.size(); ++k) {
        if (read[k].guard == LexTest::eof && std::exchange(ends, true))
          continue;
        chain.push_back(k);
        if (read[k].guard == LexTest::none) break;
      }
      std::uint16_t win = kWinNone;
      for (auto k : std::views::reverse(chain)) win = resolve(read[k], win);
      for (const auto& a : std::views::reverse(matched)) win = resolve(a, win);
      advance(set);
      block[set % LexBlocks::kWidth] = win;
    });
    advance(nsets - 1);
    row.push_back(block_number(blocks.at(block)));
    out.winOf.push_back(rows.at(row));
  }
  // A reduction may hand a token on to a mode that does not read the first
  // terminal of its tie.
  std::vector<std::vector<std::uint32_t>> later(cfg.terminals.size());
  for (std::uint32_t id = 0; id < out.ties.size(); ++id)
    if (out.ties[id].row != kNone)
      for (const auto t : std::span(out.ties[id].terminals).subspan(1))
        later[t].push_back(id);
  for (std::uint16_t mode = 0; mode < out.modeCount; ++mode)
    out.modeTerminals[mode].each([&](auto t) {
      for (const auto id : later[t])
        if (!out.modeTerminals[mode].test(out.ties[id].terminals.front()) &&
            std::exchange(lastMode[id], mode) != mode)
          out.modeTies[mode].push_back(id);
    });
}

// Specialise an opening for the reachable terminals and their priorities.
// Terminals named only in tests have lower priority than those the parser
// reads.
void first_bytes(const Cfg& cfg, const LexDfa& dfa, RunSets& runs, Packed& out,
                 const std::vector<std::vector<std::uint16_t>>& endsOf) {
  const std::vector<Bits>& reach = dfa.reach;
  const std::size_t nlex = dfa.nstates();
  const unsigned nclasses = dfa.nclasses;
  Interned<std::vector<WordPath>> paths(out.wordPaths);
  Interned<std::vector<std::vector<std::uint16_t>>> literalLists(
      out.literalPaths);
  std::map<std::tuple<std::uint16_t, Bits, Bits>, std::uint32_t> known;
  out.lexFirst.assign(std::size_t{out.modeCount} * 256, 0);
  out.onwardRow = static_cast<std::uint32_t>((nlex + 7) / 8);
  out.lexOnward.assign(std::size_t{out.modeCount} * out.onwardRow, 0);
  Bits ascii(nclasses), all(nclasses);
  for (unsigned c = 0; c < nclasses; ++c) all.set(c);
  for (unsigned b = 0; b < 0x80; ++b) ascii.set(dfa.classOf[b]);
  VisitMarks seen;
  // A positive length is known when every path here follows the same chain
  // of predecessor states from the first byte of the run.
  std::vector<std::uint16_t> parent(nlex), length(nlex), ending(nlex),
      uses(nlex);
  std::vector<bool> sinks(nlex, false), lives(nlex, false);
  // Each mode reaches its live states backwards from the ends it reads.
  std::vector<std::uint16_t> active;
  for (std::uint16_t mode = 0; mode < out.modeCount; ++mode) {
    const Bits& read = out.modeTerminals[mode];
    std::uint8_t* const onwardBits =
        out.lexOnward.data() + std::size_t{mode} * out.onwardRow;
    for (auto s : active) lives[s] = sinks[s] = false;
    active.clear();
    const auto add = [&](std::uint16_t s) {
      if (lives[s]) return;
      lives[s] = true;
      active.push_back(s);
    };
    read.each([&](std::uint16_t t) {
      for (auto s : endsOf[t]) add(s);
    });
    for (std::size_t i = 0; i < active.size(); ++i)
      for (auto s : dfa.predecessors[active[i]]) {
        onwardBits[s >> 3] |= static_cast<std::uint8_t>(1u << (s & 7));
        add(s);
      }
    const auto live = [&](std::uint16_t s) { return lives[s]; };
    const auto win_of = [&](std::uint16_t s) {
      return out.win(mode, dfa.acceptSet[s]);
    };
    // The states a token's end is read one byte into: they lead to no state
    // the mode can still end in, and end the token a byte back.
    for (auto s : active) {
      const std::uint16_t w = win_of(s);
      const LexResolution* r =
          w > kWinNone ? &out.resolutions[w & ~kWinResolved] : nullptr;
      sinks[s] = !lex_continues(onwardBits, s) && r != nullptr &&
                 r->test == LexTest::none && r->back == 1 && !r->named &&
                 !r->literal;
    }
    // The classes that lead from `s` to a state the mode can still end in,
    // but a sink.
    const auto onward = [&](std::uint16_t s) {
      Bits classes(nclasses);
      for (unsigned c = 0; c < nclasses; ++c)
        if (const std::uint16_t to = dfa.next[s * nclasses + c];
            live(to) && !sinks[to])
          classes.set(c);
      return classes;
    };
    // Visits live states from `from` through `classes`; false as soon as
    // `each` refuses one.
    const auto each_from = [&](std::uint16_t from, const Bits& classes,
                               auto&& each) {
      std::vector<std::uint16_t> work{from};
      seen.next();
      seen.first(from);
      while (!work.empty()) {
        const std::uint16_t s = work.back();
        work.pop_back();
        if (!each(s)) return false;
        for (unsigned c = 0; c < nclasses; ++c)
          if (const std::uint16_t to = dfa.next[s * nclasses + c];
              classes.test(c) && live(to) && seen.first(to))
            work.push_back(to);
      }
      return true;
    };
    // A literal its bytes spell, as the code reads it: one read in either
    // case past ASCII is the automaton's.
    const auto coded = [&](const Terminal& k) {
      return k.literal() &&
             !(k.folded && std::ranges::any_of(k.text, [](char c) {
                 return static_cast<unsigned char>(c) >= 0x80;
               }));
    };
    // The terminal `word` reads where a run stops, at the end of the input if
    // `atEnd`, where no word goes on past it if `noWord`: kWinNone where none,
    // kNoToken where the text past the stop tells or what ends is not alone.
    const auto stopped = [&](std::uint16_t word, bool atEnd, bool noWord) {
      while (word > kWinNone) {
        const LexResolution& r = out.resolutions[word & ~kWinResolved];
        const int holds = r.test == LexTest::eof    ? int{atEnd}
                          : r.test == LexTest::none ? 1
                          : r.test == LexTest::word && r.back == 0
                              ? int{noWord || atEnd}
                              : -1;
        if (holds < 0 || (holds > 0 && (r.back != 0 || r.named || r.literal)))
          return kNoToken;
        if (holds > 0) return r.token;
        word = r.otherwise;
      }
      return word;
    };
    // All states in the run read the same byte classes. They end the same
    // token except for states reached at a known length.
    const auto word = [&](std::uint16_t from, WordPath& path, unsigned limit) {
      const Bits& alphabet = limit == 256 ? all : ascii;
      Bits classes = onward(from);
      classes &= alphabet;
      // A class that leads out of the run, as `\` to an escape, stops it
      // where the walk reads on.
      Bits run = classes, leaves(nclasses);
      for (unsigned c = 0; c < nclasses; ++c)
        if (classes.test(c) &&
            !Bits::same_within(onward(dfa.next[from * nclasses + c]), classes,
                               alphabet)) {
          run.reset(c);
          leaves.set(c);
        }
      if (!run.any()) return false;
      bool wide = false;
      std::vector<std::uint16_t> order;
      bool keyworded = false;
      const bool one = each_from(from, run, [&](std::uint16_t s) {
        const Bits next = onward(s);
        if (!Bits::same_within(next, classes, alphabet)) return false;
        wide = wide || next != classes;
        for (std::uint16_t w = win_of(s); w > kWinNone;) {
          const LexResolution& r = out.resolutions[w & ~kWinResolved];
          if (r.test == LexTest::match || r.literal) return false;
          keyworded = keyworded || r.keyword;
          w = r.otherwise;
        }
        order.push_back(s);
        return true;
      });
      if (!one) return false;
      // The run's bytes, those it leaves to the walk, and the classes of the
      // others it stops before, of no word and of a word. Where the run reads
      // past ASCII or leaves a byte past it, the walk reads every byte past it.
      ByteSet bytes;
      for (unsigned b = 0; b < 256; ++b) {
        const auto c = dfa.classOf[b];
        if (run.test(c) && b < limit)
          bytes.add(b);
        else if (run.test(c) || (leaves.test(c) && b >= 0x80))
          wide = true;
        else if (leaves.test(c))
          path.walked.add(b);
      }
      if (wide) path.walked |= ByteSet::range(0x80, 0xFF);
      std::array<Bits, 2> stops{Bits(nclasses), Bits(nclasses)};
      for (unsigned b = 0; b < 256; ++b)
        if (!bytes.has(b) && !path.walked.has(b)) {
          if (out.wordBytes[b] != 1) stops[0].set(dfa.classOf[b]);
          if (out.wordBytes[b] != 0) stops[1].set(dfa.classOf[b]);
        }
      // What `s` reads where the run stops: at the input's end, and before a
      // byte of no word or of a word: the token it ends there, or a sink's the
      // byte leads to if it wins by rank; kNoToken where the walk tells.
      const auto ends_of = [&](std::uint16_t s) {
        std::array<std::uint16_t, 3> e{};
        for (unsigned k = 0; k < 3; ++k) {
          const std::uint16_t own = stopped(win_of(s), k == 0, k < 2);
          std::uint16_t read = k == 0 ? own : kWinResolved;
          for (unsigned c = 0; k > 0 && c < nclasses; ++c)
            if (stops[k - 1].test(c)) {
              const std::uint16_t to = dfa.next[s * nclasses + c];
              const std::uint16_t past =
                  sinks[to] ? out.resolutions[win_of(to) & ~kWinResolved].token
                            : kWinNone;
              const std::uint16_t won =
                  own == kNoToken   ? kNoToken
                  : own == kWinNone ? past
                  : past != kWinNone &&
                          out.terminalRank[past] <= out.terminalRank[own]
                      ? past
                      : own;
              read = read == kWinResolved || read == won ? won : kNoToken;
            }
          e[k] = read == kWinResolved ? e[k - 1]
                 : read == kWinNone   ? kNoToken
                                      : read;
        }
        return e;
      };
      for (const auto s : order) parent[s] = kNoToken;
      for (const auto s : order)
        for (unsigned c = 0; c < nclasses; ++c)
          if (const auto to = dfa.next[s * nclasses + c]; classes.test(c)) {
            auto& p = parent[to];
            if (p == kNoToken)
              p = s;
            else if (p != s)
              p = 0;
          }
      for (const auto s : order) {
        const auto p = parent[s];
        length[s] = s == from        ? (p == kNoToken)
                    : p && length[p] ? length[p] + 1
                                     : 0;
      }
      std::uint16_t pattern = kNoToken;
      for (const std::uint16_t s : order)
        if (length[s] == 0) {
          const auto e = ends_of(s);
          if (e[0] >= kWinNone || e[0] != e[1] || e[1] != e[2] ||
              (pattern != kNoToken && e[0] != pattern))
            return false;
          pattern = e[0];
        }
      const auto quiet = [&](std::uint16_t t) {
        return keyworded && t != kNoToken &&
               cfg.terminals[t].trivia != Trivia::none;
      };
      if (pattern == kNoToken || quiet(pattern)) return false;
      for (const std::uint16_t s : order) {
        ending[s] = kWinNone;
        uses[s] = 0;
        if (length[s] == 0) continue;
        const auto [atEnd, before, beforeWord] = ends_of(s);
        if (atEnd == pattern && before == pattern && beforeWord == pattern)
          continue;
        const auto terminal =
            atEnd == before && beforeWord == (stops[1].any() ? pattern : before)
                ? before
                : kNoToken;
        if (quiet(terminal)) return false;
        ending[s] = terminal;
        // Walk each edge once. A second visit marks a shared prefix.
        for (auto v = s; v != from; v = parent[v])
          if (++uses[v] > 1) break;
      }
      for (const auto s : order) {
        if (ending[s] == kWinNone && uses[s] < 2) continue;
        auto& spelling = path.spelled.emplace_back();
        spelling.length = length[s];
        spelling.terminal = ending[s];
        if (uses[s] > 1) spelling.shared = s;
        auto v = s;
        while (v != from) {
          auto& set = spelling.suffix.emplace_back();
          for (unsigned b = 0; b < limit; ++b)
            if (bytes.has(b) &&
                dfa.next[parent[v] * nclasses + dfa.classOf[b]] == v)
              set.add(b);
          v = parent[v];
          if (v != from && uses[v] > 1) {
            spelling.prefix = v;
            break;
          }
        }
        std::ranges::reverse(spelling.suffix);
      }
      path.terminal = pattern;
      path.run = runs.at({bytes});
      return true;
    };
    // Whether only literals end from `from` on: those literals, the longest
    // first. A literal read under a word's guard gives way to nothing.
    const auto literals = [&](std::uint16_t from,
                              std::vector<std::uint16_t>& found) {
      const bool only = each_from(from, all, [&](std::uint16_t s) {
        std::uint16_t terminal = win_of(s);
        if (terminal == kWinNone) return true;
        if (terminal > kWinNone) {
          const LexResolution& r = out.resolutions[terminal & ~kWinResolved];
          if (r.test != LexTest::word || r.back != 0 ||
              r.otherwise != kWinNone || r.named || r.literal)
            return false;
          terminal = r.token;
        }
        const Terminal& k = cfg.terminals[terminal];
        if (!coded(k) || k.trivia != Trivia::none) return false;
        found.push_back(terminal);
        return true;
      });
      if (!only || found.empty()) return false;
      sort_unique(found);
      std::ranges::stable_sort(found, [&](std::uint16_t a, std::uint16_t b) {
        return cfg.terminals[a].text.size() > cfg.terminals[b].text.size();
      });
      return true;
    };
    const auto first = [&](std::uint16_t s) -> std::uint32_t {
      if (WordPath path; onward(s).any() && (word(s, path, 256) ||
                                             (path = {}, word(s, path, 0x80))))
        return kFirstWord | paths.at({path});
      if (std::vector<std::uint16_t> found; literals(s, found))
        return kFirstLiterals | literalLists.at({found});
      return 0;
    };
    std::vector<std::uint32_t> ofClass(nclasses, 0);
    for (unsigned c = 0; c < nclasses; ++c) {
      const std::uint16_t s = dfa.next[nclasses + c];
      if (!live(s)) continue;
      Bits among = reach[s];
      among &= read;
      Bits named;
      if (among.intersects(out.modeNamed[mode])) {
        named = among;
        named &= out.modeNamed[mode];
      }
      const auto [it, fresh] =
          known.try_emplace({s, std::move(among), std::move(named)}, 0);
      if (fresh) it->second = first(s);
      ofClass[c] = it->second;
    }
    for (unsigned b = 0; b < 256; ++b)
      out.lexFirst[std::size_t{mode} * 256 + b] = ofClass[dfa.classOf[b]];
  }
}

// Per lexer state, a number that the states which read the same of the
// terminals `read` share.
std::vector<std::uint32_t> readings(const LexDfa& dfa, const Bits& read) {
  std::map<std::vector<LexAccept>, std::uint32_t> kinds;
  std::vector<std::uint32_t> kindOf, part;
  for (const std::vector<LexAccept>& ends : dfa.acceptSets) {
    std::vector<LexAccept> kept;
    std::ranges::copy_if(ends, std::back_inserter(kept),
                         [&](const LexAccept& a) { return read.test(a.term); });
    kindOf.push_back(
        kinds.try_emplace(std::move(kept), kinds.size()).first->second);
  }
  for (const std::uint16_t ends : dfa.acceptSet) part.push_back(kindOf[ends]);
  refine_partition(part, static_cast<std::uint32_t>(kinds.size()), dfa.nclasses,
                   [&](auto add) {
                     for (std::uint32_t s = 0; s < part.size(); ++s)
                       for (unsigned c = 0; c < dfa.nclasses; ++c)
                         add(s, dfa.next[std::size_t{s} * dfa.nclasses + c], c);
                   });
  return part;
}

// Per mode, the bytes dropped before a token: each alone reads as ignored
// terminals only, which none of the others goes on. Where a byte goes on what
// was dropped, the lexer's walk reads again from the first byte dropped.
void dropped_bytes(const Cfg& cfg, const LexDfa& dfa, Packed& out) {
  out.skipped.resize(out.modeCount);
  const std::size_t nterms = cfg.terminals.size();
  const unsigned nclasses = dfa.nclasses;
  const auto begun = [&](unsigned c) { return dfa.next[nclasses + c]; };
  Bits ignored(nterms);
  for (std::size_t t = 1; t < nterms; ++t)
    if (cfg.terminals[t].trivia == Trivia::ignored) ignored.set(t);
  Bits begins(nterms);
  for (unsigned c = 0; c < nclasses; ++c)
    if (dfa.reach[begun(c)].intersects(ignored))
      begins.merge(dfa.reach[begun(c)]);
  // Per what a mode reads of `begins`, the bytes it drops.
  std::map<Bits, ByteSet> known;
  const auto drop = [&](const Bits& read) {
    std::vector<bool> alone(nclasses), dropped(nclasses), resumed(nclasses);
    for (unsigned c = 0; c < nclasses; ++c) {
      const std::uint16_t to = begun(c);
      Bits others = dfa.reach[to];
      others &= read;
      others.remove(ignored);
      bool ends = false, plain = !others.any();
      for (const LexAccept& a : dfa.endings(to)) {
        if (!read.test(a.term)) continue;
        ends = true;
        plain = plain && a.back == 0 && a.guard == LexTest::none;
      }
      alone[c] = ends && plain;
    }
    if (std::ranges::find(alone, true) == alone.end()) return ByteSet{};
    const std::vector<std::uint32_t> readingOf = readings(dfa, read);
    // Whether class `d` goes on what class `c` began, otherwise than it begins
    // a token.
    const auto resumes = [&](unsigned c, unsigned d) {
      const std::uint16_t on = dfa.next[begun(c) * nclasses + d];
      return dfa.reach[on].intersects(read) &&
             readingOf[on] != readingOf[begun(d)];
    };
    for (unsigned c = 0; c < nclasses; ++c) {
      dropped[c] = alone[c];
      for (unsigned d = 0; d < nclasses && dropped[c]; ++d)
        dropped[c] = !(alone[d] && resumes(c, d));
    }
    for (unsigned c = 0; c < nclasses; ++c)
      for (unsigned d = 0; d < nclasses && dropped[c]; ++d)
        if (resumes(c, d)) resumed[d] = true;
    ByteSet bytes;
    for (unsigned b = 0; b < 256; ++b) {
      const unsigned c = dfa.classOf[b];
      if (resumed[c])
        out.resumed.add(b);
      else if (dropped[c])
        bytes.add(b);
    }
    return bytes;
  };
  // A mode that only checks a terminal starts where its token does, with no
  // byte to drop.
  std::vector<bool> checks(out.modeCount);
  for (const auto mode : out.solo)
    if (mode != kNoMode) checks[mode] = true;
  for (const PackedState& state : out.states)
    state.eachMode([&](std::uint16_t mode) { checks[mode] = false; });
  for (std::uint16_t mode = 0; mode < out.modeCount; ++mode) {
    if (checks[mode]) continue;
    Bits read = out.modeTerminals[mode];
    read &= begins;
    const auto [it, fresh] = known.try_emplace(read);
    if (fresh) it->second = drop(read);
    out.skipped[mode] = it->second;
  }
}

constexpr std::uint32_t kUncertain = kNone - 1;

// The one action `state` takes on each terminal: kNone where it takes none,
// kUncertain where several, a tie or a token it may read again.
const PrefixPredictions::Actions& one_actions(PrefixPredictions::Cache& cache,
                                              const Cfg& cfg, const Packed& p,
                                              std::uint32_t state) {
  auto& known = cache.actions[state];
  auto& [row, doubted] = known;
  if (!row.empty()) return known;
  const PackedState& s = p.states[state];
  row.assign(cfg.terminals.size() + 1, kNone);
  doubted = Bits(row.size());
  for (std::size_t i = 0; i < s.actions.size();) {
    const auto t = s.actions[i].terminal;
    const auto first = i++;
    while (i < s.actions.size() && s.actions[i].terminal == t) ++i;
    row[t] = (i == first + 1 ||
              s.actions[first + 1].kind == PackedAction::Kind::reread)
                 ? static_cast<std::uint32_t>(first)
                 : kUncertain;
    if (s.doubts(t)) doubted.set(t);
  }
  for (const auto t : s.passes) row[t] = kUncertain;
  cache.tied[s.mode].each([&](std::size_t t) { row[t] = kUncertain; });
  return known;
}

}  // namespace

LexRivals lex_rivals(const GrammarImage& image, const Cfg& cfg,
                     const LexDfa& dfa) {
  const std::size_t nterms = cfg.terminals.size();
  LexRivals out{std::vector<RivalRow>(nterms),
                std::vector<RivalRow>(nterms),
                {},
                word_of(image)};
  const auto rank = [&](const LexAccept& a) {
    return lexical_rank(cfg.terminals[a.term].trivia, a.literal);
  };
  // What no word goes on with, spelled: characters, and bytes that begin none.
  std::vector<std::vector<ByteRange>> spellings;
  const auto spell = [&](const ByteRange* bytes, unsigned length) {
    spellings.emplace_back(bytes, bytes + length);
  };
  const auto others = out.word.complemented();
  for (const unicode::Range r : others.r) utf8_sequences(r.lo, r.hi, spell);
  if (!out.word.holdsInvalid)
    for (const ByteRange stray : {ByteRange{0x80, 0xC1}, ByteRange{0xF5, 0xFF}})
      spell(&stray, 1);
  // Per state, what the matcher may still be reading there: the automaton read
  // its first bytes on the way.
  std::vector<Bits> matching(dfa.nstates(), Bits(nterms));
  Worklist begun(dfa.nstates());
  for (std::uint32_t s = 1; s < dfa.nstates(); ++s)
    for (const LexAccept& a : dfa.endings(s))
      if (a.guard == LexTest::match) {
        matching[s].set(a.term);
        begun.add(s);
      }
  while (!begun.empty()) {
    const auto s = begun.take();
    for (const auto to : dfa.paths.after(s))
      if (matching[to].merge(matching[s])) begun.add(to);
  }
  // Adds to `on` what reads on from state `s` by `bytes`: what ends on the way,
  // or anywhere past them.
  const auto read_on = [&](const auto& self, std::uint32_t s,
                           std::span<const ByteRange> bytes, Bits& on) -> void {
    if (bytes.empty()) {
      on.merge(dfa.reach[s]);
      return;
    }
    std::uint16_t last = 0;
    for (unsigned b = bytes[0].lo; b <= bytes[0].hi; ++b) {
      const auto to = dfa.next[s * dfa.nclasses + dfa.classOf[b]];
      if (to == std::exchange(last, to) || to == 0) continue;
      for (const LexAccept& a : dfa.endings(to))
        if (a.guard != LexTest::eof) on.set(a.term);
      self(self, to, bytes.subspan(1), on);
    }
  };
  // What reads on past a whole word that ends at state `s`.
  const auto past_word = [&](std::uint32_t s) {
    Bits on(nterms);
    for (const auto& bytes : spellings) read_on(read_on, s, bytes, on);
    return on;
  };
  const auto add = [](RivalRow& row, std::size_t block, std::uint64_t bits) {
    if (!bits) return;
    if (row.empty() || row.back().first != block)
      row.emplace_back(static_cast<std::uint16_t>(block), 0);
    row.back().second |= bits;
  };
  // Per terminal told some bytes past its end, what ends there or further on
  // the way, and what ends further on; per state where such a terminal ends,
  // the terminal.
  struct Met {
    std::uint64_t there = 0, further = 0;
  };
  const auto blocks = (nterms + 63) / 64;
  std::vector<std::map<std::uint16_t, Met>> passed(blocks);
  std::map<std::uint16_t, std::vector<LexAccept>> late;
  each_late_end(dfa, [&](std::uint16_t term, bool literal, unsigned left,
                         const auto& states) {
    for (const auto state : states) {
      for (const LexAccept& a : dfa.endings(state))
        if (a.back <= left && a.term != term) {
          const auto bit = std::uint64_t{1} << (a.term % 64);
          Met& met = passed[a.term / 64][term];
          met.there |= bit;
          if (a.back < left) met.further |= bit;
        }
      if (left == 0) late[state].push_back({.term = term, .literal = literal});
    }
  });
  out.guarded = guarded_rivals(cfg, dfa, std::move(late));
  // A block visits only states where one of its terminals is read or can end.
  std::vector<std::vector<std::uint16_t>> ends(blocks);
  for (std::uint32_t s = 1; s < dfa.nstates(); ++s) {
    for (const auto& a : dfa.endings(s))
      ends[a.term / 64].push_back(static_cast<std::uint16_t>(s));
    for (std::size_t block = 0; block < blocks; ++block)
      if (matching[s].words()[block] != 0)
        ends[block].push_back(static_cast<std::uint16_t>(s));
  }
  VisitMarks seen;
  for (std::size_t block = 0; block < blocks; ++block) {
    seen.next();
    auto& work = ends[block];
    while (!work.empty()) {
      const auto s = work.back();
      work.pop_back();
      if (!seen.first(s)) continue;
      for (auto from : dfa.predecessors[s]) work.push_back(from);
      const auto& accepts = dfa.endings(s);
      if (accepts.empty()) continue;
      const std::uint64_t matched = matching[s].words()[block];
      std::uint64_t onward = matched;
      for (const std::uint16_t to : dfa.paths.after(s))
        onward |= dfa.reach[to].words()[block];
      std::array<std::uint64_t, 4> better{};
      if (accepts.size() > 1)
        for (const LexAccept& a : accepts)
          if (a.term / 64 == block)
            for (std::size_t r = rank(a) + 1; r < better.size(); ++r)
              better[r] |= std::uint64_t{1} << (a.term % 64);
      for (const LexAccept& a : accepts) {
        const auto self =
            a.term / 64 == block ? std::uint64_t{1} << (a.term % 64) : 0;
        add(out.reads[a.term], block,
            (dfa.reach[s].words()[block] | matched) & ~self);
        // A token that ends only with the input lets nothing read on.
        const std::uint64_t on = a.guard == LexTest::eof ? 0
                                 : a.guard == LexTest::word
                                     ? past_word(s).words()[block] | matched
                                     : onward;
        add(out.takes[a.term], block, (on | better[rank(a)]) & ~self);
      }
    }
    for (const auto& [term, met] : passed[block]) {
      add(out.reads[term], block, met.there);
      add(out.takes[term], block, met.further);
    }
  }
  return out;
}

PrefixPredictions::PrefixPredictions(const Cfg& cfg, const Packed& packed)
    : predecessors(packed.states.size()), givesBack(cfg.productions.size()) {
  using enum PackedAction::Kind;
  for (std::uint32_t s = 0; s < packed.states.size(); ++s) {
    // A state may reduce a single production apart from rereads.
    std::uint32_t only = kNone;
    bool alone = true;
    for (const PackedAction& action : packed.states[s].actions) {
      if (action.kind == shift) predecessors[action.value].push_back(s);
      if (action.kind == reread) continue;
      alone &= action.kind == reduce && (only == kNone || action.value == only);
      only = action.value;
    }
    if (alone && only != kNone) givesBack[only] = true;
  }
  std::vector<bool> reduces;
  for (const auto& gotos : packed.gotos) {
    bool single = !gotos.empty(), reduced = false;
    for (const PackedGoto& site : gotos) {
      predecessors[site.target].push_back(site.from);
      single &= site.target == gotos.front().target &&
                site.entry == gotos.front().entry;
      reduced |= packed.states[site.target].reduce != kNone;
    }
    singleGoto.push_back(single);
    reduces.push_back(reduced);
  }
  // A positive test names a token to reread. A condition alone also gives it
  // back where an immediate reduction may change its context.
  for (std::size_t p = 0; p < givesBack.size(); ++p) {
    const Production& rule = cfg.productions[p];
    givesBack[p] =
        std::ranges::any_of(rule.tests, &Test::rereads) ||
        (givesBack[p] && reduces[rule.lhs] && rule.conditionedOnly());
  }
}

std::span<const std::uint32_t> PrefixPredictions::ancestors(std::uint32_t state,
                                                            std::uint32_t depth,
                                                            std::size_t limit) {
  std::span<const std::uint32_t> below;
  for (std::uint32_t d = 0;; ++d) {
    const auto [at, fresh] =
        cache.ancestors.try_emplace(std::uint64_t{state} << 32 | d);
    auto& level = at->second;
    if (fresh) {
      if (d == 0) level.push_back(state);
      for (const auto s : below)
        level.insert(level.end(), predecessors[s].begin(),
                     predecessors[s].end());
      sort_unique(level);
    }
    if (level.size() > limit) return {};
    if (d == depth) return level;
    below = level;
  }
}

void PrefixPredictions::share() {
  // Split the looks with the same arms until their steps agree too.
  std::vector<std::uint32_t> classOf(looks.size()), next(looks.size());
  std::map<std::vector<PrefixArm>, std::uint32_t> armsOf;
  for (std::size_t i = 0; i < looks.size(); ++i)
    classOf[i] = armsOf
                     .try_emplace(looks[i].arms,
                                  static_cast<std::uint32_t>(armsOf.size()))
                     .first->second;
  std::vector<std::size_t> first;
  for (std::size_t count = armsOf.size();; count = first.size()) {
    std::map<std::pair<std::uint32_t, Steps>, std::uint32_t> known;
    first.clear();
    for (std::size_t i = 0; i < looks.size(); ++i) {
      auto steps = looks[i].steps;
      for (auto& step : steps) step.second = classOf[step.second];
      const auto [at, fresh] =
          known.try_emplace({classOf[i], std::move(steps)},
                            static_cast<std::uint32_t>(first.size()));
      if (fresh) first.push_back(i);
      next[i] = at->second;
    }
    classOf.swap(next);
    if (first.size() == count) break;
  }
  std::vector<Look> kept;
  for (const auto i : first) {
    auto& look = kept.emplace_back(std::move(looks[i]));
    for (auto& step : look.steps) step.second = classOf[step.second];
  }
  looks = std::move(kept);
  // Ways come after those they lead to.
  std::vector<const Decision*> decisions(ways.size());
  for (const auto& [decision, way] : ways) decisions[way] = &decision;
  std::vector<PrefixPlan> planOf;
  std::map<Decision, std::uint32_t> left;
  const auto shared = [&](PrefixPlan plan) {
    if (plan.kind == kPlanWay) return planOf[plan.code];
    if (plan.kind == kPlanLook) plan.code = classOf[plan.code];
    return plan;
  };
  for (const auto* old : decisions) {
    Decision decision{old->depth, shared(old->fallback)};
    for (const auto& [state, plan] : old->contexts)
      if (const auto now = shared(plan); now != decision.fallback)
        decision.contexts.emplace_back(state, now);
    planOf.push_back(
        decision.contexts.empty()
            ? decision.fallback
            : PrefixPlan{left.try_emplace(std::move(decision), left.size())
                             .first->second,
                         kPlanWay});
  }
  for (auto& [cell, way] : cells) {
    const auto plan = planOf[way];
    way = plan.kind == kPlanWay
              ? plan.code
              : left.try_emplace({.fallback = plan}, left.size()).first->second;
  }
  ways = std::move(left);
}

// How many contexts one prediction may tell apart past the first state it reads
// under the cell's.
static constexpr std::size_t kDeepContexts = 32;
// How many looks one prediction takes to tell its arms.
static constexpr std::size_t kPrefixLooks = 32;
// How many terminals each arm beside one with no stack may take on average.
static constexpr std::size_t kFewTerminals = 4;

void prefix_predictions(PrefixPredictions& out, const Cfg& cfg, const Packed& p,
                        std::uint32_t state, std::uint32_t cell,
                        std::span<const PackedAction> actions, bool tied) {
  // Reread arms are decided on the held token. Other arms reach a new reader.
  const bool rereads = actions.back().kind == PackedAction::Kind::reread;
  const auto terminal = actions.front().terminal;
  // The runtime starts a prediction only after a nonempty held token.
  if (terminal == kEndOfInput || terminal == cfg.dedent) return;
  if (out.cache.tied.empty()) {
    out.cache.tied.assign(p.modeCount, Bits(cfg.terminals.size() + 1));
    for (std::uint16_t mode = 0; mode < p.modeCount; ++mode)
      for (auto tie : p.modeTies[mode]) {
        // A mode that does not read the first terminal is only handed it.
        const auto& terminals = p.ties[tie].terminals;
        const bool read = p.modeTerminals[mode].test(terminals.front());
        for (auto t : std::span(terminals).first(read ? terminals.size() : 1))
          out.cache.tied[mode].set(t);
      }
    out.cache.actions.resize(p.states.size());
    out.cache.rows.resize(p.states.size());
    for (const PackedState& reader : p.states)
      // The raw mode cannot reproduce a line synthesized from trivia.
      out.cache.reads.push_back(
          (cfg.newlineIn.empty() ||
           std::ranges::none_of(reader.actions, [&](const PackedAction& a) {
             return std::ranges::binary_search(cfg.lines, a.terminal);
           })));
    // The column for an unknown caller holds the common destination. Two
    // different states may reach it by the same unconditional reduction.
    for (std::uint32_t nt = 0; nt < p.gotos.size(); ++nt) {
      const auto& sites = p.gotos[nt];
      if (sites.empty()) continue;
      const auto key = std::uint64_t{nt} << 32;
      const auto first = sites.front().target;
      const auto reduce = p.states[first].reduce;
      bool same = reduce != kNone;
      for (const PackedGoto& site : sites) {
        out.cache.sites.emplace(key | site.from, site.target);
        const auto& next = p.states[site.target];
        same &= next.reduce == reduce && next.height && !next.rereads();
      }
      if (out.singleGoto[nt]) {
        out.cache.sites.emplace(key | kNone, first);
      } else if (same) {
        const auto& rule = cfg.productions[reduce];
        if (rule.mute() && out.singleGoto[rule.lhs])
          out.cache.sites.emplace(key | kNone,
                                  p.gotos[rule.lhs].front().target);
      }
    }
  }
  const PackedState& from = p.states[state];
  struct Walk {
    const Cfg& cfg;
    const Packed& p;
    PrefixPredictions& predictions;
    // The states read under the first of the stack, by their depth.
    const std::map<std::uint32_t, std::uint32_t>* known = nullptr;
    // The stack is the frame `head` with the states `pushed` over it. It starts
    // `below` frames under the cell's state.
    std::uint32_t head = 0, below = 0;
    std::vector<std::uint32_t> pushed{};
    const PrefixPredictions::Frame& base() const {
      return predictions.cache.frames[head];
    }
    std::uint32_t state() const {
      return pushed.empty() ? base().state : pushed.back();
    }
    std::uint32_t size() const {
      return base().size + static_cast<std::uint32_t>(pushed.size());
    }
    void push(std::uint32_t state) { pushed.push_back(state); }
    void pop(std::uint32_t count) {
      for (; count && !pushed.empty(); --count) pushed.pop_back();
      for (; count; --count) head = base().parent;
    }
    // The frame of the whole stack, kept for other walks.
    std::uint32_t stack() {
      auto& frames = predictions.cache.frames;
      for (const auto state : pushed) {
        const auto [at, fresh] = predictions.cache.frameOf.try_emplace(
            std::uint64_t{head} << 32 | state,
            static_cast<std::uint32_t>(frames.size()));
        if (fresh) frames.push_back({state, head, base().size + 1});
        head = at->second;
      }
      pushed.clear();
      return head;
    }
    void restart(std::uint32_t frame, std::uint32_t under) {
      head = frame;
      below = under;
      pushed.clear();
    }
    // The depth of the unread state a reduction stopped on, zero for none.
    std::uint32_t missing = 0;
    // The last action lookup. kNone refuses the token, kUncertain may be a
    // split.
    std::uint32_t column = 0;
    // The fewest frames of the stack a reduction left.
    std::uint32_t kept = 0;
    bool tested = false;   // A condition on the text may still refuse it.
    bool doubted = false;  // The token may be read again where it is refused.

    void begin(std::uint32_t frame,
               const std::map<std::uint32_t, std::uint32_t>& under) {
      known = &under;
      resume(frame, 0);
      kept = size();
    }

    void resume(std::uint32_t frame, std::uint32_t under) {
      restart(frame, under);
      missing = 0;
      predictions.cache.walked.next();
      column = 0;
      tested = doubted = false;
    }

    bool go(std::uint32_t target, bool held) {
      if (held && p.states[target].rereads()) return false;
      const auto node =
          target + (held ? 0 : static_cast<std::uint32_t>(p.states.size()));
      if (!predictions.cache.walked.first(node)) return false;
      push(target);
      return true;
    }

    // Reduces `production`, which takes `count` frames off. A test may give the
    // held token back to the text.
    bool reduce(std::uint32_t production, std::uint32_t count, bool held) {
      const Production& rule = cfg.productions[production];
      if (rule.start || rule.implied) return false;
      tested |= rule.tested();
      doubted |= held && predictions.givesBack[production];
      const auto key = std::uint64_t{rule.lhs} << 32;
      const auto height = size();
      kept = std::min(kept, height - std::min(count, height));
      if (count >= height) {
        const auto wanted = below + count + 1 - height;
        const auto at = known->lower_bound(wanted);
        if (at == known->end() || at->first != wanted) {
          // A folded reduction may pop different heights. Use it only
          // beyond the last frame whose depth the prediction can inspect.
          const auto site = predictions.cache.sites.find(key | kNone);
          if (site == predictions.cache.sites.end() ||
              (at != known->end() && !predictions.singleGoto[rule.lhs])) {
            missing = wanted;
            return false;
          }
          restart(0, wanted - 1);
          return go(site->second, held);
        }
        restart(0, wanted);
        push(at->second);
      } else {
        pop(count);
      }
      const auto site = predictions.cache.sites.find(key | state());
      return site != predictions.cache.sites.end() && go(site->second, held);
    }

    // The one action of the top state on `terminal`.
    bool on(std::uint16_t terminal, PackedAction& action) {
      const PackedState& reader = p.states[state()];
      if (reader.reduce != kNone) {
        action = {terminal, PackedAction::Kind::reduce, reader.reduce};
        action.frames = reader.height;
        return true;
      }
      const auto& actions = one_actions(predictions.cache, cfg, p, state());
      column = actions.one[terminal];
      doubted |= actions.doubted.test(terminal);
      if (column >= kUncertain) return false;
      action = reader.actions[column];
      return true;
    }

    // Takes `action` on `terminal`, then the top state's, to its shift.
    bool shift(std::uint16_t terminal, PackedAction action) {
      for (;;) {
        if (action.kind == PackedAction::Kind::shift) {
          tested |= action.gap != kAnyGap;
          push(action.value);
          return true;
        }
        if (action.kind != PackedAction::Kind::reduce ||
            !reduce(action.value, action.frames, true) || !on(terminal, action))
          return false;
      }
    }

    // Whether no reading of the token goes on where the walk stopped.
    bool refused() const { return column == kNone && !doubted; }
    // Whether another token may be read where a condition fails.
    bool open() const { return tested && doubted; }

    bool reader(std::uint16_t shifted) {
      predictions.cache.walked.first(p.states.size() + state());
      while (p.states[state()].reduce != kNone)
        if (!reduce(p.states[state()].reduce, p.states[state()].height, false))
          return false;
      const auto top = state();
      return predictions.cache.reads[top] &&
             !(p.states[top].indents && p.endsLine.test(shifted));
    }

    // The conflict encountered by the last lookup on t.
    std::span<const PackedAction> stopped_fork(std::uint16_t t) const {
      if (column != kUncertain) return {};
      const auto top = state();
      if (doubted || predictions.cache.tied[p.states[top].mode].test(t))
        return {};
      const auto choices = p.states[top].on(t);
      return choices.size() > 1 ? choices : std::span<const PackedAction>{};
    }
  };
  // The states a plan is made for, by their depth under the cell's.
  std::map<std::uint32_t, std::uint32_t> under;
  const std::map<std::uint32_t, std::uint32_t> nothing;
  Walk w{cfg, p, out};
  std::string rowShifts;
  const auto intern_row = [&] {
    const auto [at, fresh] = out.cache.shifts.try_emplace(rowShifts);
    if (fresh) {
      auto& shifts = at->second;
      shifts.taken = shifts.ends = Bits(rowShifts.size());
      for (std::size_t t = 0; t < rowShifts.size(); ++t)
        if (rowShifts[t] != 0)
          (rowShifts[t] == 1 ? shifts.ends : shifts.taken).set(t);
    }
    return std::to_address(at);
  };
  const auto row_of = [&](std::uint32_t reader) -> PrefixPredictions::Row& {
    using enum PackedAction::Kind;
    auto& row = out.cache.rows[reader];
    if (row.shifts) return row;
    const auto& actions = p.states[reader].actions;
    const auto& columns = one_actions(out.cache, cfg, p, reader).one;
    rowShifts.assign(cfg.terminals.size() + 1, 0);
    if (cfg.newline) rowShifts[cfg.newline] = 1;
    for (std::size_t i = 0; i < actions.size(); ++i) {
      const auto& action = actions[i];
      const auto t = action.terminal;
      if (cfg.dedent && t == cfg.dedent) rowShifts[kEndOfInput] = 1;
      if (action.kind == reread) continue;
      row.direct = row.direct || action.kind == shift;
      if (t == kEndOfInput || t == cfg.newline) {
        rowShifts[t] = 1;
      } else {
        rowShifts[t] = 2;
        row.tentative = row.tentative || columns[t] != i ||
                        action.kind != shift || action.gap != kAnyGap;
      }
    }
    row.shifts = intern_row();
    return row;
  };
  using Rival = PrefixPredictions::Rival;
  // Drop only proven refusals.
  const auto next_shifts = [&](std::uint32_t stack) {
    auto& frames = out.cache.frames;
    if (frames[stack].next) return frames[stack].next;
    std::vector<std::uint32_t> states;
    for (auto at = stack; at; at = frames[at].parent) {
      states.push_back(frames[at].state);
      const auto found = out.cache.tops.find(states);
      if (found != out.cache.tops.end())
        return frames[stack].next = found->second;
    }
    const auto top = states.front();
    const auto& row = row_of(top);
    rowShifts = row.shifts->first;
    auto kept = frames[stack].size;
    if (row.tentative)
      for (std::uint16_t t = 1; t < rowShifts.size(); ++t) {
        if (rowShifts[t] != 2) continue;
        w.begin(stack, nothing);
        PackedAction step;
        if (!(w.on(t, step) && w.shift(t, step)) && w.refused())
          rowShifts[t] = 0;
        kept = std::min(kept, w.kept);
      }
    // The lexer hands a tied token on as the first of its terminals.
    for (const auto tie : p.modeTies[p.states[top].mode]) {
      const auto& terminals = p.ties[tie].terminals;
      auto& first = rowShifts[terminals.front()];
      for (const auto t : terminals) first = std::max(first, rowShifts[t]);
    }
    auto* const made = frames[stack].next = intern_row();
    if (kept) {
      states.resize(states.size() - kept + 1);
      out.cache.tops[std::move(states)] = made;
    }
    return made;
  };
  // The stack the last walk left to read the next token, 0 where unproven.
  const auto reads_on = [&](bool shifted, std::uint16_t t) {
    return shifted && w.reader(t) && !p.states[w.state()].whole ? w.stack() : 0;
  };
  // That stack once `stack` shifted `t`.
  const auto after = [&](std::uint32_t stack, std::uint16_t t) {
    if (t == cfg.indent || t == cfg.dedent) return 0u;
    w.begin(stack, nothing);
    PackedAction step;
    return reads_on(w.on(t, step) && w.shift(t, step) && !w.open(), t);
  };
  // What a reader does on each next token: one with no stack may take any.
  const auto row_under = [&](std::uint32_t stack) {
    if (stack) return next_shifts(stack);
    rowShifts.assign(cfg.terminals.size() + 1, 2);
    rowShifts[kEndOfInput] = 1;
    return intern_row();
  };
  // An open arm takes the token the others read.
  const auto mode_of = [&](const Rival& rival) -> std::uint16_t {
    return rival.open ? kSameMode
                      : p.states[out.cache.frames[rival.stack].state].mode;
  };
  const auto store_row = [&](PrefixPredictions::ShiftRows::value_type& entry) {
    const auto& shifts = entry.first;
    auto& row = entry.second.row;
    if (row == kNone) {
      row = static_cast<std::uint32_t>(out.shifts.size() / shifts.size());
      if (row > UINT16_MAX) throw Refused("too many prediction shifts");
      out.shifts.insert(out.shifts.end(), shifts.begin(), shifts.end());
    }
    return static_cast<std::uint16_t>(row);
  };
  // Adds a reader, those of one mode together.
  const auto add_arm = [&](PrefixPredictions::Look& look, std::uint16_t mode,
                           PrefixPredictions::ShiftRows::value_type& row,
                           std::size_t origin, std::uint16_t held) {
    if (!std::in_range<std::uint16_t>(origin))
      throw Refused("too many arms in a prediction cell");
    const auto at =
        std::ranges::upper_bound(look.arms, mode, {}, &PrefixArm::mode);
    look.arms.insert(
        at, {store_row(row), mode, static_cast<std::uint16_t>(origin), held});
  };
  // The rivals of an arm follow each other.
  const auto add_rival = [](std::vector<Rival>& to, const Rival& rival) {
    for (auto i = to.size(); i && to[i - 1].arm == rival.arm; --i)
      if (to[i - 1] == rival) return;
    to.push_back(rival);
  };
  const auto one_arm = [](const std::vector<Rival>& of) {
    return of.front().arm == of.back().arm;
  };
  // Two arms that may read otherwise are never told apart.
  const auto tellable = [](const std::vector<Rival>& of) {
    std::uint32_t open = kNone;
    for (const Rival& rival : of) {
      if (!rival.open) continue;
      if (open != kNone && open != rival.arm) return false;
      open = rival.arm;
    }
    return true;
  };
  // The look at the next token of `rivals`, and at those after it while
  // several arms take the same.
  const auto plan_of = [&](const std::vector<Rival>& rivals) -> PrefixPlan {
    const auto known = out.cache.plans.find(rivals);
    if (known != out.cache.plans.end()) return known->second;
    struct Node {
      std::vector<Rival> rivals;
      std::uint32_t look = kNone;
      std::vector<std::pair<std::uint16_t, std::uint32_t>> steps{};
      std::size_t unique = 0, shared = 0;
      bool direct = false, blind = false, told = false;
    };
    const Bits& every = row_under(0)->second.taken;
    std::vector<Node> nodes;
    std::map<std::vector<Rival>, std::uint32_t> places;
    const auto node_of = [&](std::vector<Rival> of) {
      const auto [place, fresh] =
          places.try_emplace(of, static_cast<std::uint32_t>(nodes.size()));
      if (fresh) {
        auto& node = nodes.emplace_back(Node{std::move(of)});
        const auto stored = out.cache.plans.find(node.rivals);
        node.told =
            stored != out.cache.plans.end() && stored->second.kind == kPlanLook;
        if (node.told) node.look = stored->second.code;
      }
      return place->second;
    };
    node_of(rivals);
    for (std::uint32_t n = 0; n < nodes.size(); ++n) {
      if (nodes[n].told) continue;
      const auto here = nodes[n].rivals;
      // The terminals some arm reads on, those several do, an open one any, and
      // those that end the look.
      const auto width = cfg.terminals.size() + 1;
      std::vector<const Bits*> rows;
      Bits read(width), arm(width), once(width), several(width), ends(width);
      for (std::size_t i = 0; i < here.size(); ++i) {
        const Rival& rival = here[i];
        if (rival.stack)
          nodes[n].direct |= row_of(out.cache.frames[rival.stack].state).direct;
        else
          nodes[n].blind = true;
        const auto& shifts = row_under(rival.stack)->second;
        rows.push_back(&shifts.taken);
        read.merge(shifts.taken);
        ends.merge(shifts.ends);
        arm.merge(rival.open ? every : shifts.taken);
        if (i + 1 < here.size() && here[i + 1].arm == rival.arm) continue;
        Bits both = once;
        several.merge(both &= arm);
        once.merge(arm);
        arm.clear();
      }
      read.remove(ends);
      several &= read;
      read.remove(several);
      nodes[n].unique = read.count();
      nodes[n].shared = several.count();
      // Readers of other modes may read other tokens.
      if (std::ranges::any_of(here, [&](const Rival& rival) {
            return mode_of(rival) != mode_of(here.front());
          }))
        ++nodes[n].unique;
      // An arm with no stack tells nothing of its next tokens.
      if (nodes[n].blind) continue;
      several.each([&](std::size_t t) {
        if (nodes.size() >= kPrefixLooks) return;
        // An open arm stays where its known reading refuses the token.
        std::vector<Rival> then;
        for (std::size_t i = 0; i < here.size(); ++i) {
          if (!here[i].open && !rows[i]->test(t)) continue;
          const auto stack =
              after(here[i].stack, static_cast<std::uint16_t>(t));
          add_rival(then,
                    {stack, here[i].arm, kNoToken, here[i].open || !stack});
        }
        // The arms that meet stay together.
        if (tellable(then) &&
            std::ranges::any_of(then, [&](const Rival& rival) {
              return rival.stack != then.front().stack;
            })) {
          const auto next = node_of(std::move(then));
          nodes[n].steps.emplace_back(t, next);
        }
      });
    }
    // Keep the steps to looks that tell arms. Before reductions, look only when
    // more terminals tell than do not, and beside an arm with no stack when the
    // others take few.
    const auto telling = [&](const Node& node) {
      return static_cast<std::size_t>(std::ranges::count_if(
          node.steps,
          [&](const auto& step) { return nodes[step.second].told; }));
    };
    for (bool changed = true; changed;) {
      changed = false;
      for (auto& node : nodes | std::views::reverse) {
        if (node.told) continue;
        const auto steps = telling(node);
        const auto rest = node.shared - steps;
        if (node.blind ? rest <= kFewTerminals * (node.rivals.size() - 1)
                       : node.unique + steps > (node.direct ? 0 : rest))
          changed = node.told = true;
      }
    }
    PrefixPlan plan;
    if (nodes.front().told) {
      std::vector<std::uint32_t> kept{0};
      std::vector<bool> seen(nodes.size());
      seen[0] = true;
      for (std::size_t i = 0; i < kept.size(); ++i)
        for (const auto& [t, next] : nodes[kept[i]].steps)
          if (nodes[next].told && nodes[next].look == kNone && !seen[next]) {
            seen[next] = true;
            kept.push_back(next);
          }
      // Number them first: a step may lead back.
      for (const auto n : kept) {
        nodes[n].look = static_cast<std::uint32_t>(out.looks.size());
        out.looks.emplace_back();
        out.cache.plans[nodes[n].rivals] = {nodes[n].look, kPlanLook};
      }
      for (const auto n : kept) {
        auto& look = out.looks[nodes[n].look];
        for (const auto& rival : nodes[n].rivals)
          add_arm(look, mode_of(rival),
                  *row_under(rival.open ? 0 : rival.stack), rival.arm,
                  rival.held);
        for (const auto& [t, next] : nodes[n].steps)
          if (nodes[next].told) look.steps.emplace_back(t, nodes[next].look);
      }
      plan = {nodes.front().look, kPlanLook};
    }
    out.cache.plans[rivals] = plan;
    return plan;
  };
  struct Branch {
    std::uint32_t head, below;
    std::span<const PackedAction> actions;
  };
  std::vector<Branch> pending;
  VisitMarks forks;
  w.push(state);
  const auto cellStack = w.stack();
  // The plan under the known states. `needed` receives the depth of a state
  // that has to be known too.
  const auto plan_under = [&](std::uint32_t& needed) -> PrefixPlan {
    if (rereads) {
      // The stack takes the token where one action's walk shifts it and the
      // others' are refused; none of them where every walk is refused.
      auto taker = static_cast<std::uint32_t>(actions.size()) - 1;
      for (std::uint32_t a = 0; a + 1 < actions.size(); ++a) {
        w.begin(cellStack, under);
        const bool shifts = w.shift(terminal, actions[a]);
        if (!shifts && w.refused()) continue;
        if (!shifts) needed = w.missing;
        if (!shifts || w.tested || taker + 1 != actions.size()) return {};
        taker = a;
      }
      return {taker, kPlanArm};
    }
    // The stacks each action's walks read the next token with, through every
    // split on the held one. A refused walk leaves the split; one that stops
    // unproven is open.
    std::vector<Rival> rivals;
    for (std::uint32_t a = 0; a < actions.size(); ++a) {
      const auto t = actions[a].terminal;
      const auto held = tied ? t : kNoToken;
      w.begin(cellStack, under);
      forks.next();
      pending.assign(1, {cellStack, 0, actions.subspan(a, 1)});
      while (!pending.empty()) {
        const auto [head, below, choices] = pending.back();
        pending.pop_back();
        for (const auto& action : choices) {
          w.resume(head, below);
          w.doubted = from.doubts(t);
          const auto stack = reads_on(w.shift(t, action), t);
          if ((needed = w.missing)) return {};
          if (!stack && w.refused()) continue;
          const auto nested = stack || w.tested
                                  ? std::span<const PackedAction>{}
                                  : w.stopped_fork(t);
          if (nested.empty() || !forks.first(w.state()))
            add_rival(rivals, {stack, a, held, !stack || w.open()});
          else
            pending.push_back({w.stack(), w.below, nested});
        }
      }
    }
    if (rivals.empty() || !tellable(rivals)) return {};
    if (one_arm(rivals)) return {rivals.front().arm, kPlanArm};
    return plan_of(rivals);
  };
  const auto way_of = [&](PrefixPredictions::Decision decision) {
    return out.ways
        .try_emplace(std::move(decision),
                     static_cast<std::uint32_t>(out.ways.size()))
        .first->second;
  };
  // Reads one more state wherever a plan needs it.
  std::size_t left = kDeepContexts;
  const auto decide = [&](const auto& self) -> PrefixPlan {
    std::uint32_t needed = 0;
    const PrefixPlan plan = plan_under(needed);
    if (needed == 0) return plan;
    const auto over = under.lower_bound(needed);
    const auto above =
        over == under.begin()
            ? std::pair{0u, state}
            : std::pair<std::uint32_t, std::uint32_t>(*std::prev(over));
    const bool nearest = under.empty();
    const auto sources = out.ancestors(above.second, needed - above.first,
                                       nearest ? p.states.size() : left);
    if (!nearest) left -= sources.size();
    PrefixPredictions::Decision decision{.depth = needed};
    // The plan most states take stands for all; the others are listed.
    std::map<PrefixPlan, std::size_t> taken;
    for (const auto source : sources) {
      under[needed] = source;
      decision.contexts.emplace_back(source, self(self));
      ++taken[decision.contexts.back().second];
    }
    under.erase(needed);
    if (taken.empty()) return {};
    decision.fallback = std::ranges::max_element(taken, {}, [](const auto& t) {
                          return t.second;
                        })->first;
    if (taken.size() == 1) return decision.fallback;
    std::erase_if(decision.contexts, [&](const auto& context) {
      return context.second == decision.fallback;
    });
    return {way_of(std::move(decision)), kPlanWay};
  };
  const PrefixPlan plan = decide(decide);
  if (plan.kind == kPlanWay)
    out.cells[cell] = plan.code;
  else if (plan.kind != kPlanNone)
    out.cells[cell] = way_of({.fallback = plan});
}

// Each distinct row occupies one slice; callers index from its offset.
template <class T>
static std::vector<std::uint32_t> pack_rows(std::vector<T>& table,
                                            std::size_t width) {
  std::unordered_map<std::string_view, std::uint32_t> known;
  std::vector<T> packed;
  std::vector<std::uint32_t> offsets;
  for (std::size_t i = 0; i < table.size(); i += width) {
    const T* row = table.data() + i;
    const auto [where, fresh] = known.try_emplace(
        std::string_view(reinterpret_cast<const char*>(row), width * sizeof(T)),
        static_cast<std::uint32_t>(packed.size()));
    if (fresh) packed.insert(packed.end(), row, row + width);
    offsets.push_back(where->second);
  }
  table.swap(packed);
  return offsets;
}

// The rows of an automaton as `LexBlocks` reads them, and the numbers of their
// blocks.
static std::vector<std::uint16_t> pack_blocks(std::vector<std::uint16_t>& table,
                                              std::size_t width) {
  if (width == 0) return {};
  const std::size_t full =
      LexBlocks::count(static_cast<std::uint32_t>(width)) * LexBlocks::kWidth;
  std::vector<std::uint16_t> filled(table.size() / width * full);
  for (std::size_t i = 0; i < table.size(); ++i)
    filled[i / width * full + i % width] = table[i];
  table.swap(filled);
  std::vector<std::uint16_t> numbers;
  for (const auto offset : pack_rows(table, LexBlocks::kWidth))
    numbers.push_back(block_number(offset));
  return numbers;
}

std::vector<std::uint32_t> Packed::unitWords(
    std::vector<std::uint32_t>& number) const {
  constexpr auto width = 1u << Tables::unitBits;
  number.assign(hops.size(), 0);
  if (hops.size() <= 1) return {};
  std::vector<std::uint32_t> depth(hops.size());
  for (std::uint32_t i = 1; i < depth.size(); ++i)
    depth[i] = depth[hops[i].outer] + 1;
  for (const auto& state : states)
    for (const auto& action : state.actions)
      if (action.hops) number[action.hops] = kNone;
  for (const auto& sites : gotos)
    for (const auto& site : sites)
      if (site.hops) number[site.hops] = kNone;
  // Each round packs one block per full prefix or required end. The
  // next round indexes these blocks through the same outer prefixes.
  std::vector<std::uint32_t> units{0};
  std::vector<Packed::Unit> owned;
  std::span<const Packed::Unit> level = hops;
  const auto deepest = std::ranges::max(depth);
  for (unsigned shift = 0;; shift += Tables::unitBits) {
    const bool last = ((deepest - 1) >> shift) < width;
    std::vector<Packed::Unit> next(last ? 0 : level.size());
    for (std::uint32_t i = 1; i < level.size(); ++i) {
      const auto count = (((depth[i] - 1) >> shift) % width) + 1;
      if (!level[i].production || (!number[i] && (last || count != width)))
        continue;
      if (last) {
        number[i] = static_cast<std::uint32_t>(units.size());
        units.push_back(depth[i]);
      }
      const auto at = units.size();
      if (at > kNone - count)
        throw Refused("the grammar takes too many unit reductions");
      units.resize(at + count);
      auto from = i;
      for (auto j = count; j-- > 0; from = level[from].outer)
        units[at + j] = level[from].production;
      if (!last) next[i] = {from, static_cast<std::uint32_t>(at)};
    }
    if (last) {
      units[0] = shift;
      break;
    }
    owned = std::move(next);
    level = owned;
  }
  return units;
}

static Packed pack_tables(Cfg& cfg, LexDfa& dfa, const LexRivals& rivals,
                          const LrAutomaton& automaton) {
  // A token is some text: the lexer's start ends none.
  if (dfa.acceptSet[1] != 0)
    throw Refused(cfg.terminals[dfa.endings(1).front().term].name +
                  " reads no text");
  Packed out;
  if (!dfa.matcher.entries.empty()) {
    out.firstClasses.assign(cfg.terminals.size(), Bits(dfa.nclasses));
    for (unsigned c = 0; c < dfa.nclasses; ++c)
      dfa.reach[dfa.next[dfa.nclasses + c]].each(
          [&](auto t) { out.firstClasses[t].set(c); });
  }
  std::vector<bool> pattern(cfg.terminals.size());
  std::vector<bool> afterLine;
  if (cfg.indent || cfg.dedent) {
    out.endsLine = Bits(cfg.terminals.size());
    if (cfg.dedent) out.endsLine.set(cfg.dedent);
    afterLine.resize(dfa.acceptSets.size());
    for (std::size_t s = 1; s < dfa.nstates(); ++s)
      for (const unsigned char c : {'\n', '\r'}) {
        const auto next = dfa.next[s * dfa.nclasses + dfa.classOf[c]];
        afterLine[dfa.acceptSet[next]] = true;
      }
  }
  out.mixed.resize(cfg.terminals.size());
  for (std::size_t i = 0; i < dfa.acceptSets.size(); ++i)
    for (const LexAccept& a : dfa.acceptSets[i]) {
      // Backtracking and matchers can move the token end away from the DFA
      // transition.
      if (!afterLine.empty() &&
          (afterLine[i] || a.back || a.guard == LexTest::match))
        out.endsLine.set(a.term);
      if (a.literal)
        out.mixed[a.term] = true;
      else
        pattern[a.term] = true;
    }
  // The slot past the terminals is for unmatched text and has rank zero.
  out.terminalRank.resize(cfg.terminals.size() + 1);
  for (std::size_t t = 0; t < cfg.terminals.size(); ++t) {
    const Terminal& term = cfg.terminals[t];
    const bool literal = term.literal() || (out.mixed[t] && !pattern[t]);
    out.terminalRank[t] = lexical_rank(term.trivia, literal);
    out.mixed[t] = out.mixed[t] && (out.terminalRank[t] & 1);
  }
  word_class(rivals.word, out);
  RunSets runs(out.runBytes);
  out.lexRun = runs_of(dfa, runs, [](const LexAccept&) { return true; });
  out.matchRun = runs_of(dfa.matcher, runs, [&](const LexAccept& a) {
    return dfa.matcher.exits[a.term].action == MatchAction::end;
  });
  std::vector<Bits> gaps;
  const std::vector<bool> reduced = reached_states(cfg, automaton, out, gaps);
  stamped_elements(cfg, record_closes(cfg, reduced, out), out);

  Bits checked(cfg.terminals.size());
  for (const auto& [t, peers] : rivals.guarded) {
    checked.set(t);
    checked.merge(peers);
  }
  out.solo.assign(cfg.terminals.size(), kNoMode);
  {
    lexer_modes(cfg, dfa, rivals.takes, out, gaps, checked);
    std::vector<std::vector<std::uint16_t>> endsOf(cfg.terminals.size());
    for (std::size_t s = 1; s < dfa.nstates(); ++s)
      for (const auto& a : dfa.endings(s)) endsOf[a.term].push_back(s);
    mode_wins(cfg, dfa, rivals.guarded, out, endsOf);
    out.paths = std::move(dfa.paths);
    first_bytes(cfg, dfa, runs, out, endsOf);
  }
  dfa.predecessors.clear();
  dropped_bytes(cfg, dfa, out);
  terminal_sets(cfg, dfa, out);
  out.matcher = std::move(dfa.matcher);
  out.matchNext = std::move(out.matcher.next);
  out.matchBlocks = pack_blocks(out.matchNext, out.matcher.nclasses);
  out.monitors = std::move(dfa.monitors);
  // The automaton itself, as the runtime walks it.
  out.byteClass = dfa.classOf;
  out.lexClassCount = static_cast<std::uint16_t>(dfa.nclasses);
  out.lexNext = std::move(dfa.next);
  out.nextBlocks = pack_blocks(out.lexNext, out.lexClassCount);
  out.onwardOf = pack_rows(out.lexOnward, out.onwardRow);
  out.lexAccept = std::move(dfa.acceptSet);
  out.acceptSets = std::move(dfa.acceptSets);
  return out;
}

Packed pack(Cfg& cfg, LexDfa dfa, const LexRivals& rivals, bool lalr) {
  std::vector<bool> kept;
  for (;;) {
    const auto lr = build_lr1(cfg, rivals.takes, lalr, kept);
    try {
      return pack_tables(cfg, dfa, rivals, lr);
    } catch (const MixedScopes& conflict) {
      if (std::ranges::all_of(cfg.passed, [](auto p) { return p == kNone; }))
        throw;
      // Restore frames skipped where these scopes meet. A conflict inherited
      // from another state may require the ordinary LR automaton.
      if (kept.empty()) {
        kept.resize(cfg.nonterminals);
        for (const auto& state : lr.states)
          if (Bits::same_within(state.scopes, conflict.scopes, conflict.scopes))
            for (const auto& [nt, to] : state.gotos)
              if (cfg.passed[nt] != kNone) kept[nt] = true;
        if (std::ranges::any_of(kept, [](bool keep) { return keep; })) continue;
      }
      kept.assign(cfg.nonterminals, true);
    }
  }
}

}  // namespace cursiv::engine::gen
