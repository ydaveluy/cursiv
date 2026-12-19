#include "cursiv/engine/parser/Pack.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/engine/parser/Closers.hpp"
#include "cursiv/engine/parser/InsertOrder.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/utils/CaseFold.hpp"

namespace cursiv::engine::gen {

namespace {

// The sets of bytes the lexer runs over, each written once.
struct RunSets {
  Packed& out;
  std::map<ByteSet, std::uint32_t> known{};

  std::uint32_t of(const ByteSet& set) {
    const auto [it, fresh] = known.try_emplace(set, known.size());
    if (fresh) {
      for (unsigned b = 0; b < 256; ++b)
        out.runSets.push_back(set.has(b) ? 1 : 0);
      out.runBytes.push_back(set);
    }
    return it->second;
  }
};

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
    if (const auto run = runs.of(self); run < 255)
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
CharClass word_of(const GrammarImage& image) {
  return CharClass::of(image.bound.props, image.bound.complement,
                       image.bound.scalars);
}

// Per byte, how a word of class `word` reads it: 0 where no word goes on with
// it, 1 where one does, 2 where the scalar it leads is to be read.
std::array<std::uint8_t, 256> word_bytes(const CharClass& word) {
  bool wide = word.invalid;
  for (const unicode::Range r : word.ranges) wide = wide || r.hi >= 0x80;
  std::array<std::uint8_t, 256> bytes{};
  for (unsigned b = 0; b < 256; ++b)
    bytes[b] = b < 0x80                 ? (word.has(b) ? 1 : 0)
               : b >= 0xC2 && b <= 0xF4 ? (wide ? 2 : 0)
                                        : (word.invalid ? 1 : 0);
  return bytes;
}

// The word class, for a keyword's guard: its ASCII bytes, and its scalars
// past ASCII, which the guard reads from their lead byte.
void word_class(const CharClass& word, Packed& out) {
  for (const unicode::Range r : word.ranges)
    if (r.hi >= 0x80)
      out.wordRanges.push_back({std::max<char32_t>(r.lo, 0x80), r.hi});
  out.wordInvalid = word.invalid;
  out.wordBytes = word_bytes(word);
}

// Per production, how it stands among those that read one text. A left
// recursion, prefix turns on it included, reads as its fold: its bases, then
// its turns, each numbered as a walk from outside the recursion reaches them.
std::vector<std::uint32_t> election_order(const Cfg& cfg,
                                          const std::vector<bool>& turns) {
  const std::size_t nnts = cfg.nonterminals;
  const std::size_t nprods = cfg.productions.size();
  // Each nonterminal's productions, the lowest rank first.
  std::vector<std::vector<std::uint32_t>> of = cfg.productionsOf;
  for (std::vector<std::uint32_t>& list : of)
    std::ranges::stable_sort(
        list, {}, [&](std::uint32_t p) { return cfg.productions[p].rank; });
  std::vector<bool> loop(nnts, false), outside(nnts, false), seen(nnts, false);
  for (std::uint32_t p = 0; p < nprods; ++p) {
    const Production& q = cfg.productions[p];
    if (turns[p]) loop[q.lhs] = true;
    for (std::size_t i = turns[p] ? 1 : 0; i < q.rhs.size(); ++i)
      if (!is_terminal(q.rhs[i])) outside[index_of(q.rhs[i])] = true;
  }
  std::vector<std::uint32_t> order(nprods, 0);
  for (std::uint32_t p = 0; p < nprods; ++p) {
    const auto turn = cfg.productions[p].prefixTurn;
    order[p] = cfg.productions[p].rank << 3 |
               (turn == Production::PrefixTurn::reads ? 4u : 0u) |
               (turn != Production::PrefixTurn::none ? 1u : 0u);
  }
  std::uint32_t bases = 0, turned = 0;
  std::vector<std::pair<std::uint32_t, std::size_t>> walk;
  const auto visit = [&](std::uint32_t root) {
    seen[root] = true;
    walk.assign(1, {root, 0});
    while (!walk.empty()) {
      const std::uint32_t nt = walk.back().first;
      const std::size_t i = walk.back().second++;
      if (i == of[nt].size()) {
        walk.pop_back();
        continue;
      }
      const std::uint32_t p = of[nt][i];
      if (cfg.productions[p].prefixTurn == Production::PrefixTurn::none ||
          turns[p])
        order[p] =
            (turns[p] ? turned++ : bases++) << 3 | 2u | (turns[p] ? 1u : 0u);
      // A turn's left operand is read before the rule's next production.
      if (const std::uint32_t lead =
              turns[p] ? index_of(cfg.productions[p].rhs[0]) : nt;
          !seen[lead]) {
        seen[lead] = true;
        walk.emplace_back(lead, 0);
      }
    }
  };
  for (const bool called : {true, false})
    for (std::uint32_t nt = 0; nt < nnts; ++nt)
      if (loop[nt] && !seen[nt] && outside[nt] == called) visit(nt);
  // A copy of an infix node stands where its node does.
  for (std::uint32_t p = 0; p < nprods; ++p)
    if (const std::uint32_t node = cfg.productions[p].copyOf; node != kNone)
      order[p] = order[node];
  return order;
}

// A lexer's scopes contribute their trivia. A shared shift needs one policy.
Bits trivia_of(const Cfg& cfg, const Bits& scopes,
               std::uint16_t shift = kNoToken) {
  Bits passed(cfg.terminals.size());
  const Region* first = nullptr;
  scopes.each([&](std::size_t r) {
    const Region& region = cfg.regions[r];
    if (shift != kNoToken && first &&
        (region.ignored != first->ignored || region.hidden != first->hidden))
      throw Refused("the trivia before " + cfg.terminals[shift].name +
                    " could follow either setting");
    first = &region;
    for (const auto t : region.ignored) passed.set(t);
    for (const auto t : region.hidden) passed.set(t);
  });
  return passed;
}

// A text read as trivia of a scope there and as a token of another scope
// goes either way where the first scope governs a token of the state other
// than the text's own: refused. Elsewhere a token of the text wins, as over
// any trivia.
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
      throw Refused(
          cfg.terminals[root(t)].name +
          " is read both inside a trivia scope and outside it, as a token and "
          "as "
          "trivia or kept and dropped: the trivia before a token could follow "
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
        !cfg.productions[prod].tested() && !cfg.productions[prod].start &&
        !cfg.productions[prod].capture && cfg.productions[prod].takes.empty())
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
  // Per state, the trivia a lexer may have passed before the token it acts
  // on: its own, and where a goto reaches it, those of the states that
  // reduce the nonterminal, which hand their token on; and the trivia sets a
  // shift's gap is read with.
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
    states[s].close = std::move(needs.rows[s]);
    states[s].kernel = std::move(needs.kernels[s]);
  }
  if (std::ranges::any_of(needs.turns, std::identity{})) {
    // Per item of a state's kernel, the symbols that stand after a dot once
    // it is closed: what is read next over the state. For a turn that goes
    // on from its left operand, each with the production of the turn's
    // second symbol it begins.
    const std::vector<std::vector<std::uint32_t>>& of = cfg.productionsOf;
    const std::size_t nsymbols = cfg.terminals.size() + nnts;
    const auto slot = [&](Symbol symbol) {
      return is_terminal(symbol) ? std::size_t{symbol}
                                 : cfg.terminals.size() + index_of(symbol);
    };
    std::vector<Symbol> open;
    std::vector<std::pair<Symbol, std::uint32_t>> direct;
    // Per symbol read over a state: 0 while no item reads it, 1 for items
    // that are no turn, else 2 with the turn and the production it begins.
    struct Read {
      std::uint8_t by = 0;
      std::uint32_t turn = kNone;
      std::uint32_t via = kNone;
    };
    std::vector<Read> reads(nsymbols);
    std::vector<std::size_t> touched;
    std::vector<bool> told(nstates, false);
    for (std::size_t s = 0; s < nstates; ++s) {
      const LrState& state = automaton.states[s];
      for (const auto i : touched) reads[i] = {};
      touched.clear();
      const auto read = [&](Symbol symbol, std::uint32_t turn,
                            std::uint32_t via) {
        Read& r = reads[slot(symbol)];
        if (r.by == 0) {
          touched.push_back(slot(symbol));
          r = {static_cast<std::uint8_t>(turn == kNone ? 1 : 2), turn, via};
        } else {
          if (r.turn == kSomeProduction || (r.turn == turn && r.via == via))
            return false;
          r = {2, kSomeProduction, kNone};
        }
        return true;
      };
      // Propagate each first-symbol origin until the symbol is already known or
      // ambiguous.
      const auto close = [&](Symbol from, std::uint32_t turn,
                             std::uint32_t via) {
        open.assign(1, from);
        while (!open.empty()) {
          const Symbol symbol = open.back();
          open.pop_back();
          if (!read(symbol, turn, via) || is_terminal(symbol)) continue;
          for (const auto prod : of[index_of(symbol)])
            if (const auto& rhs = cfg.productions[prod].rhs; !rhs.empty())
              open.push_back(rhs.front());
        }
      };
      direct.clear();
      for (const auto& [production, dot] : state.kernel) {
        const Production& p = cfg.productions[production];
        if (dot >= p.rhs.size()) continue;
        if (!needs.turns[production] || dot != 1) {
          close(p.rhs[dot], kNone, kNone);
          continue;
        }
        direct.emplace_back(p.rhs[1], production);
        if (is_terminal(p.rhs[1])) continue;
        for (const std::uint32_t via : of[index_of(p.rhs[1])])
          if (!cfg.productions[via].rhs.empty())
            close(cfg.productions[via].rhs[0], production, via);
      }
      for (const auto& [symbol, turn] : direct) read(symbol, turn, kNone);
      const auto lead = [&](std::uint32_t target, Symbol symbol) {
        const Read& r = reads[slot(symbol)];
        PackedState& to = states[target];
        const std::uint32_t turn = r.by == 2 ? r.turn : kNone;
        const std::uint32_t via = r.by == 2 ? r.via : kNone;
        if (!told[target]) {
          to.turn = turn;
          to.via = via;
          told[target] = true;
        } else if (to.turn != turn || to.via != via) {
          to.turn = kSomeProduction;
          to.via = kNone;
        }
      };
      for (const auto& [terminal, target] : state.shifts)
        lead(target, terminal);
      for (const auto& [nt, target] : state.gotos)
        lead(target, kNonterminal | nt);
    }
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
      state.through = from.through;
      state.scopes = from.scopes;
      // A token or the end of the text read under scopes that pass less than
      // some lexer does stands after their trivia alone, which the scopes of a
      // `shift` agree on: the gap is read again with it and with a token it may
      // spell.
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
        la.each([&](std::size_t t) {
          state.actions.push_back({static_cast<std::uint16_t>(t), kind, prod,
                                   kNone, 0, t == kEndOfInput ? gap : kAnyGap});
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
      // An implied token is left out only where the state has nothing else
      // to do with the token that comes: beside actions that may refuse it, by
      // their tests or by the trivia before it, it stays, and is taken where
      // they do.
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
        state.actions.clear();
      }
      // A condition read whole holds whatever token follows: its state reads
      // none.
      state.whole = from.shifts.empty() && from.reduces.size() == 1 &&
                    !from.barred && from.reduces.front().first != 0 &&
                    cfg.productions[from.reduces.front().first].start &&
                    !cfg.productions[from.reduces.front().first].tested();
      // The terminals a repair may insert, those of `followOf` but the end of
      // input, in the order the grammar reaches them; kept where it parts from
      // their numbers': those it leaves out follow by number.
      acted.clear();
      terminals.clear();
      for (const PackedAction& action : state.actions)
        if (action.terminal != kEndOfInput && action.terminal != cfg.unread &&
            (terminals.empty() || terminals.back() != action.terminal)) {
          terminals.push_back(action.terminal);
          acted.set(action.terminal);
        }
      if (terminals.size() > 1) {
        order.of(s, acted, inserts);
        // Their numbers' order is the list read as the first of the
        // terminals; a list kept ends with those it leaves out, by number.
        if (!std::ranges::equal(inserts,
                                std::span(terminals).first(inserts.size()))) {
          for (const std::uint16_t terminal : inserts) acted.reset(terminal);
          acted.each([&](std::size_t terminal) {
            inserts.push_back(static_cast<std::uint16_t>(terminal));
          });
          state.inserts = inserts;
        }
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
  const auto children =
      cfg.withRecordInputs([&] { return record_shapes(cfg, out); });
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
      const bool write =
          row.kind == WriteKind::flag ||
          ((row.kind == WriteKind::assign || row.kind == WriteKind::append) &&
           !row.node);
      kind = kind == Work::none && write ? Work::write : Work::run;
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
    out.elementOf.emplace(entry,
                          static_cast<std::uint16_t>(out.elements.size()));
    out.elements.push_back(entry);
  }
  for (const Terminal& term : cfg.terminals)
    out.terminalElement.push_back(
        static_cast<std::uint16_t>(out.element(term.entry)));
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
  // Of the terminals a state acts on, those whose insertion may be required:
  // its own, and those it reduces on that some state needs.
  const std::size_t nterms = cfg.terminals.size();
  Bits needed(nterms);
  for (const PackedState& state : out.states) needed.merge(state.close);
  Bits follow(nterms), mayClose(nterms);
  Interned<std::vector<std::uint64_t>> kernels(out.kernels);
  for (const PackedState& state : out.states) {
    follow.clear();
    mayClose.clear();
    for (const PackedAction& action : state.actions) {
      // The terminal no text reads is no word a state follows with.
      if (action.terminal != cfg.unread || cfg.unread == 0)
        follow.set(action.terminal);
      if (needed.test(action.terminal) &&
          (state.close.test(action.terminal) ||
           action.kind != PackedAction::Kind::shift))
        mayClose.set(action.terminal);
    }
    out.followOf.push_back(set_of(follow));
    out.mayCloseOf.push_back(set_of(mayClose));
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

using Following =
    std::map<std::pair<std::uint16_t, std::uint16_t>, std::uint16_t>;

// Intern the modes for states, lexical retries, gaps and tests. Only modes
// with guarded terminals need their section's delimiter reader at run time.
Following lexer_modes(Cfg& cfg, const LexDfa& dfa,
                      const std::vector<RivalRow>& takes, Packed& out,
                      const std::vector<Bits>& gaps, const Bits& checked) {
  const std::size_t nterms = cfg.terminals.size();
  // Per mode, the terminals whose token may stand where one it reads does,
  // once a doubting state reads in it.
  std::vector<Bits> rivalsOf;
  std::vector<std::uint16_t> level;
  std::map<std::vector<std::uint16_t>, std::uint32_t> peerLists;
  std::vector<std::vector<std::uint16_t>> peers(nterms);
  std::vector<PackedAction> actions;
  Bits trivia(nterms), twins(nterms), passed(nterms), roles(nterms);
  for (std::size_t t = 1; t < nterms; ++t) {
    const auto& term = cfg.terminals[t];
    if (term.twin)
      twins.set(t);
    else if (term.trivia != Trivia::none)
      trivia.set(t);
    if (term.trivia != Trivia::none) passed.set(t);
    if (term.twin ? term.trivia == Trivia::none
                  : term.trivia == Trivia::ignored)
      roles.set(t);
  }
  // A muted bracket passes the line terminal where ordinary trivia may leave
  // a line ending unread. Name it only as a fallback where trivia can read it.
  bool lines = dfa.nstates() < 2, yields = false;
  for (const unsigned char end : {'\n', '\r'}) {
    if (dfa.nstates() < 2) break;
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
  if (cfg.newline != 0 && (cfg.indent != 0 || cfg.dedent != 0) &&
      dfa.nstates() >= 2) {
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
  const bool embedded = std::ranges::any_of(
      cfg.regions, [](const Region& r) { return r.end != kEndOfInput; });
  Bits guarded(nterms), ahead(nterms);
  if (embedded)
    for (const auto& ends : dfa.acceptSets)
      for (const auto& a : ends) {
        if (a.back || a.guard != LexTest::none) guarded.set(a.term);
        if (a.back || a.guard == LexTest::waits) ahead.set(a.term);
      }
  // A guard may see a delimiter inside the next token only on its own branch.
  using Shifts = std::vector<std::pair<std::uint16_t, std::uint32_t>>;
  std::map<std::tuple<Bits, Bits, LexSection, Shifts>, std::uint16_t> modes;
  const Bits none(nterms);
  const auto intern = [&](Bits terminals, Bits only, LexSection section = {},
                          const Shifts& shifts = {}) {
    const auto [it, fresh] = modes.try_emplace(
        std::tuple(std::move(terminals), std::move(only), section, shifts),
        static_cast<std::uint16_t>(modes.size()));
    if (fresh) {
      // Reserve the highest mode numbers for lexer scans.
      if (modes.size() >= 0xFFFD)
        throw Refused("the grammar has too many lexer modes");
      modeTerminals.push_back(std::get<0>(it->first));
      out.modeNamed.push_back(std::get<1>(it->first));
      if (embedded) out.sections.push_back(section);
    }
    return it->second;
  };
  // A delimiter is a single token read in its caller's section.
  std::vector<LexSection> scopeOf(cfg.regions.size());
  for (std::size_t i = 0; i < cfg.regions.size(); ++i) {
    const auto& region = cfg.regions[i];
    if (region.end == kEndOfInput) continue;
    Bits one(nterms);
    one.set(region.end);
    const auto host =
        region.host == kNoToken ? LexSection{} : scopeOf[region.host];
    scopeOf[i] = {region.end, intern(std::move(one), none, host)};
  }
  const auto scope = [&](std::uint16_t mode) {
    return embedded ? out.sections[mode] : LexSection{};
  };
  for (PackedState& state : out.states) {
    if (state.reduce != kNone) continue;
    // The end of input is no token of the lexer's: it tells no mode apart.
    // A state passes the trivia of the scopes its tokens are read under.
    Bits read = cfg.regions.size() > 1 ? trivia_of(cfg, state.scopes) : trivia;
    // A state of a section reads the token that closes it wherever it
    // stands; one state reads the text of one section, or none.
    LexSection section;
    const Region* first = nullptr;
    state.scopes.each([&](std::size_t r) {
      if (first &&
          (section != scopeOf[r] || first->grammar != cfg.regions[r].grammar))
        throw Refused(
            "the grammar reaches the same token both inside a `section<>` and "
            "outside it");
      first = &cfg.regions[r];
      section = scopeOf[r];
      if (section.close != kNoToken) read.set(section.close);
    });
    Bits named(nterms);
    Shifts shifts;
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
      if (section.close != kNoToken && ahead.test(a.terminal) &&
          a.kind == PackedAction::Kind::shift &&
          out.states[a.value].reduce == kNone)
        shifts.emplace_back(a.terminal, a.value);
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
        if (!cfg.opens.empty())
          state.mutedMode = intern(read, named, section, shifts);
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
    state.mode = intern(std::move(read), std::move(named), section, shifts);
    if (!state.tested.empty()) {
      Bits without = modeTerminals[state.mode],
           only = out.modeNamed[state.mode];
      for (const std::uint16_t t : state.tested) {
        without.reset(t);
        only.reset(t);
      }
      state.again =
          intern(std::move(without), std::move(only), section, shifts);
    }
    // Of its doubted terminals, those it reduces on, shifts none of, and reads
    // over the text of another it reads. Where the stack takes none of their
    // reductions, the text is read again without them; of two such, the one
    // read over the other's text is left out first.
    if (state.doubted.empty()) continue;
    if (rivalsOf.size() <= state.mode) rivalsOf.resize(state.mode + 1);
    Bits& rivals = rivalsOf[state.mode];
    if (rivals.words().empty()) {
      rivals = Bits(nterms);
      modeTerminals[state.mode].each([&](std::size_t u) {
        if (!out.modeNamed[state.mode].test(u)) rivals.merge(takes[u]);
      });
    }
    Bits left(nterms);
    for (const std::uint16_t t : state.doubted) {
      const auto [begin, end] = std::ranges::equal_range(
          state.actions, t, {}, &PackedAction::terminal);
      if (begin != end && rivals.test(t) &&
          std::all_of(begin, end, [](const PackedAction& a) {
            return a.kind == PackedAction::Kind::reduce;
          }))
        left.set(t);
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
        // tie. Keep the actual competitors for a stack-dependent retry.
        left.each([&](std::uint16_t candidate) {
          level.push_back(candidate);
          for (const auto& [block, mask] : takes[candidate])
            for (auto bits = left.words()[block] & mask; bits;
                 bits &= bits - 1) {
              const auto winner = block * 64u + std::countr_zero(bits);
              peers[winner].push_back(candidate);
              if (out.solo[candidate] == kNoMode) {
                Bits one(nterms);
                one.set(candidate);
                out.solo[candidate] = intern(std::move(one), none);
              }
            }
        });
      }
      for (const std::uint16_t t : level) {
        without.reset(t);
        only.reset(t);
        left.reset(t);
      }
      const std::uint16_t mode =
          intern(Bits(without), Bits(only), section, shifts);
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
        if (!peers[t].empty()) {
          const auto [it, fresh] =
              peerLists.try_emplace(peers[t], out.retryTerminals.size());
          if (fresh) out.retryTerminals.push_back(it->first);
          retry.rivals = it->second;
          peers[t].clear();
        }
      }
    }
    state.actions.swap(actions);
  }
  // Under a scope, the states a transition joins read one text, a place: a
  // fault is read with what the states of its places shift and what any
  // scope passes. A grammar of one scope reads it with every terminal.
  const std::size_t nregions = cfg.regions.size(), nstates = out.states.size();
  const std::size_t stateModes = modeTerminals.size();
  if (nregions == 1 && stateModes != 0) {
    Bits all(nterms);
    for (std::size_t t = 1; t < nterms; ++t) all.set(t);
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
    std::vector<Bits> faults(stateModes, trivia);
    for (std::size_t mode = 0; mode < stateModes; ++mode) {
      Bits passed = modeTerminals[mode];
      passed &= twins;
      faults[mode].merge(passed);
    }
    for (const bool gathered : {false, true})
      for (std::uint32_t s = 0; s < nstates; ++s) {
        const PackedState& state = out.states[s];
        if (state.reduce != kNone) continue;
        state.scopes.each([&](std::size_t r) {
          Bits& own =
              shifted.try_emplace({r, place_of(r, s)}, nterms).first->second;
          if (gathered) {
            faults[state.mode].merge(own);
            if (state.mutedMode != kNoMode) faults[state.mutedMode].merge(own);
            return;
          }
          for (const PackedAction& action : state.actions)
            if (action.kind == PackedAction::Kind::shift)
              own.set(action.terminal);
        });
      }
    for (std::size_t i = 0; i < faults.size(); ++i)
      out.modeFault.push_back(intern(std::move(faults[i]), none, scope(i)));
  }
  for (auto& state : out.states)
    for (auto& action : state.actions)
      if (action.gap < kNoGap)
        action.gap = intern(gaps[action.gap], none, scope(state.mode));
  Bits region(cfg.regions.size());
  for (auto& p : cfg.productions)
    for (auto& test : p.tests) {
      if (test.shadows.empty()) continue;
      region.clear();
      region.set(p.region);
      Bits alphabet = trivia_of(cfg, region);
      for (const auto t : test.ahead)
        if (t != kEndOfInput) alphabet.set(t);
      test.alphabet = intern(std::move(alphabet), none, scopeOf[p.region]);
    }
  checked.each([&](std::uint16_t t) {
    Bits one(nterms);
    one.set(t);
    out.solo[t] = intern(std::move(one), none);
  });
  Following following;
  if (embedded)
    for (const auto& [key, mode] : modes) {
      if (!guarded.intersects(modeTerminals[mode]))
        out.sections[mode].mode = kNoToken;
      for (const auto& [term, target] : std::get<3>(key))
        following.emplace(std::pair{mode, term}, out.states[target].mode);
    }
  out.modeCount = static_cast<std::uint16_t>(modeTerminals.size());
  for (const Bits& read : modeTerminals)
    out.modeSkips.push_back(Bits::same_within(read, passed, roles));
  return following;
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

// How each set of terminals ending together reads in each mode: a row per
// mode, the terminal itself where nothing more is asked.
void mode_wins(const Cfg& cfg, const LexDfa& dfa, const Following& following,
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
  std::map<LexResolution, std::uint16_t> known;
  const auto intern = [&](const LexResolution& r) {
    const auto [it, fresh] = known.try_emplace(
        r, static_cast<std::uint16_t>(out.resolutions.size()));
    if (fresh) {
      if (out.resolutions.size() >= kWinNone)
        throw Refused("the terminals end in too many ways for one lexer");
      out.resolutions.push_back(r);
    }
    return it->second;
  };
  // Build just one row at a time, sharing equal blocks as they are written.
  Interned<std::vector<std::uint16_t>> blocks(out.lexWin);
  Interned<std::vector<std::uint32_t>> rows(out.winBlocks);
  std::vector<std::uint16_t> block;
  std::vector<std::uint32_t> row;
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
    const auto cell = [](const PackedState& s, std::uint16_t t) {
      return std::ranges::equal_range(s.actions, t, {},
                                      &PackedAction::terminal);
    };
    const auto same = [&](const PackedAction& x, const PackedAction& y) {
      return x.kind == PackedAction::Kind::shift && x.key(cfg) == y.key(cfg);
    };
    return std::ranges::any_of(statesOf[mode], [&](std::uint32_t s) {
      return !std::ranges::equal(cell(out.states[s], a), cell(out.states[s], b),
                                 same);
    });
  };
  // Longer first; then what the parse reads over what only tests name, a
  // token over trivia, a literal over a pattern.
  const auto rank = [&](std::uint16_t mode, const LexAccept& a) {
    return std::tuple(a.back, out.modeNamed[mode].test(a.term),
                      lexical_rank(cfg.terminals[a.term].trivia, a.literal));
  };
  // The terminals of `mode` ending together in `set`, the one read first.
  // Of two that rank alike, the one a test must let through comes first: the
  // other is what the text reads as where the test fails. Trivia that ranks
  // with or before a keyword that cuts it comes right after that keyword.
  // Apart, the terminals whose first bytes only end there: the matcher reads
  // each before the others are read.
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
      row.push_back(blocks.at(block));
      std::ranges::fill(block, kWinNone);
      if (row.size() < index) row.resize(index, blocks.at(block));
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
      for (std::size_t at = chain.size(); at-- > 0;) {
        const std::size_t k = chain[at];
        const LexAccept& a = read[k];
        const bool named = out.modeNamed[mode].test(a.term);
        const bool cuts = a.keyword && beside[a.term] && !named;
        const bool literal = a.literal && out.mixed[a.term];
        if (a.guard == LexTest::none && a.back == 0 && !cuts && !named &&
            !literal) {
          win = a.term;
          continue;
        }
        LexResolution r;
        r.token = a.term;
        r.otherwise = win;
        r.back = a.back;
        r.literal = literal;
        r.keyword = cuts;
        r.named = named;
        r.test = a.guard;
        r.waits = a.waits;
        if (a.back || a.guard == LexTest::waits)
          if (auto it = following.find({mode, a.term}); it != following.end())
            r.follow = it->second;
        win = static_cast<std::uint16_t>(kWinResolved | intern(r));
      }
      for (std::size_t k = matched.size(); k-- > 0;) {
        const LexAccept& branch = matched[k];
        LexResolution r;
        r.token = branch.term;
        r.literal = branch.literal && out.mixed[r.token];
        r.named = out.modeNamed[mode].test(r.token);
        r.keyword = branch.keyword && beside[r.token] && !r.named;
        r.otherwise = win;
        r.test = LexTest::match;
        r.waits = branch.waits;
        win = static_cast<std::uint16_t>(kWinResolved | intern(r));
      }
      advance(set);
      block[set % LexBlocks::kWidth] = win;
    });
    advance(nsets - 1);
    block.resize(nsets - row.size() * LexBlocks::kWidth);
    row.push_back(blocks.at(block));
    out.winOf.push_back(rows.at(row));
  }
}

// Specialise an opening for the reachable terminals and their priorities.
// Terminals named only in tests have lower priority than those the parser
// reads.
void first_bytes(const Cfg& cfg, const LexDfa& dfa, RunSets& runs, Packed& out,
                 const std::vector<std::vector<std::uint16_t>>& endsOf) {
  const std::vector<Bits>& reach = dfa.reach;
  const std::size_t nlex = dfa.nstates();
  const unsigned nclasses = dfa.nclasses;
  std::map<WordPath, std::uint32_t> paths;
  std::map<std::vector<std::uint16_t>, std::uint32_t> literalLists;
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
  std::vector<std::uint16_t> parent(nlex), length(nlex);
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
      // What `s` reads where the run stops: at the end of the input, before a
      // byte of no word, and before one of a word. It ends a token there, or
      // the byte leads to a sink, which wins a tie by rank; kNoToken where
      // the walk tells.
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
        const auto terminal =
            atEnd == before && beforeWord == (stops[1].any() ? pattern : before)
                ? before
                : kNoToken;
        if (quiet(terminal)) return false;
        path.spelled.push_back({length[s], s, terminal});
      }
      if (!path.spelled.empty()) path.first = from;
      path.terminal = pattern;
      path.run = runs.of(bytes);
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
      if (WordPath path;
          onward(s).any() &&
          (word(s, path, 256) || (path = {}, word(s, path, 0x80)))) {
        const auto [at, added] = paths.try_emplace(path, out.wordPaths.size());
        if (added) out.wordPaths.push_back(std::move(path));
        return kFirstWord | at->second;
      } else if (std::vector<std::uint16_t> found; literals(s, found)) {
        const auto [at, added] =
            literalLists.try_emplace(found, out.literalPaths.size());
        if (added) out.literalPaths.push_back(std::move(found));
        return kFirstLiterals | at->second;
      }
      return 0;
    };
    std::vector<std::uint32_t> ofClass(nclasses, 0);
    for (unsigned c = 0; c < nclasses && nlex > 1; ++c) {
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

// Compare a section close with the terminals read in its embedded grammar.
void check_section_ends(const Cfg& cfg, const LexDfa& dfa, Packed& out) {
  struct Overlaps {
    Bits possible, certain;
  };
  struct Checked {
    Overlaps overlaps;
    std::set<std::uint16_t> modes;
  };
  if (std::ranges::all_of(cfg.regions,
                          [](const Region& r) { return r.end == kEndOfInput; }))
    return;
  int back = 0;
  for (const auto& set : dfa.acceptSets)
    for (const auto& a : set) back = std::max(back, int{a.back});
  const auto overlaps = [&](std::uint16_t end) {
    const auto n = cfg.terminals.size();
    Overlaps ends{Bits(n), Bits(n)};
    const auto& terminal = cfg.terminals[end];
    if (!terminal.literal() && terminal.words.empty()) {
      for (unsigned c = 0; c < dfa.nclasses && dfa.nstates() > 1; ++c) {
        const auto& opening = dfa.reach[dfa.next[dfa.nclasses + c]];
        if (opening.test(end)) ends.possible.merge(opening);
      }
      return ends;
    }
    std::vector<std::uint16_t> from, next;
    VisitMarks seen;
    using Step = std::pair<std::uint16_t, int>;
    std::vector<Step> certain, possible;
    terminal.each_word([&](const GrammarWord& word) {
      from.assign(1, 1);
      for (auto text = word.text; !text.empty() && !from.empty();) {
        std::size_t length = 1;
        const auto scalar = word.folded
                                ? scalarAt(text.data(), text.size(), length)
                                : kNoScalar;
        const auto spell = [&](std::string_view bytes) {
          for (auto s : from) {
            for (const unsigned char c : bytes) {
              s = dfa.next[s * dfa.nclasses + dfa.classOf[c]];
              if (!s) break;
              for (const auto& a : dfa.endings(s))
                if (a.guard == LexTest::match) ends.possible.set(a.term);
            }
            if (s && seen.first(s)) next.push_back(s);
          }
        };
        if (scalar == kNoScalar) length = 1;
        spell(text.substr(0, length));
        if (scalar != kNoScalar)
          detail::for_each_other_case(scalar, [&](char32_t other) {
            std::string bytes;
            appendScalar(bytes, other);
            spell(bytes);
          });
        seen.next();
        from.swap(next);
        next.clear();
        text.remove_prefix(length);
      }
      for (const auto s : from) {
        const auto& accepts = dfa.endings(s);
        bool plain = false, boundary = false;
        for (const auto& a : accepts)
          if (a.term == end && a.back == 0) {
            plain |= a.guard == LexTest::none;
            boundary |= a.guard == LexTest::word;
          }
        if (plain) {
          certain.emplace_back(s, 0);
        } else if (boundary) {
          // At the word's end only a non-word byte or the end of input can
          // follow.
          for (const auto& a : accepts)
            if (a.back == 0) {
              ends.possible.set(a.term);
              if (a.guard == LexTest::none || a.guard == LexTest::word ||
                  a.guard == LexTest::eof)
                ends.certain.set(a.term);
            }
          for (unsigned b = 0; b < 256; ++b)
            if (out.wordBytes[b] != 1)
              (out.wordBytes[b] == 0 ? certain : possible)
                  .emplace_back(dfa.next[s * dfa.nclasses + dfa.classOf[b]], 1);
        } else {
          possible.emplace_back(s, 0);
        }
      }
    });
    // A token overlaps if its consumed end reaches the delimiter's end.
    // Beyond the largest lookahead, further distance no longer distinguishes
    // paths.
    for (auto* work : {&certain, &possible}) {
      if (work->empty()) continue;
      std::vector<int> far(dfa.nstates(), -1);
      while (!work->empty()) {
        const auto [s, distance] = work->back();
        work->pop_back();
        if (!s || distance <= far[s]) continue;
        far[s] = distance;
        for (const auto& a : dfa.endings(s))
          if (a.guard == LexTest::match || a.back <= distance) {
            const bool proved = work == &certain && a.guard != LexTest::match &&
                                a.guard != LexTest::waits;
            (proved ? ends.certain : ends.possible).set(a.term);
          }
        const auto further = std::min(distance + 1, back);
        for (const auto to : dfa.paths.after(s))
          if (far[to] < further) work->emplace_back(to, further);
      }
    }
    return ends;
  };
  std::map<std::uint16_t, Checked> checked;
  std::set<std::pair<std::uint16_t, std::uint16_t>> warned;
  for (const PackedState& state : out.states) {
    if (state.reduce != kNone) continue;
    state.scopes.each([&](std::size_t r) {
      const auto end = cfg.regions[r].end;
      if (end == kEndOfInput) return;
      auto [it, fresh] = checked.try_emplace(end);
      auto& [ends, modes] = it->second;
      const auto mode =
          state.mutedMode == kNoMode ? state.mode : state.mutedMode;
      if (!modes.insert(mode).second) return;
      if (fresh) ends = overlaps(end);
      for (std::size_t t = 1; t < cfg.terminals.size(); ++t) {
        if (t == end || cfg.terminals[t].twin == end ||
            !out.modeTerminals[mode].test(t))
          continue;
        if (ends.certain.test(t))
          throw Refused(
              "the grammar closes a `section<>` on a token that the embedded "
              "grammar "
              "also reads, or that starts one of its tokens");
        if (ends.possible.test(t) &&
            warned.emplace(end, static_cast<std::uint16_t>(t)).second)
          out.warnings.push_back(
              "terminal `" + cfg.terminals[end].name +
              "` closes a `section<>`, but the generator could not check that "
              "`" +
              cfg.terminals[t].name +
              "`, a terminal of the embedded grammar, neither matches it nor "
              "starts with it");
      }
    });
  }
}

// The bytes dropped before a token: each alone reads as ignored terminals
// only, which none of the others goes on. One that follows them otherwise
// than it begins a token is read again by the lexer's walk, from the first
// byte dropped.
void dropped_bytes(const Cfg& cfg, const LexDfa& dfa, Packed& out) {
  if (dfa.nstates() < 2) return;
  const std::size_t nterms = cfg.terminals.size();
  const std::vector<Bits>& reach = dfa.reach;
  // A twin reads where its terminal does, which decides.
  Bits ignored(nterms);
  for (std::size_t t = 1; t < nterms; ++t)
    if (cfg.terminals[t].trivia == Trivia::ignored ||
        cfg.terminals[t].twin != 0)
      ignored.set(t);
  const unsigned nclasses = dfa.nclasses;
  std::vector<bool> alone(nclasses, false);
  for (unsigned c = 0; c < nclasses; ++c) {
    const std::uint16_t to = dfa.next[nclasses + c];
    if (to == 0 || dfa.acceptSet[to] == 0) continue;
    Bits others = reach[to];
    others.remove(ignored);
    bool plain = !others.any();
    for (const LexAccept& a : dfa.endings(to))
      plain = plain && a.back == 0 && a.guard == LexTest::none;
    alone[c] = plain;
  }
  // Whether class `d` goes on what class `c` began, otherwise than it begins a
  // token.
  const auto resumes = [&](unsigned c, unsigned d) {
    const std::uint16_t on = dfa.next[dfa.next[nclasses + c] * nclasses + d];
    return on != 0 && on != dfa.next[nclasses + d];
  };
  std::vector<bool> dropped(nclasses, false);
  std::vector<bool> resumed(nclasses, false);
  for (unsigned c = 0; c < nclasses; ++c) {
    dropped[c] = alone[c];
    for (unsigned d = 0; d < nclasses && dropped[c]; ++d)
      dropped[c] = !(alone[d] && resumes(c, d));
  }
  for (unsigned c = 0; c < nclasses; ++c)
    for (unsigned d = 0; d < nclasses && dropped[c]; ++d)
      if (resumes(c, d)) resumed[d] = true;
  for (unsigned b = 0; b < 256; ++b) {
    const unsigned c = dfa.classOf[b];
    if (resumed[c])
      out.resumed.add(b);
    else if (dropped[c])
      out.skipped.add(b);
  }
}

constexpr std::uint32_t kUncertain = kNone - 1;

// Per terminal, the place among its actions of the one action `state` takes
// on it: kNone where it takes none, kUncertain where several, a pass or a tie.
const std::vector<std::uint32_t>& one_actions(PrefixPredictions::Cache& cache,
                                              const Cfg& cfg, const Packed& p,
                                              std::uint32_t state) {
  auto& row = cache.actions[state];
  if (!row.empty()) return row;
  const PackedState& s = p.states[state];
  row.assign(cfg.terminals.size() + 1, kNone);
  for (const auto t : s.passes) row[t] = kUncertain;
  for (std::size_t i = 0; i < s.actions.size();) {
    const auto t = s.actions[i].terminal;
    const auto first = i++;
    while (i < s.actions.size() && s.actions[i].terminal == t) ++i;
    row[t] = (i == first + 1 ||
              s.actions[first + 1].kind == PackedAction::Kind::reread)
                 ? static_cast<std::uint32_t>(first)
                 : kUncertain;
  }
  cache.tied[s.mode].each([&](std::size_t t) { row[t] = kUncertain; });
  return row;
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
  const std::array<std::uint8_t, 256> bytes = word_bytes(out.word);
  ByteSet boundary;
  for (unsigned b = 0; b < 256; ++b)
    if (bytes[b] != 1) boundary.add(dfa.classOf[b]);
  const auto add = [](RivalRow& row, std::size_t block, std::uint64_t bits) {
    if (!bits) return;
    if (row.empty() || row.back().first != block)
      row.emplace_back(static_cast<std::uint16_t>(block), 0);
    row.back().second |= bits;
  };
  // Per terminal told some bytes past its end, what ends further on the way;
  // per state where such a terminal ends, the terminal.
  const auto blocks = (nterms + 63) / 64;
  std::vector<std::map<std::uint16_t, std::uint64_t>> further(blocks);
  std::map<std::uint16_t, std::vector<LexAccept>> late;
  each_late_end(dfa, [&](std::uint16_t term, bool literal, unsigned left,
                         const auto& states) {
    for (const auto state : states) {
      for (const LexAccept& a : dfa.endings(state))
        if (a.back < left && a.term != term)
          further[a.term / 64][term] |= std::uint64_t{1} << (a.term % 64);
      if (left == 0) late[state].push_back({.term = term, .literal = literal});
    }
  });
  out.guarded = guarded_rivals(cfg, dfa, std::move(late));
  // A block visits only states from which one of its terminals can end.
  std::vector<std::vector<std::uint16_t>> ends(blocks);
  for (std::uint32_t s = 1; s < dfa.nstates(); ++s)
    for (const auto& a : dfa.endings(s))
      ends[a.term / 64].push_back(static_cast<std::uint16_t>(s));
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
      if (accepts.empty() ||
          (accepts.size() == 1 && dfa.paths.after(s).empty()))
        continue;
      std::uint64_t onward = 0, apart = 0;
      for (unsigned c = 0; c < dfa.nclasses; ++c)
        if (const auto to = dfa.next[s * dfa.nclasses + c]; to != 0) {
          const auto reachable = dfa.reach[to].words()[block];
          onward |= reachable;
          if (boundary.has(c)) apart |= reachable;
        }
      std::array<std::uint64_t, 4> better{};
      if (accepts.size() > 1)
        for (const LexAccept& a : accepts)
          if (a.term / 64 == block)
            for (std::size_t r = rank(a) + 1; r < better.size(); ++r)
              better[r] |= std::uint64_t{1} << (a.term % 64);
      for (const LexAccept& a : accepts) {
        const auto self =
            a.term / 64 == block ? std::uint64_t{1} << (a.term % 64) : 0;
        add(out.reads[a.term], block, dfa.reach[s].words()[block] & ~self);
        // A token that ends only with the input lets nothing read on.
        const std::uint64_t on = a.guard == LexTest::eof    ? 0
                                 : a.guard == LexTest::word ? apart
                                                            : onward;
        add(out.takes[a.term], block, (on | better[rank(a)]) & ~self);
      }
    }
    for (const auto& [term, bits] : further[block])
      add(out.takes[term], block, bits);
  }
  return out;
}

