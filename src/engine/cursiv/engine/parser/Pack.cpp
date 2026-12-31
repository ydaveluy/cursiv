#include "cursiv/engine/parser/Pack.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#include "cursiv/engine/grammar/StatePartition.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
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

void remember_fusion(Cfg& cfg, Packed& out, std::uint32_t outer,
                     std::uint32_t inner) {
  const auto [it, fresh] = out.fused.try_emplace({outer, inner});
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
        remember_fusion(cfg, out, take, child);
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
    order[p] =
        static_cast<std::uint32_t>(rank) << Tables::kOrderShift |
        (turn == Production::PrefixTurn::reads ? Tables::kReadsPrefix : 0) |
        (led ? Tables::kTurn | Tables::kBeforeRule : 0);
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
        order[p] = (turns[p] ? turned++ : bases++) << Tables::kOrderShift |
                   Tables::kLeftRecursive | (turns[p] ? Tables::kTurn : 0);
    }
  };
  for (const bool called : {true, false})
    for (std::uint32_t nt = 0; nt < nnts; ++nt)
      if (loop[nt] && !seen[nt] && outside[nt] == called) visit(nt);
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (nested[cfg.productions[p].lhs]) order[p] |= Tables::kBeforeRule;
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

// A token shifted under several scopes needs one policy for its trivia.
void check_policy(const Cfg& cfg, const Bits& scopes, std::uint16_t shift) {
  const Region* first = nullptr;
  scopes.each([&](std::size_t r) {
    const Region& region = cfg.regions[r];
    if (first && region.trivia() != first->trivia())
      throw MixedScopes(scopes, "the trivia before " +
                                    cfg.terminals[shift].name +
                                    " could follow either setting");
    first = &region;
  });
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
  const std::size_t stacked = automaton.stacked;
  std::vector<std::uint32_t> unit(stacked, kNone);
  for (std::size_t s = 0; s < stacked; ++s) {
    const LrState& state = automaton.states[s];
    if (!state.gotos.empty() || !state.shifts.empty() ||
        state.reduces.size() != 1 || !state.barred.empty())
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
  // Where the units past a goto lead, and which they are.
  struct Suffix {
    std::uint32_t target = kNone, chain = 0;
  };
  std::vector<std::vector<Suffix>> suffixes(stacked);
  std::vector<std::pair<std::uint32_t, Suffix*>> taken;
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
      chain = out.chained(chain, p);
    }
    for (auto at = chain; at != 0; at = out.hops[at].outer)
      entry = cfg.fuse(entry, cfg.productions[out.hops[at].production].entry);
    return Hop{to, entry, chain};
  };

  // The states reached and what each does, numbered as the automaton has
  // them. A goto is followed once a reached state reduces a production of
  // its nonterminal: no other is ever taken.
  std::vector<PackedState> states(nstates);
  for (std::uint32_t s = 0; s < stacked; ++s) states[s].root = s;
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
    std::vector<Bits> scopes(stacked),
        reducedUnder(nnts, Bits(cfg.regions.size()));
    Bits added;
    std::vector<std::uint32_t> todo;
    for (std::uint32_t s = 0; s < stacked; ++s) {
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
  refuse_empty_cycles(cfg, automaton.nullable);
  out.yields = std::move(needs.yields);
  for (std::size_t s = 0; s < stacked; ++s)
    states[s].kernel = std::move(needs.kernels[s]);
  InsertOrder order(cfg, automaton, needs);
  out.order = election_order(cfg, needs.turns);
  Bits acted(cfg.terminals.size());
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
      state.lr = &from;
      // A token or the end of the text read under scopes that pass less than
      // some lexer does stands after their trivia alone: its gap is read again
      // with that trivia and with a token it may spell.
      const auto own_of = [&](const Bits* governed,
                              std::uint16_t shift) -> std::optional<Bits> {
        if (!scoped || !governed) return std::nullopt;
        if (shift != kNoToken) check_policy(cfg, *governed, shift);
        const Bits own = trivia_of(cfg, *governed);
        if (Bits more = passed[state.root]; !more.remove(own).any())
          return std::nullopt;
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
        const Hop site = hop(state.root, to, cfg.terminals[terminal].entry);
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
        // A text read again goes back to the text once a reduction took it.
        bool gives = s >= stacked;
        bool names = false;
        if (kind == PackedAction::Kind::reduce &&
            cfg.productions[prod].tested()) {
          testScope.clear();
          testScope.set(cfg.productions[prod].region);
          under = &testScope;
          // A token its tests name, or one the state read past trivia that is
          // text to a condition.
          const bool past = own_of(under, kNoToken).has_value();
          for (const Test& test : cfg.productions[prod].tests) {
            names = names || test.rereads();
            gives = gives || (past && test.condition != 0);
          }
        }
        const std::uint16_t gap =
            la.test(kEndOfInput)
                ? gap_of(own_of(under, kEndOfInput), kEndOfInput)
                : kAnyGap;
        const std::uint32_t frames = from.height(cfg, prod);
        la.each([&](std::size_t t) {
          const auto rest = std::ranges::lower_bound(from.rests, t, {},
                                                     &LrState::Rest::terminal);
          const bool returns = rest != from.rests.end() &&
                               rest->terminal == t && rest->state == kNone;
          state.actions.push_back(
              {static_cast<std::uint16_t>(t), kind, prod, kNone, 0,
               t == kEndOfInput ? gap : kAnyGap, frames,
               gives || returns || (names && t != kEndOfInput)});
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
        return a.implies(cfg);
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
      // The text of a token the stack may refuse is read again after them.
      std::vector<PackedAction> again;
      for (const LrState::Rest& rest : from.rests) {
        if (rest.state == kNone) continue;
        states[rest.state].root = state.root;
        visit(rest.state);
        for (PackedAction action : state.on(rest.terminal))
          if (action.kind == PackedAction::Kind::reduce &&
              std::ranges::binary_search(rest.again, action.value)) {
            action.gives = action.again = true;
            again.push_back(action);
          }
        again.push_back({.terminal = rest.terminal,
                         .kind = PackedAction::Kind::reread,
                         .value = rest.state,
                         .again = true,
                         .settled = rest.settled});
      }
      state.actions.insert(state.actions.end(), again.begin(), again.end());
      std::ranges::stable_sort(state.actions, {}, &PackedAction::terminal);
      if (s >= stacked) continue;
      // A state that reduces alone reads no token.
      if (const std::uint32_t lone = reduced_alone(cfg, from);
          lone != kNone && !cfg.productions[lone].tested()) {
        state.reduce = lone;
        state.height = from.height(cfg, lone);
        state.actions.clear();
      }
      // A condition read whole holds whatever token follows: its state reads
      // none.
      state.whole = from.shifts.empty() && from.reduces.size() == 1 &&
                    from.barred.empty() && from.reduces.front().first != 0 &&
                    cfg.productions[from.reduces.front().first].start &&
                    !cfg.productions[from.reduces.front().first].tested();
      // The terminals a repair may insert.
      acted.clear();
      for (const PackedAction& action : state.actions)
        if (action.terminal != kEndOfInput) acted.set(action.terminal);
      if (acted.any()) order.of(s, acted, state.inserts);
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
    out.rests.resize(static_cast<std::size_t>(
        std::ranges::count(reached | std::views::take(stacked), true)));
    for (std::size_t s = nstates; s-- > 0;) {
      if (!reached[s]) continue;
      PackedState& state = out.states[number[s]] = std::move(states[s]);
      state.root = number[state.root];
      for (PackedAction& action : state.actions)
        if (action.kind == PackedAction::Kind::shift ||
            action.kind == PackedAction::Kind::reread)
          action.value = number[action.value];
      if (s >= stacked) out.rests[state.root] = number[s];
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
  out.records.resize(cfg.productions.size());
  for (std::uint32_t p = 1; p < cfg.productions.size(); ++p) {
    if (!reduced[p]) continue;
    const std::uint32_t own = cfg.productions[p].entry;
    for (const std::uint32_t site : out.siteEntries[cfg.productions[p].lhs]) {
      const std::uint32_t record = cfg.fuse(own, site);
      out.records[p].push_back(record);
      if (record == kNone) continue;
      stamped.insert(record);
      for (const std::uint32_t child : children[p])
        remember_fusion(cfg, out, record, child);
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
  // Those that write a member and no more, put off; those with other tree
  // actions; then those with none.
  const auto deferred = [&](std::uint32_t e) {
    const std::uint32_t step = cfg.entries[e].step;
    return cfg.stepBefore(step) == kNone && !cfg.entries[step].held &&
           writes_member(cfg.rows[cfg.entries[step].action]->kind);
  };
  std::vector<std::uint32_t> order(stamped.begin(), stamped.end());
  const auto end = std::stable_partition(
      order.begin(), order.end(),
      [&](auto e) { return cfg.entries[e].step != kNone; });
  out.deferred = static_cast<std::size_t>(
      std::stable_partition(order.begin(), end, deferred) - order.begin());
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
  for (const PackedState& state : out.stacked()) {
    follow.clear();
    for (const PackedAction& action : state.actions)
      follow.set(action.terminal);
    out.followOf.push_back(set_of(follow));
    const auto kernel = kernels.number(state.kernel);
    if (kernel > 0xFFFF) throw Refused("the grammar has too many kernels");
    out.kernelOf.push_back(static_cast<std::uint16_t>(kernel - 1));
  }
  out.kernelAt = kernels.offsets();
  Bits ends(cfg.terminals.size()), holds(cfg.terminals.size());
  for (std::size_t t = 1; t < cfg.terminals.size(); ++t) {
    if (cfg.terminals[t].endsLine()) ends.set(t);
    if (cfg.terminals[t].newlineIn) holds.set(t);
  }
  if (ends.any()) out.lines = set_of(ends);
  if (holds.any()) out.newlineIn = set_of(holds);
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

// Per state, the terminals that end in it, wherever that is told.
std::vector<Bits> ends_in(const LexDfa& dfa, std::size_t nterms) {
  std::vector<Bits> ends(dfa.nstates(), Bits(nterms));
  for (std::size_t s = 1; s < dfa.nstates(); ++s)
    for (const LexAccept& a : dfa.endings(s))
      if (a.back == 0) ends[s].set(a.term);
  each_late_end(
      dfa, [&](std::uint16_t term, bool, unsigned left, const auto& states) {
        if (left != 0) return;
        for (const auto s : states) ends[s].set(term);
      });
  return ends;
}

// Per state, the terminals `ends` holds there or past it.
std::vector<Bits> ends_onward(const LexDfa& dfa, std::vector<Bits> ends) {
  Worklist ended(dfa.nstates());
  ended.all();
  while (!ended.empty()) {
    const auto s = ended.take();
    for (const auto from : dfa.predecessors[s])
      if (ends[from].merge(ends[s])) ended.add(from);
  }
  return ends;
}

// Intern the modes for states, gaps and tests.
void lexer_modes(Cfg& cfg, const LexDfa& dfa, Packed& out,
                 const std::vector<Bits>& gaps) {
  const std::size_t nterms = cfg.terminals.size();
  Bits passed(nterms);
  for (std::size_t t = 1; t < nterms; ++t)
    if (cfg.terminals[t].trivia != Trivia::none) passed.set(t);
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
  for (PackedState& state : out.states) {
    if (state.reduce != kNone) continue;
    // The end of input is no token of the lexer's: it tells no mode apart.
    // A state passes the trivia of the scopes its tokens are read under.
    Bits read = trivia_of(cfg, state.lr->scopes);
    // The others it reads give way to its own.
    read.merge(state.lr->own(cfg));
    read.reset(kEndOfInput);
    Bits named(nterms);
    for (const std::uint16_t terminal : state.lr->named) named.set(terminal);
    const bool bracketLine =
        lines && !read.test(cfg.newline) && !named.test(cfg.newline);
    // A state that reads line ends as an operator's needs no other terminal.
    const bool ownLine =
        std::ranges::any_of(state.actions, [&](const PackedAction& a) {
          return cfg.terminals[a.terminal].endsLine() && read.test(a.terminal);
        });
    if (lines && !yields && !ownLine) read.set(cfg.newline);
    if (lines && yields && !ownLine) named.set(cfg.newline);
    named.remove(read);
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
    trivia_shadows(cfg, state.lr->scopes).each([&](std::size_t t) {
      if (!read.test(t) && !std::ranges::binary_search(
                               state.actions, static_cast<std::uint16_t>(t), {},
                               &PackedAction::terminal))
        state.passes.push_back(static_cast<std::uint16_t>(t));
    });
    state.mode = intern(std::move(read), std::move(named));
  }
  // What a fault is read with: under each scope, its trivia and what the states
  // that read one text there shift, or every terminal in a grammar of one
  // scope. Those that hold blanks, `texts`, are left out.
  const std::size_t nregions = cfg.regions.size(), nstates = out.states.size();
  const std::vector<Bits> ends = ends_in(dfa, nterms);
  const std::vector<Bits> onward = ends_onward(dfa, ends);
  std::vector<Bits> texts;
  for (const Region& scope : cfg.regions) {
    Bits trivia(nterms), shadows(nterms);
    for (const std::uint16_t t : scope.ignored) trivia.set(t);
    for (const std::uint16_t t : scope.hidden) trivia.set(t);
    for (const std::uint16_t t : scope.shadows) shadows.set(t);
    Bits& text = texts.emplace_back(nterms);
    std::vector<std::size_t> blanks;
    for (unsigned b = 0; b < 0x80; ++b) {
      const std::size_t c = dfa.classOf[b];
      const auto begun = dfa.next[dfa.nclasses + c];
      if (std::ranges::find(blanks, c) != blanks.end() ||
          std::ranges::none_of(dfa.endings(begun), [&](const LexAccept& a) {
            return a.guard == LexTest::none && trivia.test(a.term);
          }))
        continue;
      blanks.push_back(c);
      text.merge(dfa.reach[begun]);
    }
    text &= shadows;
    // One that ends again right past a blank, or goes on past one from each of
    // its ends.
    Bits again(nterms), past(nterms), whole(nterms);
    for (std::size_t s = 2; s < dfa.nstates(); ++s)
      ends[s].each([&](std::size_t t) {
        bool on = false;
        for (const std::size_t c : blanks) {
          const auto to = dfa.next[s * dfa.nclasses + c];
          if (ends[to].test(t)) again.set(t);
          on = on || onward[to].test(t);
        }
        (on ? past : whole).set(t);
      });
    past.each([&](std::size_t t) {
      if (cfg.terminals[t].trivia == Trivia::none &&
          (again.test(t) || !whole.test(t)))
        text.set(t);
    });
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
      out.states[a].lr->scopes.each([&](std::size_t r) {
        if (out.states[b].lr->scopes.test(r))
          place[r * nstates + place_of(r, a)] = place_of(r, b);
      });
    };
    for (std::uint32_t s = 0; s < nstates; ++s) {
      join(s, out.states[s].root);
      for (const PackedAction& action : out.states[s].actions)
        if (action.kind == PackedAction::Kind::shift) join(s, action.value);
    }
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
        state.lr->scopes.each([&](std::size_t r) {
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
}

// Fills `shared`, `alike` and `behind` of `out`. Per DFA state, `late` lists
// the tokens told past their end that end there, `matching` those the matcher
// may read.
void shared_texts(const Cfg& cfg, const LexDfa& dfa,
                  std::map<std::uint16_t, std::vector<LexAccept>> late,
                  const std::vector<Bits>& matching, LexRivals& out) {
  const auto n = cfg.terminals.size();
  std::array<Bits, 4> ranked;
  ranked.fill(Bits(n));
  std::map<std::pair<Bits, Bits>, std::uint32_t> numbers;
  const auto number = [&](const Bits& one, const Bits& other) {
    const auto [known, fresh] = numbers.try_emplace(
        {one, other}, static_cast<std::uint32_t>(out.shared.size()));
    if (fresh) out.shared.push_back({one, other});
    return known->second;
  };
  // The numbers of the terminals that rank alike among `ends`.
  const auto group = [&](const auto& ends) {
    std::array<Bits, 4> groups;
    groups.fill(Bits(n));
    for (const LexAccept& a : ends) {
      const auto rank = lexical_rank(cfg.terminals[a.term].trivia, a.literal);
      ranked[rank].set(a.term);
      if (a.guard != LexTest::match && a.back == 0) groups[rank].set(a.term);
    }
    // A lexer tells the first in this order, the ends that ask something first.
    std::array<Bits, 4> after;
    after.fill(Bits(n));
    for (const bool asks : {false, true})
      for (const LexAccept& a : std::views::reverse(ends)) {
        if (a.guard == LexTest::match || a.back != 0 ||
            (a.guard != LexTest::none) != asks)
          continue;
        const auto rank = lexical_rank(cfg.terminals[a.term].trivia, a.literal);
        out.behind[a.term].merge(after[rank]);
        after[rank].set(a.term);
      }
    std::vector<std::uint32_t> made;
    for (const Bits& terms : groups)
      if (terms.count() > 1) made.push_back(number(terms, terms));
    return made;
  };
  std::vector<std::vector<std::uint32_t>> ofSet;
  for (const auto& ends : dfa.acceptSets) ofSet.push_back(group(ends));
  std::vector<std::vector<std::uint32_t>> at(dfa.nstates());
  for (std::size_t s = 1; s < dfa.nstates(); ++s)
    at[s] = ofSet[dfa.acceptSet[s]];
  for (auto& [there, ends] : late) {
    for (const LexAccept& a : dfa.endings(there))
      if (a.back == 0) ends.push_back(a);
    for (const std::uint32_t k : group(ends)) {
      at[there].push_back(k);
      const Bits& terms = out.shared[k].one;
      terms.each([&](std::size_t t) { out.behind[t].merge(terms); });
    }
  }
  // Where the matcher may read a terminal, it may end as any that ends there.
  for (std::uint32_t s = 1; s < dfa.nstates(); ++s) {
    if (!matching[s].any()) continue;
    Bits ends = matching[s];
    for (const LexAccept& a : dfa.endings(s)) ends.set(a.term);
    for (Bits rivals : ranked) {
      rivals &= ends;
      Bits matched = rivals;
      matched &= matching[s];
      if (!matched.any() || rivals.count() < 2) continue;
      at[s].push_back(number(matched, rivals));
      rivals.each([&](std::size_t t) {
        out.behind[t].merge(matched.test(t) ? rivals : matched);
      });
    }
  }
  for (const auto& [one, other, bytes] : out.shared) {
    one.each([&](std::size_t t) { out.alike[t].merge(other); });
    other.each([&](std::size_t t) { out.alike[t].merge(one); });
  }
  // Two of them begin with one byte. Past a first byte the matcher reads on
  // from, any may follow.
  std::vector<Bits> ends(dfa.nstates(), Bits(out.shared.size()));
  for (std::size_t s = 1; s < dfa.nstates(); ++s)
    for (const auto k : at[s]) ends[s].set(k);
  const std::vector<Bits> onward = ends_onward(dfa, ends);
  std::vector<Bits> first(dfa.nclasses), second(dfa.nclasses, ends[0]);
  std::vector<Bits> begun(n, Bits(n));
  for (std::size_t c = 0; c < dfa.nclasses; ++c) {
    const std::size_t s = dfa.next[dfa.nclasses + c];
    const Bits& reach = dfa.reach[s];
    reach.each([&](std::size_t t) { begun[t].merge(reach); });
    first[c] = onward[s];
    for (std::size_t d = 0; d < dfa.nclasses; ++d)
      second[d].merge(matching[s].any()
                          ? onward[s]
                          : onward[dfa.next[s * dfa.nclasses + d]]);
  }
  for (unsigned b = 0; b < 256; ++b) {
    const auto c = dfa.classOf[b];
    first[c].each([&](std::size_t k) { out.shared[k].bytes[0].add(b); });
    second[c].each([&](std::size_t k) { out.shared[k].bytes[1].add(b); });
  }
  for (std::size_t t = 0; t < n; ++t) {
    out.alike[t] &= begun[t];
    out.alike[t].reset(t);
    out.behind[t] &= out.alike[t];
  }
}

// The number of the block of an automaton's rows at `offset`.
static std::uint16_t block_number(std::uint32_t offset) {
  if (offset / LexBlocks::kWidth > UINT16_MAX)
    throw Refused("the lexer has too many states");
  return static_cast<std::uint16_t>(offset / LexBlocks::kWidth);
}

// Follows the tokens in hand from the reductions that leave them to the states
// their gotos enter.
void handed_tokens(const Cfg& cfg, Packed& out) {
  const Bits none(cfg.terminals.size());
  for (PackedState& state : out.states) state.handed = none;
  // Per nonterminal the tokens its reductions leave; those that grew, and the
  // states whose tokens did.
  std::vector<Bits> left(out.gotos.size(), none);
  Worklist grown(left.size()), states(out.states.size());
  const auto hand = [&](std::uint32_t state, const Bits& tokens) {
    if (out.states[state].handed.merge(tokens)) states.add(state);
  };
  const auto leave = [&](std::uint32_t production, const Bits& tokens) {
    const Production& made = cfg.productions[production];
    if (production != 0 && !made.start && left[made.lhs].merge(tokens))
      grown.add(made.lhs);
  };
  // A token the state does not act on stays in hand where a terminal tied with
  // it is reduced on.
  const auto reduce = [&](const PackedState& state) {
    if (state.reduce != kNone) return leave(state.reduce, state.handed);
    Bits idle = state.handed;
    for (const PackedAction& a : state.actions) idle.reset(a.terminal);
    for (const auto& [production, ahead] : state.lr->reduces) {
      Bits tokens = ahead;
      idle.each([&](std::size_t t) {
        if (out.rivals.alike[t].intersects(ahead)) tokens.set(t);
      });
      leave(production, tokens);
    }
  };
  states.all();
  while (!states.empty() || !grown.empty()) {
    if (!states.empty()) {
      reduce(out.states[states.take()]);
      continue;
    }
    const std::uint32_t nt = grown.take();
    for (const PackedGoto& site : out.gotos[nt]) hand(site.target, left[nt]);
  }
}

// Ties each terminal with the others a mode reads on some text of it, where
// one mode reads both.
void mode_ties(Packed& out) {
  Interned<std::vector<std::vector<std::uint16_t>>> known(out.ties);
  std::vector<bool> reads(out.modeCount());
  std::vector<Bits> met(out.rivals.alike.size(), Bits(out.rivals.alike.size()));
  std::vector<Bits> inHand = out.modeTerminals;
  for (const PackedState& state : out.states)
    if (state.reduce == kNone) {
      inHand[state.mode].merge(state.handed);
      if (reads[state.mode]) continue;
      reads[state.mode] = true;
      const Bits& both = out.modeTerminals[state.mode];
      both.each([&](std::size_t t) {
        if (out.rivals.alike[t].any()) met[t].merge(both);
      });
    }
  out.modeTies.resize(out.modeCount());
  std::vector<std::uint16_t> tied;
  for (std::uint16_t mode = 0; mode < out.modeCount(); ++mode) {
    if (!reads[mode]) continue;
    const Bits& named = out.modeNamed[mode];
    inHand[mode].each([&](std::uint16_t held) {
      tied.assign(1, held);
      out.rivals.alike[held].each([&](std::uint16_t t) {
        if (out.modeTerminals[mode].test(t) && met[held].test(t) &&
            (named.test(held) || !named.test(t)))
          tied.push_back(t);
      });
      if (tied.size() == 1) return;
      std::ranges::sort(tied);
      out.modeTies[mode].emplace_back(held, known.at({tied}));
    });
  }
}

// How each set of terminals ending together reads in each mode: a row per
// mode, the terminal itself where nothing more is asked.
void mode_wins(const Cfg& cfg, const LexDfa& dfa, Packed& out,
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
  // Longer first; then what the parse reads over what only tests name, a
  // token over trivia, a literal over a pattern.
  const auto rank = [&](std::uint16_t mode, const LexAccept& a) {
    return std::tuple(a.back, out.modeNamed[mode].test(a.term),
                      lexical_rank(cfg.terminals[a.term].trivia, a.literal));
  };
  // The terminals ending together: `read`, in reading order by rank, a tested
  // one first among equals, trivia after a keyword that cuts it; and `matched`,
  // left to the matcher.
  std::vector<LexAccept> read, matched;
  std::vector<std::size_t> chain;
  for (std::uint16_t mode = 0; mode < out.modeCount(); ++mode) {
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
      r.literal = a.literal && (out.terminalRank[a.term] & 1) != 0;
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
        const bool after = cut &&
                           cfg.terminals[a.term].trivia != Trivia::none &&
                           rank(mode, a) <= *cut;
        return std::tuple(after ? *cut : rank(mode, a), after,
                          a.guard == LexTest::none);
      });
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
}

// The texts a run tells apart by one state, at most.
constexpr std::size_t kMostTexts = 256;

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
  out.lexFirst.assign(std::size_t{out.modeCount()} * 256, 0);
  Interned<std::vector<std::uint8_t>> onwardRows(out.lexOnward);
  std::vector<std::uint8_t> onwardBits;
  Bits ascii(nclasses), all(nclasses);
  for (unsigned c = 0; c < nclasses; ++c) all.set(c);
  for (unsigned b = 0; b < 0x80; ++b) ascii.set(dfa.classOf[b]);
  VisitMarks seen;
  // A positive length is known when every path here follows the same chain
  // of predecessor states from the first byte of the run.
  std::vector<std::uint16_t> parent(nlex), length(nlex);
  std::vector<bool> sinks(nlex, false), lives(nlex, false);
  // Each mode reaches its live states backwards from the ends it reads.
  std::vector<std::uint16_t> active;
  for (std::uint16_t mode = 0; mode < out.modeCount(); ++mode) {
    const Bits& read = out.modeTerminals[mode];
    onwardBits.assign((nlex + 7) / 8, 0);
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
    out.onwardOf.push_back(onwardRows.at(onwardBits));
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
      sinks[s] = !lex_continues(onwardBits.data(), s) && r != nullptr &&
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
        if (length[s] == 0) continue;
        const auto [atEnd, before, beforeWord] = ends_of(s);
        if (atEnd == pattern && before == pattern && beforeWord == pattern)
          continue;
        const auto terminal = atEnd == before ? before : kNoToken;
        if (quiet(terminal)) return false;
        // The texts that lead to `s`, from their last byte.
        std::vector<Spelling> texts{{"", "", terminal}};
        for (auto v = s; v != from; v = parent[v]) {
          ByteSet set;
          for (unsigned b = 0; b < limit; ++b)
            if (bytes.has(b) &&
                dfa.next[parent[v] * nclasses + dfa.classOf[b]] == v)
              set.add(b);
          std::vector<Spelling> longer;
          set.eachLetter([&](char c, char fold) {
            for (const Spelling& x : texts)
              longer.push_back({c + x.text, fold + x.fold, terminal});
          });
          if (longer.size() > kMostTexts) return false;
          texts = std::move(longer);
        }
        path.spelled.insert(path.spelled.end(), texts.begin(), texts.end());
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
  out.skipped.resize(out.modeCount());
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
  for (std::uint16_t mode = 0; mode < out.modeCount(); ++mode) {
    Bits read = out.modeTerminals[mode];
    read &= begins;
    const auto [it, fresh] = known.try_emplace(read);
    if (fresh) it->second = drop(read);
    out.skipped[mode] = it->second;
  }
}

}  // namespace

LexRivals lex_rivals(const GrammarImage& image, const Cfg& cfg,
                     const LexDfa& dfa) {
  const std::size_t nterms = cfg.terminals.size();
  LexRivals out{.reads = std::vector<RivalRow>(nterms),
                .takes = std::vector<RivalRow>(nterms),
                .tells = std::vector<RivalRow>(nterms),
                .shared = {},
                .alike = std::vector<Bits>(nterms, Bits(nterms)),
                .behind = std::vector<Bits>(nterms, Bits(nterms)),
                .word = word_of(image)};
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
  // What one block of `reads`, `takes` and `tells` holds of the terminals told
  // some bytes past their end; per state where such a terminal ends, the
  // terminal.
  struct Met {
    std::uint64_t reads = 0, takes = 0, tells = 0;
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
          met.reads |= bit;
          if (a.back < left) met.takes |= bit;
        }
      if (left == 0) late[state].push_back({.term = term, .literal = literal});
    }
  });
  // `other` ends where `one` does.
  const auto meet = [&](const LexAccept& one, const LexAccept& other) {
    if (one.term == other.term || rank(other) > rank(one)) return;
    const auto bit = std::uint64_t{1} << (other.term % 64);
    Met& met = passed[other.term / 64][one.term];
    met.tells |= bit;
    if (rank(other) < rank(one)) met.takes |= bit;
  };
  for (const auto& [s, ends] : late) {
    const Bits pastWord = past_word(s);
    for (const LexAccept& a : ends) {
      for (const LexAccept& b : ends) meet(a, b);
      matching[s].each([&](std::size_t t) {
        meet(a, {.term = static_cast<std::uint16_t>(t), .literal = true});
      });
      // The text `a` is told by lets a word end there, or not; never the input.
      for (const LexAccept& b : dfa.endings(s)) {
        if (b.back != 0 || b.guard == LexTest::eof ||
            (b.guard == LexTest::word && !pastWord.test(a.term)))
          continue;
        meet(a, b);
        meet(b, a);
      }
    }
  }
  shared_texts(cfg, dfa, std::move(late), matching, out);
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
      std::array<std::uint64_t, 5> better{};
      for (const LexAccept& a : accepts)
        if (a.term / 64 == block && a.back == 0)
          for (std::size_t r = rank(a) + 1; r < better.size(); ++r)
            better[r] |= std::uint64_t{1} << (a.term % 64);
      for (const LexAccept& a : accepts) {
        const auto self =
            a.term / 64 == block ? std::uint64_t{1} << (a.term % 64) : 0;
        // A token that ends only with the input lets nothing read on.
        const std::uint64_t on = a.guard == LexTest::eof ? 0
                                 : a.guard == LexTest::word
                                     ? past_word(s).words()[block] | matched
                                     : onward;
        const auto there = [&](std::size_t r) {
          return a.back == 0 ? better[r] : 0;
        };
        add(out.reads[a.term], block,
            (on | matched | there(better.size() - 1)) & ~self);
        add(out.takes[a.term], block, (on | there(rank(a))) & ~self);
        if (a.back == 0)
          add(out.tells[a.term], block, (matched | there(rank(a) + 1)) & ~self);
      }
    }
    for (const auto& [term, met] : passed[block]) {
      add(out.reads[term], block, met.reads);
      add(out.takes[term], block, met.takes);
      add(out.tells[term], block, met.tells);
    }
  }
  return out;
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
  table.clear();
  Interned<std::vector<std::uint16_t>> blocks(table);
  std::vector<std::uint16_t> numbers, block;
  for (auto at = filled.begin(); at != filled.end(); at += LexBlocks::kWidth) {
    block.assign(at, at + LexBlocks::kWidth);
    numbers.push_back(block_number(blocks.at(block)));
  }
  return numbers;
}

std::vector<Tied> ties_of(const Cfg& cfg, const Packed& packed,
                          const PackedState& state) {
  std::vector<Tied> out;
  // Accept finishes the run without consuming its lookahead.
  const auto accepts = [&](std::uint16_t terminal) {
    const auto cell = state.acts(terminal);
    return cell.size() == 1 && cell.front().kind == PackedAction::Kind::accept;
  };
  // Whether the state does the same, and something, on both terminals.
  const auto alike = [&](std::uint16_t a, std::uint16_t b) {
    const auto key = [&](const PackedAction& action) {
      return action.key(cfg);
    };
    const auto acts = state.acts(a);
    return !acts.empty() &&
           std::ranges::is_permutation(acts, state.acts(b), {}, key, key);
  };
  // Another terminal counts where the state reads it and one of the two
  // acts, unless both act alike: a later state tells the token then. One the
  // mode tells first reads no token it tells as another.
  const Bits& named = packed.modeNamed[state.mode];
  for (const auto& [held, id] : packed.modeTies[state.mode]) {
    const bool handed = state.handed.test(held) || held == cfg.newline;
    if (!packed.modeTerminals[state.mode].test(held) && !handed) continue;
    const auto& terminals = packed.ties[id];
    if (std::ranges::all_of(terminals, accepts)) continue;
    const bool idle = state.on(held).empty();
    Bits others(cfg.terminals.size());
    for (const auto t : terminals)
      if (t != held &&
          (handed || (packed.rivals.behind[held].test(t) &&
                      named.test(held) == named.test(t))) &&
          state.reads(t) && !(idle && state.on(t).empty()) && !alike(held, t))
        others.set(t);
    if (others.any()) out.push_back({held, id, std::move(others)});
  }
  return out;
}

// `Packed::madeBy`: the units a step into the state crosses, then the one
// production reduced to the nonterminal it reads, as far as all steps agree. A
// turn and what is under it are left out: the state cannot count them.
static void frame_chains(const Cfg& cfg, Packed& out) {
  // Per nonterminal, the production reduced to it: 0 for none, `kNone` for
  // several.
  std::vector<std::uint32_t> lone(cfg.nonterminals, 0);
  for (const PackedState& state : out.states)
    for (const PackedAction& a : state.actions)
      if (a.kind == PackedAction::Kind::reduce) {
        const Production& q = cfg.productions[a.value];
        const std::uint32_t p = q.copyOf == kNone ? a.value : q.copyOf;
        std::uint32_t& one = lone[q.lhs];
        one = one == 0 || one == p ? p : kNone;
      }
  out.madeBy.assign(out.rests.size(), kNone);
  const auto meet = [&](std::uint32_t state, std::uint32_t chain) {
    for (std::uint32_t at = chain; at != 0; at = out.hops[at].outer)
      if ((out.order[out.hops[at].production] & Tables::kTurn) != 0)
        chain = out.hops[at].outer;
    std::uint32_t& made = out.madeBy[state];
    if (made == kNone) made = chain;
    // A chain is numbered past the one it extends.
    while (made != chain) {
      std::uint32_t& longer = made < chain ? chain : made;
      longer = out.hops[longer].outer;
    }
  };
  for (const PackedState& state : out.states)
    for (const PackedAction& a : state.actions)
      if (a.kind == PackedAction::Kind::shift) meet(a.value, a.hops);
  for (std::size_t nt = 0; nt < out.gotos.size(); ++nt)
    if (const std::uint32_t p = lone[nt]; p != 0)
      for (const PackedGoto& site : out.gotos[nt])
        meet(site.target, p == kNone ? site.hops : out.chained(site.hops, p));
  std::ranges::replace(out.madeBy, kNone, 0);
}

// The states of the automaton, the modes they read in and the ties of these.
static void pack_states(Cfg& cfg, const LexDfa& dfa, Packed& out) {
  std::vector<Bits> gaps;
  const std::vector<bool> reduced =
      reached_states(cfg, out.automaton, out, gaps);
  stamped_elements(cfg, record_closes(cfg, reduced, out), out);
  lexer_modes(cfg, dfa, out, gaps);
  frame_chains(cfg, out);
  handed_tokens(cfg, out);
  mode_ties(out);
}

// The lexer's tables, as the runtime walks them.
static void pack_lexer(const Cfg& cfg, LexDfa& dfa,
                       const cursiv::detail::ClassRanges& word, Packed& out) {
  std::vector<bool> literal(cfg.terminals.size()), pattern(literal);
  for (const auto& accepts : dfa.acceptSets)
    for (const LexAccept& a : accepts)
      (a.literal ? literal : pattern)[a.term] = true;
  // The slot past the terminals is for unmatched text and has rank zero.
  out.terminalRank.resize(cfg.terminals.size() + 1);
  for (std::size_t t = 0; t < cfg.terminals.size(); ++t) {
    const Terminal& term = cfg.terminals[t];
    out.terminalRank[t] = lexical_rank(
        term.trivia, term.literal() || (literal[t] && !pattern[t]));
  }
  word_class(word, out);
  RunSets runs(out.runBytes);
  out.lexRun = runs_of(dfa, runs, [](const LexAccept&) { return true; });
  out.matchRun = runs_of(dfa.matcher, runs, [&](const LexAccept& a) {
    return dfa.matcher.exits[a.term].action == MatchAction::end;
  });
  std::vector<std::vector<std::uint16_t>> endsOf(cfg.terminals.size());
  for (std::size_t s = 1; s < dfa.nstates(); ++s)
    for (const auto& a : dfa.endings(s)) endsOf[a.term].push_back(s);
  mode_wins(cfg, dfa, out, endsOf);
  out.paths = std::move(dfa.paths);
  first_bytes(cfg, dfa, runs, out, endsOf);
  dfa.predecessors.clear();
  dropped_bytes(cfg, dfa, out);
  terminal_sets(cfg, dfa, out);
  out.matcher = std::move(dfa.matcher);
  out.matchNext = std::move(out.matcher.next);
  out.matchBlocks = pack_blocks(out.matchNext, out.matcher.nclasses);
  out.monitors = std::move(dfa.monitors);
  out.byteClass = dfa.classOf;
  out.lexClassCount = static_cast<std::uint16_t>(dfa.nclasses);
  out.lexNext = std::move(dfa.next);
  out.nextBlocks = pack_blocks(out.lexNext, out.lexClassCount);
  out.lexAccept = std::move(dfa.acceptSet);
  out.acceptSets = std::move(dfa.acceptSets);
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
  for (const auto chain : madeBy)
    if (chain) number[chain] = kNone;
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

Packed pack(Cfg& cfg, LexDfa dfa, LexRivals rivals, bool lalr) {
  // A token is some text: the lexer's start ends none.
  if (dfa.acceptSet[1] != 0)
    throw Refused(cfg.terminals[dfa.endings(1).front().term].name +
                  " reads no text");
  Packed out;
  std::vector<bool> kept;
  for (;;) {
    try {
      out = {};
      out.rivals = rivals;
      out.automaton = build_lr1(cfg, rivals, lalr, kept);
      pack_states(cfg, dfa, out);
      pack_lexer(cfg, dfa, rivals.word, out);
      return out;
    } catch (const MixedScopes& conflict) {
      if (std::ranges::all_of(cfg.passed, [](auto p) { return p == kNone; }))
        throw;
      // Restore frames skipped where these scopes meet. A conflict inherited
      // from another state may require the ordinary LR automaton.
      if (kept.empty()) {
        kept.resize(cfg.nonterminals);
        for (const auto& state : out.automaton.states)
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