PrefixPredictions::PrefixPredictions(const Packed& packed)
    : predecessors(packed.states.size()) {
  for (std::uint32_t s = 0; s < packed.states.size(); ++s)
    for (const PackedAction& action : packed.states[s].actions)
      if (action.kind == PackedAction::Kind::shift)
        predecessors[action.value].push_back(s);
  for (const auto& gotos : packed.gotos) {
    bool single = true;
    for (const PackedGoto& site : gotos) {
      predecessors[site.target].push_back(site.from);
      single &= site.target == gotos.front().target &&
                site.entry == gotos.front().entry;
    }
    singleGoto.push_back(single);
  }
  // Keep the first predecessor as the prediction's sample stack.
  std::vector<std::uint32_t> seen(predecessors.size(), kNone);
  for (std::uint32_t s = 0; s < predecessors.size(); ++s)
    std::erase_if(predecessors[s],
                  [&](auto from) { return std::exchange(seen[from], s) == s; });
}

std::vector<std::uint32_t> PrefixPredictions::ancestors(
    std::uint32_t state, std::uint32_t depth, std::size_t limit) const {
  std::vector<std::uint32_t> level{state}, next;
  for (; depth && !level.empty(); --depth) {
    next.clear();
    for (const auto s : level)
      next.insert(next.end(), predecessors[s].begin(), predecessors[s].end());
    sort_unique(next);
    if (next.size() > limit) return {};
    level.swap(next);
  }
  return level;
}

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
      for (auto tie : p.modeTies[mode])
        for (auto t : p.ties[tie].terminals) out.cache.tied[mode].set(t);
    out.cache.actions.resize(p.states.size());
    out.cache.rows.resize(p.states.size());
    out.cache.plain.resize(2 * p.states.size());
    std::map<std::vector<std::uint16_t>, std::uint32_t> readers;
    std::vector<std::uint16_t> signature;
    for (const PackedState& reader : p.states) {
      const auto i = out.cache.readerOf.size();
      out.cache.plain[i] = out.cache.plain[p.states.size() + i] =
          !reader.rereads() && reader.passes.empty() &&
          reader.doubted.empty() && reader.again == kNoMode;
      // The raw mode cannot reproduce a muted reader or a line synthesized from
      // trivia.
      if (reader.mutedMode != kNoMode ||
          (!cfg.newlineIn.empty() &&
           std::ranges::any_of(reader.actions, [&](const PackedAction& a) {
             return std::ranges::binary_search(cfg.lines, a.terminal);
           }))) {
        out.cache.readerOf.push_back(kNone);
        continue;
      }
      signature.assign(1, reader.mode);
      for (const PackedAction& a : reader.actions)
        signature.push_back(a.terminal);
      out.cache.readerOf.push_back(
          readers.try_emplace(signature, readers.size()).first->second);
    }
    for (std::uint32_t nt = 0; nt < p.gotos.size(); ++nt)
      for (const PackedGoto& site : p.gotos[nt])
        out.cache.sites.try_emplace(std::uint64_t{nt} << 32 | site.from,
                                    site.target);
  }
  if (!tied && out.cache.tied[p.states[state].mode].test(terminal)) return;
  struct Walk {
    const Cfg& cfg;
    const Packed& p;
    PrefixPredictions& predictions;
    // All arms start with the same held token, without a lexical tie or reread.
    bool oneToken;
    std::uint32_t depth, previous;
    // A branch saves its top and shares the frames below it.
    struct Frame {
      std::uint32_t state, parent, size;
    };
    std::vector<Frame> frames{{}};
    std::uint32_t head = 0;
    void push(std::uint32_t state) {
      frames.push_back({state, head, frames[head].size + 1});
      head = static_cast<std::uint32_t>(frames.size() - 1);
    }
    std::uint32_t state() const { return frames[head].state; }
    void save(std::vector<std::uint32_t>& stack) const {
      stack.resize(frames[head].size);
      for (auto i = head; i; i = frames[i].parent)
        stack[frames[i].size - 1] = frames[i].state;
    }
    // Frames 1 through stack.size() already hold the original prefix.
    bool unchanged(std::span<const std::uint32_t> stack) const {
      if (frames[head].size != stack.size()) return false;
      for (auto i = head; i > stack.size(); i = frames[i].parent)
        if (frames[i].state != stack[frames[i].size - 1]) return false;
      return true;
    }
    // States reached with a held token or, past the state count, by reading
    // one.
    std::vector<std::uint32_t> made{};
    // Past the frames it knows: how deep it went, and on what.
    std::uint32_t below = 0, missing = 0;
    // The last action lookup. kNone refuses the token, kUncertain may be a
    // split.
    std::uint32_t column = 0;
    bool reread = false;   // A reduction returns the held token to the lexer.
    bool crossed = false;  // A uniform goto popped below the known suffix.

    // Begins over `from`, with `context` available at depth `at`.
    void begin(std::uint32_t at, std::uint32_t context,
               std::span<const std::uint32_t> from) {
      depth = at;
      previous = context;
      frames.resize(1);
      resume(0);
      for (auto state : from) push(state);
    }

    void resume(std::uint32_t frame) {
      head = frame;
      made.clear();
      below = 0;
      missing = 0;
      predictions.cache.walked.next();
      column = 0;
      reread = crossed = false;
    }

    bool go(std::uint32_t target, bool held) {
      if (held && p.states[target].rereads()) {
        reread = true;
        return false;
      }
      const auto node =
          target + (held ? 0 : static_cast<std::uint32_t>(p.states.size()));
      if (!predictions.cache.walked.first(node)) return false;
      push(target);
      made.push_back(node);
      return true;
    }

    bool reduce(std::uint32_t production, bool held) {
      const Production& rule = cfg.productions[production];
      if (rule.tested() || rule.start || rule.implied) return false;
      if (rule.rhs.size() >= frames[head].size) {
        const auto wanted = below + rule.rhs.size() + 1 - frames[head].size;
        if (wanted != depth) {
          if (!oneToken || !predictions.singleGoto[rule.lhs] ||
              p.gotos[rule.lhs].empty()) {
            missing = static_cast<std::uint32_t>(wanted);
            return false;
          }
          // Only the goto target is known above the frame at this depth.
          head = 0;
          below = static_cast<std::uint32_t>(wanted - 1);
          crossed = true;
          return go(p.gotos[rule.lhs].front().target, held);
        }
        head = 0;
        push(previous);
        below = depth;
      } else {
        for (auto n = rule.rhs.size(); n; --n) head = frames[head].parent;
      }
      const auto site =
          predictions.cache.sites.find(std::uint64_t{rule.lhs} << 32 | state());
      return site != predictions.cache.sites.end() && go(site->second, held);
    }

    // The one action of the top state on `terminal`.
    bool on(std::uint16_t terminal, PackedAction& action) {
      const PackedState& reader = p.states[state()];
      if (reader.reduce != kNone) {
        action = {terminal, PackedAction::Kind::reduce, reader.reduce};
        return true;
      }
      column = one_actions(predictions.cache, cfg, p, state())[terminal];
      if (column >= kUncertain) return false;
      action = reader.actions[column];
      return true;
    }

    // Takes `action` on `terminal`, then the top state's, to its shift.
    bool shift(std::uint16_t terminal, PackedAction action) {
      for (;;) {
        if (action.kind == PackedAction::Kind::shift) {
          if (action.gap != kAnyGap) return false;
          push(action.value);
          return true;
        }
        if (action.kind != PackedAction::Kind::reduce ||
            !reduce(action.value, true) || !on(terminal, action))
          return false;
      }
    }

    bool reads_once() const {
      return std::ranges::all_of(
          made, [&](auto node) { return predictions.cache.plain[node]; });
    }

    bool reader(std::uint16_t shifted) {
      const auto read = static_cast<std::uint32_t>(p.states.size()) + state();
      predictions.cache.walked.first(read);
      made.push_back(read);
      while (p.states[state()].reduce != kNone)
        if (!reduce(p.states[state()].reduce, false)) return false;
      const auto top = state();
      return predictions.cache.readerOf[top] != kNone &&
             !(p.states[top].indents && p.endsLine.test(shifted));
    }

    // The conflict encountered by the last lookup on t.
    std::span<const PackedAction> stopped_fork(std::uint16_t t) const {
      if (column != kUncertain) return {};
      const auto top = state();
      if (!reads_once() || !predictions.cache.plain[top] ||
          predictions.cache.tied[p.states[top].mode].test(t))
        return {};
      const auto choices = std::ranges::equal_range(
          p.states[top].actions, t, {}, &PackedAction::terminal);
      return choices.size() > 1 ? std::span<const PackedAction>(choices)
                                : std::span<const PackedAction>{};
    }

    using Leaves =
        std::vector<std::pair<std::uint32_t, std::vector<std::uint32_t>>>;
    // Follow every nested choice on the held token to the stack that reads
    // next.
    bool follow(std::uint32_t initial, std::uint16_t t,
                std::span<const PackedAction> actions, std::uint32_t origin,
                VisitMarks& forks, Leaves& leaves) {
      struct Branch {
        std::uint32_t head;
        std::span<const PackedAction> actions;
      };
      begin(0, 0, std::span(&initial, 1));
      std::vector<Branch> pending{{head, actions}};
      while (!pending.empty()) {
        auto branch = std::move(pending.back());
        pending.pop_back();
        for (const auto& action : branch.actions) {
          resume(branch.head);
          const bool walked = shift(t, action) && reader(t);
          if (!reads_once()) return false;
          if (walked) {
            if (p.states[state()].whole) return false;
            save(leaves.emplace_back(origin, std::vector<std::uint32_t>{})
                     .second);
          } else if (column != kNone) {
            const auto choices = stopped_fork(t);
            if (choices.empty() || !forks.first(state())) return false;
            pending.emplace_back(head, choices);
          }
        }
      }
      return true;
    }
  };
  Walk w{cfg, p, out, !tied && !rereads, 0, 0};
  struct Arm {
    std::vector<std::uint32_t> stack;
    PrefixPredictions::Row* row = nullptr;
    PrefixPredictions::Loop* loop = nullptr;
  };
  std::vector<std::uint8_t> rowShifts;
  const auto intern_row = [&] {
    return std::to_address(
        out.cache.shifts.try_emplace(rowShifts, kNone).first);
  };
  const auto row_of = [&](std::uint32_t reader) -> PrefixPredictions::Row& {
    using enum PackedAction::Kind;
    auto& row = out.cache.rows[reader];
    if (row.shifts) return row;
    const auto& actions = p.states[reader].actions;
    const auto& columns = one_actions(out.cache, cfg, p, reader);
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
  // Drop only proven refusals. A nested choice also needs a proven shift.
  const auto next_shifts = [&](const std::vector<std::uint32_t>& stack,
                               bool nested) {
    auto& saved = out.cache.stacks[stack].next[nested];
    if (saved) return saved;
    const auto& row = row_of(stack.back());
    rowShifts = row.shifts->first;
    if (nested) rowShifts[kEndOfInput] = 1;
    if (row.tentative) {
      for (std::size_t t = 1; t < rowShifts.size(); ++t) {
        if (rowShifts[t] != 2) continue;
        w.begin(0, 0, stack);
        PackedAction step;
        const bool shifted = w.on(t, step) && w.shift(t, step);
        const bool plain = w.reads_once();
        if (plain && w.column == kNone)
          rowShifts[t] = 0;
        else if (nested && (!plain || !shifted))
          rowShifts[t] = 1;
      }
    }
    return saved = intern_row();
  };
  std::vector<std::uint32_t> contexts{0};
  std::vector<PrefixPlan> chose;
  std::uint32_t depth = 0;
  // The states `needed` frames under the cell's state, each a context.
  const auto deepen = [&](std::uint32_t needed) {
    depth = needed;
    const auto sources = out.ancestors(state, depth, p.states.size());
    contexts.insert(contexts.end(), sources.begin(), sources.end());
  };
  std::vector<Arm> arms(actions.size());
  // Certify unchanged stacks and the common reader of their exits once per
  // completed row.
  const auto loops_of = [&](Arm& arm) {
    const auto& stack = arm.stack;
    const auto& shifts = arm.row->shifts->first;
    if (arm.row->tentative || stack.size() < 2) return false;
    auto& saved = out.cache.stacks[stack].loop;
    if (saved) {
      arm.loop = &*saved;
      return arm.loop->shifts != nullptr;
    }
    arm.loop = &saved.emplace();
    if (std::ranges::find(shifts, 1) != shifts.end()) return false;
    rowShifts = shifts;
    std::uint32_t nextMode = kNone;
    bool repeats = false;
    for (const auto& action : p.states[stack.back()].actions) {
      const auto t = action.terminal;
      if (rowShifts[t] != 2) continue;
      w.begin(0, 0, stack);
      PackedAction step;
      const bool known = cfg.nesting(t) == Nesting::none && w.on(t, step) &&
                         w.shift(t, step) && w.reader(t) && w.reads_once();
      if (known && !w.crossed && w.unchanged(stack)) {
        rowShifts[t] = 3;
        repeats = true;
      } else {
        const auto mode = known ? p.states[w.state()].mode : kNoMode;
        nextMode = nextMode == kNone || nextMode == mode ? mode : kNoMode;
      }
    }
    if (repeats && nextMode < kNoMode) {
      arm.loop->shifts = intern_row();
      arm.loop->exitMode = static_cast<std::uint16_t>(nextMode);
    }
    return arm.loop->shifts != nullptr;
  };
  const auto mode_of = [&](std::size_t arm) {
    return p.states[arms[arm].stack.back()].mode;
  };
  std::vector<std::size_t> byMode;
  std::vector<PrefixArm> refs;
  const auto add_arm = [&](std::uint32_t mode, std::uint32_t row,
                           std::size_t origin, std::uint16_t held = kNoToken) {
    if (!std::in_range<std::uint16_t>(origin))
      throw Refused("too many arms in a prediction cell");
    refs.push_back({mode, row, static_cast<std::uint16_t>(origin), held});
  };
  const auto store_row = [&](PrefixPredictions::ShiftRows::value_type& entry) {
    auto& [shifts, row] = entry;
    if (row == kNone) {
      if (shifts.size() > kNone - out.shifts.size())
        throw Refused("too many prediction shifts");
      row = static_cast<std::uint32_t>(out.shifts.size());
      out.shifts.insert(out.shifts.end(), shifts.begin(), shifts.end());
    }
    return row;
  };
  const auto store_plan = [&](bool replay) {
    const auto count = refs.size();
    const auto [it, fresh] =
        out.plans.try_emplace(std::move(refs), out.armCount);
    if (fresh) {
      if (count > kPlanReplay - out.armCount)
        throw Refused("too many prediction arms");
      out.armCount += static_cast<std::uint32_t>(count);
    }
    return PrefixPlan{it->second | (replay ? kPlanReplay : 0u),
                      static_cast<std::uint32_t>(count)};
  };
  const auto plan_of = [&](bool plain) -> PrefixPlan {
    bool direct = false;
    for (auto& arm : arms) {
      arm.row = &row_of(arm.stack.back());
      direct |= arm.row->direct;
    }
    byMode.resize(arms.size());
    std::iota(byMode.begin(), byMode.end(), std::size_t{0});
    std::ranges::sort(byMode, {}, mode_of);
    bool winner = false;
    for (std::size_t first = 0; first < byMode.size() && !winner;) {
      auto end = direct ? first + 1 : byMode.size();
      while (end < byMode.size() &&
             mode_of(byMode[end]) == mode_of(byMode[first]))
        ++end;
      // Readers in one mode share a token. Before reductions, probe only when
      // more terminals distinguish one arm than leave several arms in play.
      const auto peers = std::span(byMode).subspan(first, end - first);
      unsigned unique = 0, shared = 0;
      for (std::size_t t = 1;
           t < arms.front().row->shifts->first.size() && !(direct && unique);
           ++t) {
        const auto possible = std::ranges::count_if(
            peers, [&](auto i) { return arms[i].row->shifts->first[t] == 2; });
        if (possible == 1)
          ++unique;
        else if (possible > 1)
          ++shared;
      }
      winner = direct ? unique != 0 : unique > shared;
      first = end;
    }
    if (!winner) return {};
    const bool repeats = plain && std::ranges::all_of(arms, loops_of);
    refs.clear();
    bool replay = repeats;
    for (std::size_t i = 0; i < arms.size(); ++i) {
      const auto& arm = arms[i];
      replay |= arm.row->tentative;
      auto* shifts = repeats ? arm.loop->shifts : arm.row->shifts;
      if (plain && arm.row->tentative) shifts = next_shifts(arm.stack, false);
      const auto row = store_row(*shifts);
      std::uint32_t mode = mode_of(i);
      if (repeats)
        mode = p.modeCount + out.readers
                                 .try_emplace({mode, row, arm.loop->exitMode},
                                              out.readers.size())
                                 .first->second;
      add_arm(mode, row, i, tied ? actions[i].terminal : kNoToken);
    }
    return store_plan(replay);
  };
  // Probe the next token in every reader a nested split can reach.
  const auto nested_plan = [&]() -> PrefixPlan {
    Walk::Leaves leaves;
    // Visit each split once across all origins, including converging arms.
    VisitMarks forks;
    for (std::uint32_t origin = 0; origin < actions.size(); ++origin)
      if (!w.follow(state, terminal, actions.subspan(origin, 1), origin, forks,
                    leaves))
        return {};
    struct Choice {
      std::uint32_t origin = kNone;
      std::uint8_t shift = 0;
      void add(std::uint32_t arm, std::uint8_t value) {
        if (!value) return;
        if (origin == kNone)
          origin = arm;
        else if (origin != arm)
          origin = kUncertain;
        shift = std::max(shift, value);
      }
      bool unique() const { return shift == 2 && origin < kUncertain; }
    };
    std::map<std::uint16_t, std::vector<Choice>> modes;
    const auto widthOfRow = cfg.terminals.size() + 1;
    for (const auto& [origin, stack] : leaves) {
      auto& row = modes.try_emplace(p.states[stack.back()].mode, widthOfRow)
                      .first->second;
      const auto& shifts = next_shifts(stack, true)->first;
      for (std::size_t t = 0; t < shifts.size(); ++t)
        row[t].add(origin, shifts[t]);
    }
    if (std::ranges::none_of(modes, [](const auto& mode) {
          return std::ranges::any_of(mode.second, &Choice::unique);
        }))
      return {};
    refs.clear();
    for (const auto& [mode, row] : modes) {
      std::map<std::uint32_t, std::vector<std::uint8_t>> rows;
      const auto first = std::ranges::find_if(row, &Choice::unique);
      const auto veto = first != row.end() ? first->origin : 0u;
      for (std::size_t t = 0; t < row.size(); ++t) {
        const auto choice = row[t];
        if (!choice.shift) continue;
        const bool unique = choice.unique();
        rows.try_emplace(unique ? choice.origin : veto, widthOfRow)
            .first->second[t] = unique ? 2 : 1;
      }
      for (auto& [origin, shifts] : rows) {
        rowShifts = std::move(shifts);
        add_arm(mode, store_row(*intern_row()), origin);
      }
    }
    return store_plan(true);
  };
  // Two reductions can shift through the same readers over different stacks.
  // Follow their common tokens until the readers distinguish the stacks.
  if (!tied && actions.size() == 2 &&
      actions[0].kind == PackedAction::Kind::reduce &&
      actions[1].kind == PackedAction::Kind::reduce) {
    auto& seen = out.cache.visited;
    seen.next();
    std::vector<std::uint32_t> stack;
    for (auto at = state; seen.first(at); at = out.predecessors[at].front()) {
      stack.push_back(at);
      if (out.predecessors[at].empty()) break;
    }
    std::ranges::reverse(stack);
    w.begin(0, 0, stack);
    struct Pair {
      std::array<std::uint32_t, 2> heads;
      std::size_t depth;
      std::array<std::uint16_t, 2> step;
    };
    const auto advance = [&](Pair& pair, std::uint16_t t,
                             std::span<const PackedAction> first) {
      for (std::size_t i = 0; i < pair.heads.size(); ++i) {
        w.resume(pair.heads[i]);
        PackedAction action;
        if (!first.empty())
          action = first[i];
        else if (!w.on(t, action) || action.kind != PackedAction::Kind::shift)
          return false;
        if (!w.shift(t, action) || !w.reader(t)) return false;
        pair.heads[i] = w.head;
      }
      return true;
    };
    Pair start{{w.head, w.head}, 0, {}};
    if (advance(start, terminal, actions) &&
        w.frames[start.heads[0]].state == w.frames[start.heads[1]].state) {
      std::vector<Pair> open{start};
      std::vector<std::array<std::uint16_t, 2>> prefix;
      seen.next();
      while (!open.empty()) {
        const auto pair = open.back();
        open.pop_back();
        prefix.resize(pair.depth);
        if (pair.depth) prefix.back() = pair.step;
        const auto left = w.frames[pair.heads[0]].state,
                   right = w.frames[pair.heads[1]].state;
        const auto plain = [&](auto reader) {
          return out.cache.plain[reader] &&
                 !out.cache.tied[p.states[reader].mode].any();
        };
        if (!plain(left) || !plain(right)) continue;
        if (out.cache.readerOf[left] != out.cache.readerOf[right]) {
          arms[0].stack.assign(1, left);
          arms[1].stack.assign(1, right);
          if (auto plan = plan_of(false); plan.code != kNone) {
            plan.code |= kPlanReplay;
            const auto context =
                out.stacks.try_emplace(std::move(stack), out.stacks.size())
                    .first->second;
            PrefixPredictions::Path path{context, plan, std::move(prefix)};
            out.cells[cell].fallback.code =
                kPlanRoute |
                out.paths.try_emplace(std::move(path), out.paths.size())
                    .first->second;
            return;
          }
        } else if (left == right && seen.first(left)) {
          for (const auto& a : p.states[left].actions) {
            if (a.kind != PackedAction::Kind::shift ||
                a.terminal == kEndOfInput || a.terminal == cfg.newline ||
                a.terminal == cfg.indent || a.terminal == cfg.dedent)
              continue;
            Pair next{
                pair.heads, pair.depth + 1, {p.states[left].mode, a.terminal}};
            if (advance(next, a.terminal, {})) open.push_back(next);
          }
        }
      }
    }
  }
  for (std::size_t context = 0; context < contexts.size(); ++context) {
    chose.emplace_back();
    std::uint32_t needed = 0;
    if (rereads) {
      // The stack takes the token where one action's walk shifts it and the
      // others' are refused; none of them where every walk is refused.
      std::uint32_t taker = kNone;
      bool told = true;
      for (std::uint32_t a = 0; a + 1 < actions.size(); ++a) {
        w.begin(depth, contexts[context], std::span(&state, 1));
        if (w.shift(terminal, actions[a])) {
          told = told && taker == kNone;
          taker = a;
        } else if (w.column != kNone) {
          told = false;
          if (needed == 0) needed = w.missing;
        }
      }
      if (told)
        chose.back().code =
            kPlanArm |
            (taker == kNone ? static_cast<std::uint32_t>(actions.size()) - 1
                            : taker);
      else if (depth == 0 && needed == 0)
        return;
      else if (depth == 0)
        deepen(needed);
      continue;
    }
    // The walks of the actions first, each to the state that reads the next
    // token: none may fail or meet another.
    out.cache.visited.next();
    std::size_t advanced = 0;
    bool repeatable = !tied && !cfg.newline;
    for (const PackedAction& action : actions) {
      w.begin(depth, contexts[context], std::span(&state, 1));
      bool walked =
          w.shift(action.terminal, action) && w.reader(action.terminal);
      if (walked) {
        for (const auto node : w.made) {
          if (!out.cache.visited.first(node)) {
            walked = false;
            break;
          }
          repeatable &= out.cache.plain[node];
        }
      }
      if (!walked) {
        needed = w.missing;
        break;
      }
      w.save(arms[advanced++].stack);
    }
    if (advanced != actions.size()) {
      if (depth == 0 && needed) {
        deepen(needed);
      } else if (w.oneToken) {
        // If the shift cannot lex another token, only the rereading reduction
        // remains.
        if (w.reread && advanced == 1 && actions.size() == 2 &&
            actions.front().kind == PackedAction::Kind::shift &&
            !p.states[arms.front().stack.back()].whole)
          chose.back() = {mode_of(0), 0};
        else if (depth == 0 && out.cache.plain[state] &&
                 !w.stopped_fork(terminal).empty())
          chose.back() = nested_plan();
      }
      continue;
    }
    const auto reader = out.cache.readerOf[arms.front().stack.back()];
    if (std::ranges::all_of(arms, [&](const Arm& r) {
          return out.cache.readerOf[r.stack.back()] == reader;
        })) {
      if (depth == 0) return;
      continue;
    }
    chose.back() = plan_of(repeatable);
  }
  // The plan most contexts take stands for all; the others are listed.
  const std::size_t first = depth == 0 ? 0 : 1;
  std::map<PrefixPlan, std::size_t> taken;
  for (std::size_t i = first; i < chose.size(); ++i) ++taken[chose[i]];
  if (taken.empty()) return;
  const auto fallback = std::ranges::max_element(taken, {}, [](const auto& t) {
                          return t.second;
                        })->first;
  if (fallback.code == kNone && taken.size() == 1) return;
  PrefixPredictions::Decision& decision = out.cells[cell];
  decision.depth = depth;
  decision.fallback = fallback;
  for (std::size_t i = first; i < chose.size(); ++i)
    if (chose[i] != fallback)
      decision.contexts.emplace_back(contexts[i], chose[i]);
}

// Each distinct row occupies one slice; callers index from its offset.
template <class T>
static std::vector<std::uint32_t> pack_rows(std::vector<T>& table,
                                            std::size_t width,
                                            std::size_t block = SIZE_MAX) {
  std::unordered_map<std::string_view, std::uint32_t> known;
  std::vector<T> packed;
  std::vector<std::uint32_t> offsets;
  for (std::size_t i = 0; i < table.size();) {
    const std::size_t n = std::min(block, width - i % width);
    const T* row = table.data() + i;
    std::string_view bytes(reinterpret_cast<const char*>(row), n * sizeof(T));
    const auto [where, fresh] =
        known.try_emplace(bytes, static_cast<std::uint32_t>(packed.size()));
    if (fresh) packed.insert(packed.end(), row, row + n);
    i += n;
    offsets.push_back(where->second);
  }
  table.swap(packed);
  return offsets;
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

Packed pack(Cfg& cfg, LexDfa dfa, const LexRivals& rivals,
            const LrAutomaton& automaton) {
  // A token is some text: the lexer's start ends none.
  if (dfa.nstates() > 1 && dfa.acceptSet[1] != 0)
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
  RunSets runs{out};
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
    const auto following =
        lexer_modes(cfg, dfa, rivals.takes, out, gaps, checked);
    std::vector<std::vector<std::uint16_t>> endsOf(cfg.terminals.size());
    for (std::size_t s = 1; s < dfa.nstates(); ++s)
      for (const auto& a : dfa.endings(s)) endsOf[a.term].push_back(s);
    mode_wins(cfg, dfa, following, rivals.guarded, out, endsOf);
    check_section_ends(cfg, dfa, out);
    out.paths = std::move(dfa.paths);
    first_bytes(cfg, dfa, runs, out, endsOf);
  }
  dfa.predecessors.clear();
  dropped_bytes(cfg, dfa, out);
  terminal_sets(cfg, dfa, out);
  out.matcher = std::move(dfa.matcher);
  out.matchNext = std::move(out.matcher.next);
  out.matchBlocks =
      pack_rows(out.matchNext, out.matcher.nclasses, LexBlocks::kWidth);
  out.matchOf =
      pack_rows(out.matchBlocks, LexBlocks::count(out.matcher.nclasses));
  out.monitors = std::move(dfa.monitors);
  out.waits = std::move(dfa.waits);
  // The automaton itself, as the runtime walks it: states that go alike
  // share their row.
  out.byteClass = dfa.classOf;
  out.lexClassCount = static_cast<std::uint16_t>(dfa.nclasses);
  out.lexNext = std::move(dfa.next);
  out.nextBlocks = pack_rows(out.lexNext, out.lexClassCount, LexBlocks::kWidth);
  out.nextOf = pack_rows(out.nextBlocks, LexBlocks::count(out.lexClassCount));
  out.onwardOf = pack_rows(out.lexOnward, out.onwardRow);
  out.lexAccept = std::move(dfa.acceptSet);
  out.acceptSets = std::move(dfa.acceptSets);
  return out;
}

}  // namespace cursiv::engine::gen
