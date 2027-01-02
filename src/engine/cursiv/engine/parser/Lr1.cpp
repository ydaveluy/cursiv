#include "cursiv/engine/parser/Lr1.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <unordered_map>

#include "cursiv/engine/grammar/StatePartition.hpp"
#include "cursiv/engine/grammar/StrongComponents.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"

namespace cursiv::engine::gen {

namespace {

// An item is a production and a dot, numbered in one sequence.
struct Items {
  explicit Items(const Cfg& cfg, std::vector<bool> blanks = {})
      : cfg(cfg),
        nterms(cfg.terminals.size()),
        every(nterms),
        none(cfg.regions.size()) {
    for (std::size_t t = 0; t < nterms; ++t) every.set(t);
    const std::size_t nnts = cfg.nonterminals;
    base.reserve(cfg.productions.size());
    for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
      Bits& names = asks.emplace_back(nterms);
      for (const Test& test : cfg.productions[p].tests)
        if (!test.unless)
          for (const std::uint16_t t : test.ahead) names.set(t);
      base.push_back(static_cast<std::uint32_t>(prod.size()));
      for (std::size_t dot = 0; dot <= cfg.productions[p].rhs.size(); ++dot) {
        prod.push_back(p);
        this->dot.push_back(static_cast<std::uint32_t>(dot));
      }
    }

    // The terminals its productions read, and not only its tests.
    Bits taken(nterms);
    for (const Production& q : cfg.productions)
      for (const Symbol symbol : q.rhs)
        if (is_terminal(symbol)) taken.set(symbol);
    // What each nonterminal may begin with, whether it may read nothing, and
    // whether it then lets any token follow: a production that reads nothing
    // and holds only before tokens it names begins with them instead.
    nullable = blanks.empty() ? cfg.nullable() : std::move(blanks);
    std::vector<bool> open(nnts);
    std::vector<Bits> lets(nnts);
    first.assign(nnts, Bits(nterms));
    // A production is read again only when a nonterminal it may begin with
    // changed.
    const auto leads = cfg.productionUsers();
    Worklist work(cfg.productions.size());
    work.all();
    while (!work.empty()) {
      const std::uint32_t at = work.take();
      const Production& p = cfg.productions[at];
      bool grew = false;
      bool allOpen = true;
      // Past symbols that let only some tokens follow them: those tokens.
      Bits gate;
      const auto begins = [&](std::uint16_t t) {
        if (first[p.lhs].test(t)) return;
        first[p.lhs].set(t);
        grew = true;
      };
      for (const Symbol s : p.rhs) {
        if (is_terminal(s)) {
          if (allOpen || (!gate.words().empty() && gate.test(s)))
            begins(static_cast<std::uint16_t>(s));
          allOpen = false;
          gate = Bits();
          break;
        }
        const std::uint32_t nt = index_of(s);
        if (nt != p.lhs) {
          if (allOpen) {
            grew |= first[p.lhs].merge(first[nt]);
          } else if (!gate.words().empty()) {
            Bits passed = first[nt];
            passed &= gate;
            grew |= first[p.lhs].merge(passed);
          }
        }
        if (!nullable[nt]) {
          allOpen = false;
          gate = Bits();
          break;
        }
        if (open[nt]) continue;
        if (lets[nt].words().empty() || (!allOpen && gate.words().empty())) {
          gate = Bits();
        } else if (allOpen) {
          gate = lets[nt];
        } else {
          gate &= lets[nt];
          if (!gate.any()) gate = Bits();
        }
        allOpen = false;
      }
      if (allOpen && p.testedOnly()) {
        gate = Bits(nterms);
        for (const Test& test : p.tests) {
          for (const std::uint16_t t : test.ahead) begins(t);
          if (!test.rereads()) continue;
          for (const std::uint16_t t : test.shadows)
            if (taken.test(t)) gate.set(t);
        }
        if (!gate.any()) gate = Bits();
      } else if (allOpen && !open[p.lhs]) {
        open[p.lhs] = true;
        grew = true;
      }
      if (!gate.words().empty()) {
        if (lets[p.lhs].words().empty()) lets[p.lhs] = Bits(nterms);
        grew |= lets[p.lhs].merge(gate);
      }
      if (!grew) continue;
      for (const std::uint32_t user : leads[p.lhs]) work.add(user);
    }
    // Past the symbol at each dot: what may come first, and whether nothing
    // may. Past its last symbol, a production whose tests name the tokens
    // that may come lets only those follow, as a test written there would.
    after.assign(prod.size(), Bits(nterms));
    afterNullable.assign(prod.size(), true);
    gateOf.assign(prod.size(), 0);
    std::map<Bits, std::uint32_t> gateAt;
    const auto gate_of = [&](Bits gate) -> std::uint32_t {
      if (!gate.any()) return 0;
      const auto [known, fresh] = gateAt.try_emplace(gate, 0);
      if (fresh) {
        gates.push_back(std::move(gate));
        known->second = static_cast<std::uint32_t>(gates.size());
      }
      return known->second;
    };
    for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
      const Production& q = cfg.productions[p];
      const std::vector<Symbol>& rhs = q.rhs;
      for (std::size_t dot = rhs.size(); dot-- > 0;) {
        const std::uint32_t item = base[p] + static_cast<std::uint32_t>(dot);
        if (dot + 1 == rhs.size()) {
          if (!q.testedOnly()) continue;
          Bits gate(nterms);
          for (const Test& test : q.tests) {
            for (const std::uint16_t t : test.ahead) after[item].set(t);
            if (!test.rereads()) continue;
            for (const std::uint16_t t : test.shadows)
              if (taken.test(t)) gate.set(t);
          }
          afterNullable[item] = false;
          gateOf[item] = gate_of(std::move(gate));
          continue;
        }
        const Symbol next = rhs[dot + 1];
        if (is_terminal(next)) {
          after[item].set(next);
          afterNullable[item] = false;
        } else {
          after[item] = first[index_of(next)];
          afterNullable[item] = false;
          if (open[index_of(next)]) {
            after[item].merge(after[item + 1]);
            afterNullable[item] = afterNullable[item + 1];
            gateOf[item] = gateOf[item + 1];
          } else if (!lets[index_of(next)].words().empty()) {
            Bits gate = lets[index_of(next)];
            Bits beyond = after[item + 1];
            beyond &= gate;
            after[item].merge(beyond);
            if (!afterNullable[item + 1]) {
              if (gateOf[item + 1] == 0) continue;
              gate &= gates[gateOf[item + 1] - 1];
            }
            gateOf[item] = gate_of(std::move(gate));
          }
        }
      }
    }
    // Per item, the terminals the bars at its dot and past it refuse.
    barredOf.assign(prod.size(), 0);
    for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
      const Production& q = cfg.productions[p];
      if (q.bars.empty()) continue;
      Bits refused(nterms);
      std::uint32_t set = 0;
      for (std::size_t b = q.bars.size(); b-- > 0;) {
        const auto& [dot, terms] = q.bars[b];
        if (std::ranges::any_of(terms,
                                [&](auto t) { return !refused.test(t); })) {
          for (const auto t : terms) refused.set(t);
          barred.push_back(refused);
          set = static_cast<std::uint32_t>(barred.size());
        }
        const auto first = barredOf.begin() + base[p];
        std::fill(first + (b == 0 ? 0 : q.bars[b - 1].first + 1),
                  first + dot + 1, set);
      }
    }
    // The nonterminals that read nothing whatever they derive: one that reads
    // something has the productions that use it read again.
    blank = nullable;
    work.all();
    while (!work.empty()) {
      const Production& q = cfg.productions[work.take()];
      if (!blank[q.lhs] || std::ranges::none_of(q.rhs, [&](Symbol s) {
            return is_terminal(s) || !blank[index_of(s)];
          }))
        continue;
      blank[q.lhs] = false;
      for (const auto user : leads[q.lhs]) work.add(user);
    }
    blankFrom.reserve(cfg.productions.size());
    for (const Production& q : cfg.productions)
      blankFrom.push_back(q.nullableSuffix(blank));
    // The trivia scopes a token is read under: per item those of the symbol at
    // its dot, per nonterminal those of the token after it. That token follows
    // the gap past the last token read, or the caller's where none was read.
    const bool scoped = cfg.regions.size() > 1;
    Bits outermost = none;
    outermost.set(0);
    under.assign(scoped ? prod.size() : 0, outermost);
    follows.assign(nnts, scoped ? none : outermost);
    begins = follows;
    if (scoped) {
      const auto passes = cfg.nullable(true);
      passFrom.reserve(cfg.productions.size());
      for (const Production& q : cfg.productions)
        passFrom.push_back(q.nullableSuffix(passes));
      begins[0] = follows[0] = outermost;
      for (const std::uint32_t condition : cfg.conditions) {
        const Production& reads = cfg.productions[condition];
        begins[reads.lhs] = none;
        begins[reads.lhs].set(reads.region);
        follows[reads.lhs] = begins[reads.lhs];
      }
      // How what is read so far may end: on a token, the next symbol's gap
      // coming after it, or past symbols that read nothing, the first one's
      // gap coming after them.
      struct Ending {
        bool token = false;
        Bits gaps;
        [[nodiscard]] bool blank() const { return !token && !gaps.any(); }
      };
      // Per nonterminal, how it may end. A gap of its own scope left last
      // ends it as a token does: what follows comes after its caller's gap.
      std::vector<Ending> endings(nnts, Ending{false, none});
      // Adds to `into` the scopes the symbol at `at` of `q` is read under:
      // `lead` where the symbols before it need read nothing. True where it
      // grew.
      const auto here = [&](Bits& into, const Production& q, std::size_t at,
                            bool lead, const Ending& was) {
        bool grew = was.token && !into.test(q.scope_at(at));
        if (grew) into.set(q.scope_at(at));
        grew |= into.merge(was.gaps);
        return (lead && into.merge(begins[q.lhs])) || grew;
      };
      const auto past = [&](const Production& q, std::size_t at, bool& lead,
                            Ending& was) {
        const Symbol s = q.rhs[at];
        if (is_terminal(s)) {
          lead = false;
          was.token = true;
          was.gaps.clear();
          return;
        }
        const std::uint32_t nt = index_of(s);
        if (!nullable[nt])
          was.gaps.clear();
        else if (was.token)
          was.gaps.set(q.scope_at(at));
        was.token = endings[nt].token;
        was.gaps.merge(endings[nt].gaps);
        lead = lead && nullable[nt];
      };
      // A production is read again where the scopes of its nonterminal grew,
      // and its users where the ways it may end did.
      Ending was{false, none};
      work.all();
      while (!work.empty()) {
        const std::uint32_t p = work.take();
        const Production& q = cfg.productions[p];
        bool lead = true;
        was.token = false;
        was.gaps.clear();
        for (std::size_t at = 0; at < q.rhs.size(); ++at) {
          if (!is_terminal(q.rhs[at])) {
            const std::uint32_t nt = index_of(q.rhs[at]);
            bool grew = here(begins[nt], q, at, lead, was);
            grew |= following(follows[nt], base[p] + at);
            if (grew)
              for (const std::uint32_t user : cfg.productionsOf[nt])
                work.add(user);
          }
          past(q, at, lead, was);
        }
        Ending& end = endings[q.lhs];
        const bool token = !end.token && (was.token || was.gaps.test(q.region));
        was.gaps.reset(q.region);
        if (end.gaps.merge(was.gaps) || token) {
          end.token = end.token || token;
          for (const std::uint32_t user : leads[q.lhs]) work.add(user);
        }
      }
      blankBefore.assign(prod.size(), false);
      for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
        const Production& q = cfg.productions[p];
        bool lead = true;
        was.token = false;
        was.gaps.clear();
        for (std::size_t at = 0; at <= q.rhs.size(); ++at) {
          blankBefore[base[p] + at] = was.blank();
          if (at == q.rhs.size()) break;
          under[base[p] + at].clear();
          here(under[base[p] + at], q, at, lead, was);
          past(q, at, lead, was);
        }
      }
    }
  }

  // Whether a test of production `p` names the end of input.
  [[nodiscard]] bool ends(std::uint32_t p) const {
    return std::ranges::any_of(cfg.productions[p].tests, &Test::namesEnd);
  }
  // Adds to `into` the scopes the token after production `p` is read under,
  // true where it grew: its own where it tests the end of input, those after
  // its nonterminal where another may come; `at` and `tail` stand in if given.
  bool behind(Bits& into, std::uint32_t p, const Bits* at = nullptr,
              const Bits* tail = nullptr) const {
    const Production& q = cfg.productions[p];
    bool grew = false;
    if (ends(p)) {
      if (at)
        grew = into.merge(*at);
      else {
        grew = !into.test(q.region);
        into.set(q.region);
      }
    }
    return (cfg.allowsFollowingToken(q) &&
            into.merge(tail ? *tail : follows[q.lhs])) ||
           grew;
  }
  // Adds to `into` the scopes of the token after the symbol at the dot of
  // `item`, true where it grew.
  bool following(Bits& into, std::uint32_t item) const {
    const std::uint32_t p = prod[item];
    const Production& q = cfg.productions[p];
    const std::size_t next = dot[item] + 1;
    bool grew = next < q.rhs.size() && !into.test(q.scope_at(next));
    if (grew) into.set(q.scope_at(next));
    return (next >= passFrom[p] && behind(into, p)) || grew;
  }
  // Adds to `into` the scopes of the token after the symbol at `item`'s dot
  // where it reads nothing, true where it grew: `at` while a token or tested
  // end may come in its production, those behind it where all past may pass.
  bool beyond(Bits& into, std::uint32_t item, const Bits& at,
              const Bits& tail) const {
    const std::uint32_t p = prod[item];
    if (blankBefore.empty()) return false;
    const bool grew =
        dot[item] + 1 < std::max(blankFrom[p], passFrom[p]) && into.merge(at);
    if (dot[item] + 1 < passFrom[p]) return grew;
    return (blank_before(item) ? behind(into, p, &at, &tail)
                               : behind(into, p)) ||
           grew;
  }

  [[nodiscard]] bool complete(std::uint32_t item) const {
    return dot[item] == cfg.productions[prod[item]].rhs.size();
  }
  [[nodiscard]] Symbol symbol(std::uint32_t item) const {
    return cfg.productions[prod[item]].rhs[dot[item]];
  }
  // The tokens the tests of production `p` name. A condition reads its own.
  [[nodiscard]] Bits named(std::uint32_t p) const {
    Bits names(nterms);
    for (const Test& test : cfg.productions[p].tests)
      for (const std::uint16_t t : test.ahead) names.set(t);
    return names;
  }
  const Cfg& cfg;
  const std::size_t nterms;
  Bits every, none;  // All terminals and no trivia scopes.
  std::vector<std::uint32_t> base, prod, dot;
  // Per production, the tokens its tests ask for.
  std::vector<Bits> asks;
  // Per nonterminal, the terminals it may begin with.
  std::vector<Bits> first;
  std::vector<Bits> after;
  std::vector<bool> afterNullable;
  // Per item, one more than its place in `barred`, 0 for none.
  std::vector<std::uint32_t> barredOf;
  std::vector<Bits> barred;
  std::vector<bool> nullable;
  // Per item, one more than its place in `gates`, 0 for none: what may come
  // after its production where the symbols past its dot let only that follow.
  std::vector<std::uint32_t> gateOf;
  std::vector<Bits> gates;
  // Per nonterminal, whether it reads nothing whatever it derives.
  std::vector<bool> blank;
  std::vector<Bits> under;
  std::vector<Bits> follows;
  // Per production, where the symbols to its end that may all read nothing
  // and let a token other than the end of input through begin, and where
  // those that read nothing whatever they derive do.
  std::vector<std::uint32_t> passFrom, blankFrom;
  // Per nonterminal, the scopes its first token is read under; per item,
  // whether the symbols before its dot read nothing, where scopes are told.
  std::vector<Bits> begins;
  std::vector<bool> blankBefore;
  [[nodiscard]] bool blank_before(std::uint32_t item) const {
    return !blankBefore.empty() && blankBefore[item];
  }
  // The scopes the token at the dot of `item` is read under.
  [[nodiscard]] const Bits& read_under(std::uint32_t item,
                                       const Bits& lead) const {
    if (under.empty()) return begins[0];
    return blank_before(item) ? lead : under[item];
  }
  // What the scopes told before the symbol an item reads leave to `next`, the
  // item past it: of its production's first token, of the token past it.
  [[nodiscard]] std::pair<const Bits&, const Bits&> told(
      std::uint32_t next, const Bits& lead, const Bits& tail) const {
    const bool blank = blank_before(next);
    const bool tailed = blank && dot[next] >= passFrom[prod[next]];
    return {blank ? lead : none, tailed ? tail : none};
  }
};

// A kernel item, the frames its production holds on the stack, and the
// scopes its context tells while the symbols before its dot read nothing: of
// its production's first token and of the token past it.
struct Position {
  std::uint32_t item;
  std::uint32_t height;
  Bits lead;
  Bits tail;
};

struct Start {
  Position position;
  Bits lookahead;
};

// A token that may read the text of a trivia ends what it may follow
// anywhere: where a state acts on it otherwise, such a production is also
// reduced on it, and the state reached reads its text again.
void pass_trivia(const Items& it, std::vector<LrState>& states) {
  const Cfg& cfg = it.cfg;
  if (std::ranges::all_of(cfg.regions,
                          [](const Region& r) { return r.shadows.empty(); }))
    return;
  // Per production, the terminals some state reduces it on.
  std::vector<Bits> ends(cfg.productions.size(), Bits(it.nterms));
  for (const LrState& state : states)
    for (const auto& [prod, on] : state.reduces) ends[prod].merge(on);
  std::map<Bits, Bits> shadows;
  Bits acts(it.nterms);
  for (LrState& state : states) {
    if (state.reduces.empty()) continue;
    acts.clear();
    for (const auto& [terminal, to] : state.shifts) acts.set(terminal);
    for (const auto& [prod, on] : state.reduces) acts.merge(on);
    for (const auto& [prod, then] : state.behind) {
      if (cfg.productions[prod].tested()) continue;
      const auto [known, fresh] = shadows.try_emplace(then, it.nterms);
      if (fresh) known->second = trivia_shadows(cfg, then);
      Bits add = known->second;
      add &= acts;
      add &= ends[prod];
      find_key(state.reduces, prod)->merge(add);
    }
  }
}

// The nonterminals a kernel opens, their lookaheads, and their trivia scopes.
class Closure {
 public:
  // Per set of tokens a gate lets follow: the marks, numbered past the
  // terminals, of the lookaheads that flow in less the other tokens.
  using Gated = std::map<Bits, Bits>;

  explicit Closure(const Items& it)
      : _it(it),
        _opened(it.cfg.nonterminals),
        _here(it.barred.empty() ? 0 : it.cfg.nonterminals),
        _gated(it.gates.empty() ? 0 : it.cfg.nonterminals),
        _gatedHere(it.gates.empty() ? 0 : _here.size()),
        _leads(it.cfg.nonterminals, it.none),
        _tails(_leads),
        _isOpen(it.cfg.nonterminals, false),
        _work(it.cfg.nonterminals) {}

  // Propagate lookaheads, then visit the kernel and the items it opens.
  // Advancing over a passed symbol leaves the stack height unchanged.
  template <class Take>
  void close(std::span<const Position> kernel, std::span<const Bits> la,
             Take&& take) {
    const auto seated = [&](std::size_t k) {
      const Position& pos = kernel[k];
      return At{pos.item, &_it.read_under(pos.item, pos.lead), &pos.lead,
                &pos.tail};
    };
    const auto opened = [&](std::uint32_t nt, std::uint32_t p) {
      return At{_it.base[p], &_leads[nt], &_leads[nt], &_tails[nt]};
    };
    for (std::size_t k = 0; k < kernel.size(); ++k)
      for (At at = seated(k); at.under; at = past(at))
        offer(at.item, la[k], la[k], nullptr, nullptr, *at.under, *at.tail);
    while (!_work.empty()) {
      const std::uint32_t nt = _work.take();
      for (const std::uint32_t p : _it.cfg.productionsOf[nt])
        for (At at = opened(nt, p); at.under; at = past(at))
          offer(at.item, _opened[nt], _here.empty() ? _opened[nt] : _here[nt],
                gated_of(_gated, nt), gated_of(_gatedHere, nt), *at.under,
                *at.tail);
    }
    for (std::size_t k = 0; k < kernel.size(); ++k)
      for (At at = seated(k); at.under; at = past(at))
        take(at.item, silent(at.item) ? barred(la[k], at.item) : la[k],
             *at.under, *at.lead, *at.tail, nullptr, kernel[k].height);
    for (const std::uint32_t nt : _open) {
      const bool passed = _it.cfg.passes(nonterminal(nt));
      for (const std::uint32_t p : _it.cfg.productionsOf[nt])
        for (At at = opened(nt, p); at.under; at = past(at)) {
          if (_it.complete(at.item) && passed && _it.cfg.productions[p].mute())
            break;
          if (!_here.empty() && silent(at.item))
            take(at.item, barred(_here[nt], at.item), *at.under, *at.lead,
                 *at.tail, gated_of(_gatedHere, nt), 0);
          else
            take(at.item, _opened[nt], *at.under, *at.lead, *at.tail,
                 gated_of(_gated, nt), 0);
        }
      _isOpen[nt] = false;
    }
    _open.clear();
  }

 private:
  // An item of the state: the scopes at its dot, and those its context tells.
  struct At {
    std::uint32_t item;
    const Bits* under;
    const Bits* lead;
    const Bits* tail;
  };
  // Advance over a symbol that passes. A null scope ends the walk.
  [[nodiscard]] At past(At at) const {
    if (_it.complete(at.item) || !_it.cfg.passes(_it.symbol(at.item)))
      return {};
    const std::uint32_t next = at.item + 1;
    const auto [lead, tail] = _it.told(next, *at.lead, *at.tail);
    return {next, &_it.read_under(next, lead), &lead, &tail};
  }
  // Opens the nonterminal at the dot of `item` with what may follow it: what
  // the item reads next, then `la` and `via` where that may be nothing; `here`
  // and `viaHere` stand for them where the nonterminal reads nothing.
  void offer(std::uint32_t item, const Bits& la, const Bits& here,
             const Gated* via, const Gated* viaHere, const Bits& scopes,
             const Bits& tail) {
    if (_it.complete(item) || is_terminal(_it.symbol(item))) return;
    const std::uint32_t nt = index_of(_it.symbol(item));
    bool grew = !_isOpen[nt];
    if (grew) {
      _isOpen[nt] = true;
      _open.push_back(nt);
      const auto words = la.words().size();
      _opened[nt].clear(words);
      if (!_here.empty()) _here[nt].clear(words);
      if (!_gated.empty()) _gated[nt].clear();
      if (!_gatedHere.empty()) _gatedHere[nt].clear();
      _leads[nt].clear();
      _tails[nt].clear();
    }
    grew |= _opened[nt].merge(_it.after[item]);
    grew |= inherit(_opened[nt], gated_of(_gated, nt), la, via, item);
    if (!_here.empty()) {
      grew |= _here[nt].merge(_it.after[item]);
      grew |= inherit(_here[nt], gated_of(_gatedHere, nt), barred(here, item),
                      viaHere, item);
    }
    grew |= _leads[nt].merge(scopes);
    grew |= _it.beyond(_tails[nt], item, scopes, tail);
    if (grew) _work.add(nt);
  }
  // Whether `item` is reduced where a bar stands: it is complete, or its
  // production reads nothing whatever it derives.
  [[nodiscard]] bool silent(std::uint32_t item) const {
    return _it.complete(item) || _it.blankFrom[_it.prod[item]] == 0;
  }
  [[nodiscard]] static Gated* gated_of(std::vector<Gated>& gated,
                                       std::uint32_t nt) {
    return gated.empty() ? nullptr : &gated[nt];
  }
  // Adds to `into` and `through` what the symbols past the dot of `item` let
  // follow of `la` and `via`: all of it where they may read nothing, else the
  // tokens their gate lets through and its marks. True where it added any.
  bool inherit(Bits& into, Gated* through, const Bits& la, const Gated* via,
               std::uint32_t item) {
    if (_it.afterNullable[item]) {
      bool grew = into.merge(la);
      if (via != nullptr)
        for (const auto& [gate, marks] : *via)
          grew |= pass(*through, gate, marks);
      return grew;
    }
    if (_it.gateOf[item] == 0) return false;
    const Bits& gate = _it.gates[_it.gateOf[item] - 1];
    _let = la;
    _let &= gate;
    bool grew = into.merge(_let);
    _marks = la;
    _marks.remove(_it.every);
    if (_marks.any()) grew |= pass(*through, gate, _marks);
    if (via != nullptr)
      for (const auto& [held, marks] : *via) {
        _both = held;
        _both &= gate;
        if (_both.any()) grew |= pass(*through, _both, marks);
      }
    return grew;
  }
  static bool pass(Gated& through, const Bits& gate, const Bits& marks) {
    const auto [at, fresh] = through.try_emplace(gate, marks);
    return fresh || at->second.merge(marks);
  }
  // `la` less what the bars at the dot of `item` and past it refuse.
  const Bits& barred(const Bits& la, std::uint32_t item) {
    const std::uint32_t at = _it.barredOf[item];
    if (at == 0) return la;
    _cut = la;
    _cut.remove(_it.barred[at - 1]);
    return _cut;
  }

  const Items& _it;
  std::vector<Bits> _opened, _here;
  // Per nonterminal opened, the lookaheads that flow in through gates.
  std::vector<Gated> _gated, _gatedHere;
  Bits _cut, _let, _marks, _both;
  std::vector<Bits> _leads, _tails;
  std::vector<bool> _isOpen;
  std::vector<std::uint32_t> _open;
  Worklist _work;
};

// The kernels the states start from: the grammar's, then one per condition
// in their order, each read in its scope up to the token after it. A condition
// is read whatever token follows; a text its scope passes is no token there.
std::vector<Start> start_kernels(const Items& it) {
  const Cfg& cfg = it.cfg;
  std::vector<Start> starts;
  const auto add = [&](std::uint32_t p) -> Bits& {
    const auto item = it.base[p];
    const Bits& scopes =
        it.blank_before(item) ? it.begins[cfg.productions[p].lhs] : it.none;
    return starts
        .emplace_back(Position{item, 0, scopes, scopes}, Bits(it.nterms))
        .lookahead;
  };
  add(0).set(0);
  const auto root = [&](std::size_t t) {
    return cfg.terminals[t].twin != 0 ? std::size_t{cfg.terminals[t].twin} : t;
  };
  Bits passed(it.nterms);
  for (const std::uint32_t condition : cfg.conditions) {
    const Region& scope = cfg.regions[cfg.productions[condition].region];
    passed.clear();
    for (const auto* list : {&scope.ignored, &scope.hidden})
      for (const std::uint16_t t : *list) passed.set(root(t));
    Bits& reads = add(condition);
    for (std::size_t t = 0; t < it.nterms; ++t)
      if (cfg.terminals[t].trivia == Trivia::none && !passed.test(root(t)))
        reads.set(t);
  }
  return starts;
}

// What flows into a lookahead: terminals of its own, the lookaheads of
// kernel items of its state, by their places, and those of kernel items less
// the tokens given with each.
struct Flow {
  Bits terminals;
  std::vector<std::uint32_t> from;
  std::vector<std::pair<std::uint32_t, Bits>> gated;
  // Visits those kernel items, each with the tokens it does not add.
  void each(auto&& visit) const {
    for (const std::uint32_t item : from) visit(item, terminals);
    for (const auto& [item, less] : gated) visit(item, less);
  }
};

// A state as its lookaheads leave it: its kernel, the cores it moves to, and
// what flows into the lookahead of each item of the kernels it moves to and
// of each production it reduces.
struct Core {
  std::vector<Position> kernel;
  std::vector<std::pair<Symbol, std::uint32_t>> edges;
  std::vector<std::vector<Flow>> moves;
  std::vector<std::pair<std::uint32_t, Flow>> reduces;
};

// The kernel items, their stack heights and their scopes identify the core.
std::vector<std::uint64_t> core_key(std::span<const Position> items) {
  std::vector<std::uint64_t> key;
  key.reserve(items.size() * (1 + 2 * items.front().lead.words().size()));
  for (const auto& pos : items) {
    key.push_back(std::uint64_t{pos.height} << 32 | pos.item);
    for (const Bits* scopes : {&pos.lead, &pos.tail})
      for (const std::uint64_t word : scopes->words()) key.push_back(word);
  }
  return key;
}

// The cores, from the start kernels on, each closed once with a mark in place
// of the lookahead of each of its kernel items, numbered past the terminals.
// An item reached twice requires a frame for the symbol before its dot.
std::optional<std::vector<Core>> try_cores(
    const Items& it, Closure& closure, const std::vector<Start>& starts,
    std::vector<std::uint32_t>& startCores, std::vector<bool>& kept) {
  const auto flow = [&](const Bits& la, const Closure::Gated* via) {
    Flow f{Bits(it.nterms), {}, {}};
    la.each([&](std::size_t b) {
      if (b < it.nterms)
        f.terminals.set(b);
      else
        f.from.push_back(static_cast<std::uint32_t>(b - it.nterms));
    });
    if (via != nullptr)
      for (const auto& [gate, marks] : *via) {
        Bits less = it.every;
        less.remove(gate);
        less.merge(f.terminals);
        marks.each([&](std::size_t b) {
          f.gated.emplace_back(static_cast<std::uint32_t>(b - it.nterms), less);
        });
      }
    return f;
  };
  std::vector<Core> cores;
  std::unordered_map<std::vector<std::uint64_t>, std::uint32_t, WordsHash> ids;
  const auto intern = [&](std::vector<Position> items) {
    const auto [at, fresh] = ids.try_emplace(
        core_key(items), static_cast<std::uint32_t>(cores.size()));
    if (fresh) cores.emplace_back().kernel = std::move(items);
    return at->second;
  };
  for (const Start& start : starts)
    startCores.push_back(intern({start.position}));
  struct Move {
    Position position;
    Flow flow;
  };
  // Whether it ends a condition: that holds, whatever else could be read there.
  const auto holds = [&](const Move& m) {
    const Production& q = it.cfg.productions[it.prod[m.position.item]];
    return q.start && !q.tested() && q.bars.empty() &&
           it.complete(m.position.item);
  };
  std::vector<Bits> marked;
  std::vector<std::uint32_t> heldBy(it.prod.size(), kNone);
  bool whole = true;
  for (std::uint32_t c = 0; c < cores.size(); ++c) {
    std::map<Symbol, std::vector<Move>> moves;
    std::vector<std::pair<std::uint32_t, Flow>> reduces;
    const auto& kernel = cores[c].kernel;
    marked.assign(kernel.size(), Bits(it.nterms + kernel.size()));
    for (std::size_t k = 0; k < marked.size(); ++k)
      marked[k].set(it.nterms + k);
    closure.close(
        kernel, marked,
        [&](std::uint32_t item, const Bits& la, const Bits&, const Bits& lead,
            const Bits& tail, const Closure::Gated* via, std::uint32_t height) {
          if (heldBy[item] == c && it.dot[item] != 0) {
            kept[index_of(
                it.cfg.productions[it.prod[item]].rhs[it.dot[item] - 1])] =
                true;
            whole = false;
            return;
          }
          heldBy[item] = c;
          if (it.complete(item)) {
            reduces.emplace_back(it.prod[item], flow(la, via));
            return;
          }
          const auto next = item + 1;
          const auto [first, past] = it.told(next, lead, tail);
          moves[it.symbol(item)].emplace_back(
              Position{next, height + 1, first, past}, flow(la, via));
        });
    for (auto& [symbol, way] : moves) {
      std::ranges::sort(way, {}, [](const Move& m) { return m.position.item; });
      if (const auto held = std::ranges::find_if(way, holds);
          held != way.end()) {
        way.erase(held + 1, way.end());
        way.erase(way.begin(), held);
      }
      std::vector<Position> positions;
      std::vector<Flow> flows;
      positions.reserve(way.size());
      flows.reserve(way.size());
      for (auto& m : way) {
        positions.push_back(std::move(m.position));
        flows.push_back(std::move(m.flow));
      }
      const auto target = intern(std::move(positions));
      cores[c].edges.emplace_back(symbol, target);
      cores[c].moves.push_back(std::move(flows));
    }
    std::ranges::sort(reduces, {}, [](const auto& r) { return r.first; });
    cores[c].reduces = std::move(reduces);
  }
  if (!whole) return std::nullopt;
  return cores;
}

// The states: per state its core, and per edge of its core the state it
// moves to.
struct Graph {
  Graph() = default;
  // One state per core.
  explicit Graph(const std::vector<Core>& cores) {
    for (std::uint32_t c = 0; c < cores.size(); ++c) {
      coreOf.push_back(c);
      std::vector<std::uint32_t>& edges = to.emplace_back();
      for (const auto& [symbol, target] : cores[c].edges)
        edges.push_back(target);
    }
  }
  std::vector<std::uint32_t> coreOf;
  std::vector<std::vector<std::uint32_t>> to;
};

// The kernel items of a graph's states as nodes, numbered state by state.
struct Nodes {
  Nodes(const std::vector<Core>& cores, const Graph& g)
      : first(g.coreOf.size() + 1, 0) {
    for (std::size_t s = 0; s < g.coreOf.size(); ++s)
      first[s + 1] = first[s] + static_cast<std::uint32_t>(
                                    cores[g.coreOf[s]].kernel.size());
  }
  [[nodiscard]] std::size_t size() const { return first.back(); }
  // Per state, its first node; the last entry is the count.
  std::vector<std::uint32_t> first;
};

// No terminal: the filter of an edge that keeps every one.
const Bits kNoTerminal;

// Edges between nodes, by source: what a node's set gains crosses each of its
// edges to the target's set, less the edge's filter.
struct Relation {
  // Forward moves seed lookaheads. Reversing them carries relevance back
  // through the same edges.
  Relation(const std::vector<Core>& cores, const Graph& g, const Nodes& nodes,
           std::span<Bits> lookaheads = {})
      : first(nodes.size() + 1, 0) {
    const auto moves = [&](auto visit) {
      for (std::size_t s = 0; s < g.coreOf.size(); ++s) {
        const Core& core = cores[g.coreOf[s]];
        for (std::size_t e = 0; e < core.moves.size(); ++e) {
          auto target = nodes.first[g.to[s][e]];
          for (const Flow& flow : core.moves[e])
            visit(nodes.first[s], target++, flow);
        }
      }
    };
    moves([&](auto base, auto target, const Flow& flow) {
      if (!lookaheads.empty()) lookaheads[target].merge(flow.terminals);
      flow.each([&](auto from, const Bits&) {
        ++first[(lookaheads.empty() ? target : base + from) + 1];
      });
    });
    for (std::size_t x = 1; x < first.size(); ++x) first[x] += first[x - 1];
    to.resize(first.back());
    filter.resize(to.size());
    auto at = first;
    moves([&](auto base, auto target, const Flow& flow) {
      flow.each([&](auto from, const Bits& less) {
        const auto edge = at[lookaheads.empty() ? target : base + from]++;
        to[edge] = lookaheads.empty() ? base + from : target;
        // The target has the terminals of its own already.
        filter[edge] = lookaheads.empty() || &less != &flow.terminals
                           ? &less
                           : &kNoTerminal;
      });
    });
  }
  std::vector<std::uint32_t> first, to;
  std::vector<const Bits*> filter;
};

// Settle each component before passing its sets on. Converged paths cross
// downstream edges once, even when their facts arrive separately.
void spread(const Relation& r, std::vector<Bits>& sets) {
  std::vector<std::uint32_t> component(sets.size()), members, starts{0};
  strong_components(r.first, r.to, [&](auto part) {
    for (const auto x : part)
      component[x] = static_cast<std::uint32_t>(starts.size() - 1);
    members.insert(members.end(), part.begin(), part.end());
    starts.push_back(static_cast<std::uint32_t>(members.size()));
  });
  std::vector<Bits> gained(sets.size());
  Worklist work(gained.size());
  Bits delta, add;
  for (std::size_t c = starts.size() - 1; c-- > 0;) {
    const auto part =
        std::span(members).subspan(starts[c], starts[c + 1] - starts[c]);
    const bool filtered = std::ranges::any_of(part, [&](auto x) {
      for (auto e = r.first[x]; e < r.first[x + 1]; ++e)
        if (component[r.to[e]] == c && r.filter[e]->any()) return true;
      return false;
    });
    if (!filtered) {
      Bits& all = sets[part.front()];
      for (const auto x : part.subspan(1)) all.merge(sets[x]);
      for (const auto x : part.subspan(1)) sets[x] = all;
    } else {
      for (const auto x : part) {
        gained[x] = sets[x];
        if (sets[x].any()) work.add(x);
      }
      while (!work.empty()) {
        const auto x = work.take();
        delta = gained[x];
        gained[x].clear();
        for (auto e = r.first[x]; e < r.first[x + 1]; ++e) {
          const auto y = r.to[e];
          if (component[y] != c) continue;
          add = delta;
          add.remove(*r.filter[e]);
          add.remove(sets[y]);
          if (!add.any()) continue;
          sets[y].merge(add);
          gained[y].merge(add);
          work.add(y);
        }
      }
    }
    for (const auto x : part)
      for (auto e = r.first[x]; e < r.first[x + 1]; ++e) {
        const auto y = r.to[e];
        if (component[y] == c) continue;
        add = sets[x];
        sets[y].merge(add.remove(*r.filter[e]));
      }
  }
}

// The lookaheads of the kernel items of `g`, a set per node: what flows into
// each, then what spreads along the moves, those of `starts` given.
std::vector<Bits> lookaheads(const Items& it, const std::vector<Core>& cores,
                             const Graph& g, const Nodes& nodes,
                             const std::vector<Start>& starts,
                             const std::vector<std::uint32_t>& startStates) {
  std::vector<Bits> la(nodes.size(), Bits(it.nterms));
  for (std::size_t i = 0; i < starts.size(); ++i)
    la[nodes.first[startStates[i]]].merge(starts[i].lookahead);
  const Relation r(cores, g, nodes, la);
  spread(r, la);
  return la;
}

// The states, from the starts on: one per core and part of its kernel items'
// lookaheads that `rel` keeps.
Graph split(const std::vector<Core>& cores, const Nodes& perCore,
            const std::vector<Bits>& rel, const std::vector<Start>& starts,
            const std::vector<std::uint32_t>& startCores,
            std::vector<std::uint32_t>& startStates) {
  Graph g;
  // A state's key: its core, then the words of its kernel items' parts.
  std::unordered_map<std::vector<std::uint64_t>, std::uint32_t, WordsHash> ids;
  std::vector<std::vector<Bits>> parts;
  Bits let;
  const auto intern = [&](std::uint32_t c, std::vector<Bits>&& part) {
    std::vector<std::uint64_t> key{c};
    for (std::size_t k = 0; k < part.size(); ++k) {
      part[k] &= rel[perCore.first[c] + k];
      key.insert(key.end(), part[k].words().begin(), part[k].words().end());
    }
    const auto [at, fresh] = ids.try_emplace(
        std::move(key), static_cast<std::uint32_t>(parts.size()));
    if (fresh) {
      g.coreOf.push_back(c);
      parts.push_back(std::move(part));
    }
    return at->second;
  };
  startStates.clear();
  for (std::size_t i = 0; i < starts.size(); ++i)
    startStates.push_back(intern(startCores[i], {starts[i].lookahead}));
  for (std::uint32_t s = 0; s < parts.size(); ++s) {
    const Core& core = cores[g.coreOf[s]];
    std::vector<std::uint32_t> to;
    for (std::size_t e = 0; e < core.edges.size(); ++e) {
      std::vector<Bits> part;
      for (const Flow& f : core.moves[e]) {
        Bits& la = part.emplace_back(f.terminals);
        f.each([&](std::uint32_t from, const Bits& less) {
          let = parts[s][from];
          la.merge(let.remove(less));
        });
      }
      to.push_back(intern(core.edges[e].second, std::move(part)));
    }
    g.to.push_back(std::move(to));
  }
  return g;
}

LrState facts(const Items& it, Closure& closure,
              std::span<const Position> kernel,
              std::span<const Bits> lookahead) {
  LrState state;
  const Cfg& cfg = it.cfg;
  state.kernel.reserve(kernel.size());
  for (const Position& pos : kernel)
    state.kernel.push_back({it.prod[pos.item], it.dot[pos.item], pos.height});
  state.scopes = Bits(cfg.regions.size());
  // Per item before a terminal, the terminal and the scopes it is read under.
  std::vector<std::pair<std::uint16_t, const Bits*>> reads;
  closure.close(
      kernel, lookahead,
      [&](std::uint32_t item, const Bits& la, const Bits& at, const Bits&,
          const Bits& tail, const Closure::Gated*, std::uint32_t) {
        // The token that comes where a bar stands is read as one it refuses.
        if (const auto* bar =
                find_key(cfg.productions[it.prod[item]].bars, it.dot[item])) {
          for (const std::uint16_t t : *bar) {
            state.barred.push_back(t);
            if (t != kEndOfInput) state.named.push_back(t);
          }
        }
        if (!it.complete(item)) {
          if (is_terminal(it.symbol(item)))
            reads.emplace_back(static_cast<std::uint16_t>(it.symbol(item)),
                               &at);
          return;
        }
        const Production& p = cfg.productions[it.prod[item]];
        const bool head = it.blank_before(item) && at.any_but(p.region);
        auto& scopes =
            state.behind.emplace_back(it.prod[item], state.scopes).second;
        // The end of input is read under the scope that names it.
        const bool ended = p.rhs.empty() && it.ends(it.prod[item]);
        it.behind(scopes, it.prod[item], head && !ended ? &at : nullptr,
                  head ? &tail : nullptr);
        // Tests reduce on the tokens they name or all that may follow but
        // those. The state reads both what follows and what the test names.
        if (p.tests.empty()) {
          state.reduces.emplace_back(it.prod[item], la);
          return;
        }
        Bits on(it.nterms);
        Bits through(it.nterms);
        const Bits names = it.named(it.prod[item]);
        names.each([&](std::size_t t) {
          if (t != kEndOfInput)
            state.named.push_back(static_cast<std::uint16_t>(t));
        });
        state.waits.emplace_back(it.prod[item], la);
        for (const Test& test : p.tests) {
          through.clear();
          if (test.unless || test.ahead.empty()) through = la;
          if (test.rereads())
            la.each([&](std::size_t t) {
              if (t != kEndOfInput)
                state.named.push_back(static_cast<std::uint16_t>(t));
            });
          for (const std::uint16_t t : test.ahead) {
            if (test.unless)
              through.reset(t);
            else if (t != kEndOfInput || la.test(t))
              through.set(t);
          }
          // A shadow may satisfy a positive test. A held end can also fail a
          // negative test's spelling check when another scope skipped its gap.
          for (const std::uint16_t s : test.shadows)
            if ((!test.unless || s == kEndOfInput) && la.test(s))
              through.set(s);
          on.merge(through);
        }
        if (on.any()) state.reduces.emplace_back(it.prod[item], std::move(on));
      });
  std::ranges::sort(state.reduces, {}, [](const auto& r) { return r.first; });
  std::ranges::sort(state.waits, {}, [](const auto& w) { return w.first; });
  std::ranges::sort(state.behind);
  std::ranges::sort(reads, {}, [](const auto& read) { return read.first; });
  for (const auto& [terminal, at] : reads)
    if (state.governs.empty() || state.governs.back().first != terminal)
      state.governs.emplace_back(terminal, *at);
    else
      state.governs.back().second.merge(*at);
  for (const auto& [terminal, scopes] : state.governs)
    state.scopes.merge(scopes);
  for (const auto& [prod, scopes] : state.behind) state.scopes.merge(scopes);
  return state;
}

// Which operator an operand belongs to: where a node of level `l` is whole and
// an operator of level `m` comes, the tighter level takes it; at one level its
// grouping tells, or forbids both: the state refuses the token.
class InfixOrder {
 public:
  explicit InfixOrder(const Items& it)
      : _it(it),
        _places(it.cfg.productions.size()),
        _opens(it.cfg.infixes.size()) {
    for (std::uint32_t x = 0; x < it.cfg.infixes.size(); ++x) {
      const Infix& table = it.cfg.infixes[x];
      for (std::uint32_t l = 0; l < table.levels.size(); ++l) {
        _places[table.levels[l].node] = {x, l, table.levels[l].past};
        if (table.levels[l].group == Association::Prefix) continue;
        it.first[table.levels[l].operators].each([&](std::size_t t) {
          _opens[x].emplace_back(static_cast<std::uint16_t>(t), l);
        });
      }
      std::ranges::sort(_opens[x]);
    }
  }

  void settle(LrState& state) const {
    if (_opens.empty()) return;
    const Cfg& cfg = _it.cfg;
    // The terminals on which the state does not begin the operator that comes;
    // the copies of nodes it reduces where the operator's tests fail.
    Bits unread(_it.nterms);
    std::vector<std::tuple<std::uint32_t, std::uint16_t, std::uint32_t>> past;
    bool emptied = false;
    for (auto& [prod, on] : state.reduces) {
      const auto [x, l, copies] = _places[prod];
      if (x == kNone) continue;
      unread.clear();
      // Where the token begins operators of several levels, a reading
      // stays where one of them lets it.
      on.each([&](std::size_t t) {
        const auto [from, to] =
            std::ranges::equal_range(_opens[x], static_cast<std::uint16_t>(t),
                                     {}, [](const auto& o) { return o.first; });
        if (from == to) return;
        const auto [before, coming] = cfg.infixes[x].order(
            l, std::ranges::subrange(from, to) | std::views::values);
        if (!before) {
          on.reset(t);
          if (const auto* copy =
                  find_key(copies, static_cast<std::uint16_t>(t)))
            past.emplace_back(*copy, static_cast<std::uint16_t>(t), prod);
        }
        if (!coming) unread.set(t);
        if (!before && !coming) {
          state.barred.push_back(static_cast<std::uint16_t>(t));
          state.named.push_back(static_cast<std::uint16_t>(t));
        }
      });
      if (!unread.any()) continue;
      // An operator begins with a token the state shifts, or with a symbol
      // that reads nothing, which it reduces.
      std::erase_if(state.shifts, [&](const auto& shift) {
        return unread.test(shift.first);
      });
      for (auto& [begun, with] : state.reduces)
        if (state.height(cfg, begun) == 0 && with.intersects(unread)) {
          with.remove(unread);
          emptied = emptied || !with.any();
        }
    }
    if (emptied)
      std::erase_if(state.reduces,
                    [](const auto& reduce) { return !reduce.second.any(); });
    // A copy is reduced where its node is, under the node's scopes.
    for (const auto& [copy, t, original] : past) {
      auto at = std::ranges::lower_bound(state.reduces, copy, {},
                                         [](const auto& r) { return r.first; });
      if (at == state.reduces.end() || at->first != copy) {
        at = state.reduces.emplace(at, copy, Bits(_it.nterms));
        if (const auto* scopes = find_key(state.behind, original)) {
          const auto first = [](const auto& b) { return b.first; };
          state.behind.insert(
              std::ranges::lower_bound(state.behind, copy, {}, first),
              {copy, *scopes});
        }
      }
      at->second.set(t);
    }
  }

 private:
  // Per infix node: its table, level and guarded copies.
  struct Place {
    std::uint32_t table = kNone, level = kNone;
    std::span<const std::pair<std::uint16_t, std::uint32_t>> past{};
  };
  const Items& _it;
  std::vector<Place> _places;
  // Per table, the terminals that begin binary or postfix operators, each
  // with the level of those operators; ascending.
  std::vector<std::vector<std::pair<std::uint16_t, std::uint32_t>>> _opens;
};

// What a core reduces a production on: its flow, `la` being the lookaheads of
// its kernel.
Bits reduced_on(const Flow& f, std::span<const Bits> la) {
  Bits on = f.terminals, let;
  f.each([&](std::uint32_t from, const Bits& less) {
    let = la[from];
    on.merge(let.remove(less));
  });
  return on;
}

// The kernel items of each core that supply the terminals of its `cells`.
std::vector<Bits> seeds_of(const Items& it, const std::vector<Core>& cores,
                           const Nodes& nodes, const std::vector<Bits>& la,
                           const std::vector<Bits>& cells) {
  std::vector<Bits> seeds(nodes.size(), Bits(it.nterms));
  Bits let;
  for (std::uint32_t c = 0; c < cores.size(); ++c) {
    if (!cells[c].any()) continue;
    const auto at = nodes.first[c];
    for (const auto& [prod, flow] : cores[c].reduces) {
      Bits mark = reduced_on(flow, std::span(la).subspan(at));
      mark &= cells[c];
      flow.each([&](std::uint32_t from, const Bits& less) {
        let = mark;
        seeds[at + from].merge(let.remove(less));
      });
    }
  }
  return seeds;
}

// Per core, the tokens its tests ask for that may follow, and whose text may be
// read as another where they may not: by the core, or before it by another
// action than the one they took. Adds them to `cells`.
std::vector<Bits> wanted_of(const Items& it, const std::vector<Core>& cores,
                            const Nodes& nodes, const std::vector<Bits>& la,
                            const std::vector<RivalRow>& takes,
                            const Bits& always, std::vector<Bits>& cells) {
  const std::size_t n = cores.size(), nnts = it.cfg.nonterminals;
  std::vector<Bits> wanted(n, Bits(it.nterms));
  Bits asked(it.nterms);
  for (const Bits& names : it.asks) asked.merge(names);
  if (!asked.any()) return wanted;
  const auto rivals = [&](const Bits& read) {
    Bits found(it.nterms);
    read.each([&](std::size_t t) { found.merge(takes[t]); });
    found &= asked;
    return found;
  };
  // Per core, the tokens asked for whose rivals it reads, and those handed on
  // to it. Per reduction, the tokens it is made on, and those among them whose
  // rivals another action of the core reads.
  std::vector<Bits> contested = wanted, handed = wanted;
  std::vector<std::vector<Bits>> on(n), parted(n);
  // Per nonterminal, the tokens its reductions hand on, and the cores it leads
  // to.
  std::vector<Bits> reduced(nnts, Bits(it.nterms));
  std::vector<std::vector<std::uint32_t>> past(nnts);
  Bits once, twice, both;
  for (std::uint32_t c = 0; c < n; ++c) {
    const Core& core = cores[c];
    once = always;
    for (const auto& [symbol, to] : core.edges)
      if (is_terminal(symbol))
        once.set(symbol);
      else
        past[index_of(symbol)].push_back(to);
    for (const auto& [prod, flow] : core.reduces) once.merge(it.asks[prod]);
    twice = once;
    for (const auto& [prod, flow] : core.reduces) {
      both = on[c].emplace_back(
          reduced_on(flow, std::span(la).subspan(nodes.first[c])));
      both &= once;
      twice.merge(both);
      once.merge(on[c].back());
    }
    contested[c] = rivals(once);
    for (const Bits& own : on[c]) {
      both = once;
      both.remove(own).merge(twice);
      parted[c].push_back(rivals(both) &= own);
    }
  }
  for (auto& to : past) sort_unique(to);
  Worklist work(n);
  work.all();
  while (!work.empty()) {
    const std::uint32_t c = work.take();
    for (std::size_t r = 0; r < on[c].size(); ++r) {
      const std::uint32_t nt =
          it.cfg.productions[cores[c].reduces[r].first].lhs;
      both = on[c][r];
      both &= handed[c];
      both.merge(parted[c][r]);
      if (!reduced[nt].merge(both)) continue;
      for (const std::uint32_t to : past[nt])
        if (handed[to].merge(reduced[nt])) work.add(to);
    }
  }
  for (std::uint32_t c = 0; c < n; ++c) {
    contested[c].merge(handed[c]);
    for (std::size_t r = 0; r < on[c].size(); ++r) {
      const auto& [prod, flow] = cores[c].reduces[r];
      both = on[c][r];
      both &= it.asks[prod];
      both &= contested[c];
      wanted[c].merge(both.remove(flow.terminals));
    }
    cells[c].merge(wanted[c]);
  }
  return wanted;
}

// Rivalled holds the terminals a core reduces on only as rivals of a token
// read: they change how the text is cut. Cells hold those its contexts must
// agree on: these and those it has a choice on. With `lalr`, only the rivals it
// has a choice on, those an implied token gives way on, and the rivalled ones
// that change the answer of a test.
void cells_of(const Items& it, Closure& closure, const std::vector<Core>& cores,
              const Nodes& nodes, const std::vector<Bits>& la,
              const std::vector<RivalRow>& takes, const InfixOrder& infix,
              const Bits& always, std::vector<Bits>& cells,
              std::vector<Bits>& rivalled, bool lalr) {
  const std::size_t n = it.nterms;
  Bits shifted(n), once(n), twice(n), read(n), own(n), rivals(n), told(n),
      mark(n), named(n);
  std::vector<Bits> on;
  for (std::uint32_t c = 0; c < cores.size(); ++c) {
    const Core& core = cores[c];
    if (core.reduces.empty()) continue;
    shifted.clear();
    for (const auto& [symbol, to] : core.edges)
      if (is_terminal(symbol)) shifted.set(symbol);
    once = shifted;
    twice.clear();
    own.clear();
    on.assign(core.reduces.size(), Bits(n));
    for (std::size_t r = 0; r < core.reduces.size(); ++r) {
      const Flow& f = core.reduces[r].second;
      on[r] = reduced_on(f, std::span(la).subspan(nodes.first[c]));
      told = on[r];
      told &= once;
      twice.merge(told);
      once.merge(on[r]);
      own.merge(f.terminals);
    }
    read = once;
    read.merge(always);
    rivals.clear();
    read.each([&](std::size_t t) { rivals.merge(takes[t]); });
    told = once;
    told &= rivals;
    told.remove(shifted);
    told.remove(own);
    rivalled[c] = told;
    if (lalr) {
      for (std::size_t r = 0; r < core.reduces.size(); ++r)
        if (it.cfg.productions[core.reduces[r].first].implied)
          rivals.merge(on[r]);
      twice &= rivals;
    }
    told.merge(twice);
    if (!told.any()) continue;
    // Without a choice to split on, only the tokens that may stand in the place
    // of one a test begins with matter: they change its answer.
    if (lalr || (core.reduces.size() == 1 && !shifted.any())) {
      LrState state =
          facts(it, closure, core.kernel,
                std::span(la).subspan(nodes.first[c], core.kernel.size()));
      infix.settle(state);
      if (lalr || reduced_alone(it.cfg, state) != kNone) {
        named.clear();
        for (const std::uint16_t t : state.barred) named.set(t);
        for (const auto& [prod, tokens] : state.waits) {
          named.merge(it.named(prod));
          for (const Test& test : it.cfg.productions[prod].tests)
            if (test.condition != 0) named.merge(it.first[it.cfg.asked(test)]);
        }
        mark = twice;
        named.each([&](std::size_t t) { mark.merge(takes[t]); });
        if (!(told &= mark).any()) continue;
      }
    }
    cells[c] = told;
  }
}

// Parts of the states of one core that decide alike on each terminal of their
// `cells`, each state in the first that takes it, then split until each moves
// to one part on each symbol. Per state, its part, numbered by first state.
std::vector<std::uint32_t> join_states(
    const Items& it, const std::vector<LrState>& states, const Graph& g,
    const std::vector<Bits>& cells, const std::vector<RivalRow>& takes,
    const std::vector<Bits>& wanted, const Bits& always) {
  const std::size_t n = states.size();
  // Every core is reachable. With one state per core all parts are singletons.
  if (n == cells.size()) {
    std::vector<std::uint32_t> part(n);
    std::iota(part.begin(), part.end(), 0u);
    return part;
  }
  // What a state decides on a terminal of its core's cells: free, blocked
  // (not read, where it reads a rival), or the actions it takes, each set
  // numbered from 2 on.
  constexpr std::uint32_t kFree = 0, kBlocked = 1;
  std::map<std::vector<std::uint32_t>, std::uint32_t> actionIds;
  std::vector<std::vector<std::uint32_t>> ofCore(cells.size());
  for (std::uint32_t s = 0; s < n; ++s) ofCore[g.coreOf[s]].push_back(s);
  Bits read(it.nterms), rivals(it.nterms);
  std::vector<std::uint32_t> actions, partOf(n);
  std::uint32_t parts = 0;
  for (std::size_t c = 0; c < ofCore.size(); ++c) {
    auto& statesOf = ofCore[c];
    if (statesOf.empty()) continue;
    if (statesOf.size() == 1 || !cells[c].any()) {
      for (auto s : statesOf) partOf[s] = parts;
      ++parts;
      continue;
    }
    std::unordered_map<std::uint64_t, std::size_t> choices;
    using Decision = std::pair<std::size_t, std::size_t>;
    std::vector<std::vector<Decision>> rows;
    for (const auto s : statesOf) {
      auto& row = rows.emplace_back();
      const LrState& state = states[s];
      read = always;
      for (const auto& [terminal, to] : state.shifts) read.set(terminal);
      for (const auto& [prod, on] : state.reduces) read.merge(on);
      for (const std::uint16_t t : state.named) read.set(t);
      rivals.clear();
      read.each([&](std::size_t t) { rivals.merge(takes[t]); });
      cells[c].each([&](std::size_t t) {
        actions.clear();
        if (find_key(state.shifts, t)) actions.push_back(kNone);
        for (const auto& [prod, on] : state.reduces) {
          if (!on.test(t)) continue;
          actions.push_back(prod);
          // One that only its test names may be another that follows.
          const Bits* const follows = find_key(state.waits, prod);
          if (wanted[c].test(t) && follows != nullptr && !follows->test(t))
            actions.push_back(kNone);
        }
        std::uint32_t value = rivals.test(t) ? kBlocked : kFree;
        if (!actions.empty())
          value =
              actionIds
                  .try_emplace(actions,
                               static_cast<std::uint32_t>(actionIds.size() + 2))
                  .first->second;
        if (value != kFree) {
          const auto key = std::uint64_t{t} << 32 | value;
          row.emplace_back(
              t, choices.try_emplace(key, choices.size()).first->second);
        }
      });
    }
    // Fill the earliest compatible groups, 64 at a time. Rejected rows can
    // never join this block as its groups only gain decisions.
    std::vector<std::uint64_t> fixed(it.nterms), same(choices.size());
    std::vector<std::uint32_t> placed;
    const auto block = [&](std::vector<std::uint32_t>& pending) {
      for (const auto i : placed)
        for (const auto [cell, choice] : rows[i])
          fixed[cell] = same[choice] = 0;
      placed.clear();
      unsigned used = 0;
      std::size_t left = 0;
      for (const auto i : pending) {
        std::uint64_t fits = ~std::uint64_t{0};
        for (const auto [cell, choice] : rows[i]) {
          fits &= ~fixed[cell] | same[choice];
          if (!fits) break;
        }
        if (!fits) {
          pending[left++] = i;
          continue;
        }
        const unsigned group = std::countr_zero(fits);
        partOf[statesOf[i]] = parts + group;
        used = std::max(used, group + 1);
        const auto bit = std::uint64_t{1} << group;
        placed.push_back(i);
        for (const auto [cell, choice] : rows[i]) {
          fixed[cell] |= bit;
          same[choice] |= bit;
        }
      }
      pending.resize(left);
      parts += used;
    };
    std::vector<std::uint32_t> pending(statesOf.size());
    std::iota(pending.begin(), pending.end(), 0u);
    block(pending);
    if (pending.empty()) continue;
    // Decisions made by every remaining row partition the search: no group
    // can join across keys. Free cells still use first-compatible order.
    std::vector<std::size_t> count(it.nterms);
    for (const auto i : pending)
      for (const auto [cell, choice] : rows[i]) ++count[cell];
    std::unordered_map<std::vector<std::uint64_t>, std::vector<std::uint32_t>,
                       WordsHash>
        byKey;
    std::vector<std::uint64_t> key;
    for (const auto i : pending) {
      key.clear();
      auto& row = rows[i];
      auto keep = row.begin();
      for (const auto d : row)
        if (count[d.first] == pending.size())
          key.push_back(d.second);
        else
          *keep++ = d;
      row.erase(keep, row.end());
      byKey[key].push_back(i);
    }
    for (auto& [decisions, batch] : byKey)
      while (!batch.empty()) block(batch);
  }
  // Every transition into an LR core has the symbol before its dot.
  parts = refine_partition(partOf, parts, 1, [&](auto add) {
    for (std::uint32_t s = 0; s < n; ++s)
      for (const auto target : g.to[s]) add(s, target, 0);
  });
  // Parts numbered in the order of their first state: the start stays 0.
  std::vector<std::uint32_t> number(parts, kNone);
  std::uint32_t next = 0;
  for (auto& b : partOf) {
    if (number[b] == kNone) number[b] = next++;
    b = number[b];
  }
  return partOf;
}

}  // namespace

std::vector<std::uint32_t> left_components(const Cfg& cfg,
                                           const std::vector<bool>& nullable) {
  std::vector<std::uint32_t> starts{0}, edges;
  for (const auto& rules : cfg.productionsOf) {
    for (const auto p : rules) {
      const Production& q = cfg.productions[p];
      const auto solid = std::ranges::find_if(q.rhs, [&](Symbol s) {
        return is_terminal(s) || nullable.empty() || !nullable[index_of(s)];
      });
      for (auto s = q.rhs.begin(); s != q.rhs.end(); ++s) {
        if (!is_terminal(*s)) edges.push_back(index_of(*s));
        if (s == solid) break;
      }
      if (solid != q.rhs.end()) continue;
      for (const Test& test : q.tests)
        if (test.condition != 0) edges.push_back(cfg.asked(test));
    }
    starts.push_back(static_cast<std::uint32_t>(edges.size()));
  }
  std::vector<std::uint32_t> group(cfg.nonterminals);
  strong_components(starts, edges, [&](auto members) {
    for (const auto nt : members) group[nt] = members.front();
  });
  return group;
}

void split_leads(Cfg& cfg) {
  auto blanks = cfg.nullable();
  const auto group = left_components(cfg, blanks);
  for (const Production& q : cfg.productions)
    for (const Test& test : q.tests)
      if (test.condition != 0 && group[q.lhs] == group[cfg.asked(test)])
        throw Refused("a condition asks for itself before it reads a token");
  std::vector<bool> hidden(cfg.productions.size());
  bool recursive = false;
  for (std::size_t q = 0; q < hidden.size(); ++q) {
    const Production& p = cfg.productions[q];
    for (std::size_t at = 0; at < p.rhs.size() && !is_terminal(p.rhs[at]);
         ++at) {
      const auto nt = index_of(p.rhs[at]);
      if (at != 0 && group[nt] == group[p.lhs]) hidden[q] = recursive = true;
      if (!blanks[nt]) break;
    }
  }
  if (!recursive && cfg.regions.size() < 2) return;
  const Items it(cfg, std::move(blanks));
  // Split, a repetition is no fold: its turns rank before its bases.
  const auto turns = [&](std::uint32_t q) {
    const Production& p = cfg.productions[q];
    return p.prefixTurn != Production::PrefixTurn::none ||
           (!p.rhs.empty() && !is_terminal(p.rhs[0]) &&
            group[index_of(p.rhs[0])] == group[p.lhs]);
  };
  for (const std::vector<std::uint32_t>& of : cfg.productionsOf)
    if (std::ranges::any_of(of, turns))
      for (const std::uint32_t q : of)
        if (!turns(q))
          cfg.productions[q].rank += static_cast<std::uint32_t>(hidden.size());
  // Keep the sources used to form alternatives stable as productions grow.
  std::unordered_map<std::uint32_t, Production> originals;
  const auto source = [&](std::uint32_t q) -> const Production& {
    return originals.try_emplace(q, cfg.productions[q]).first->second;
  };
  // The productions an infix table names stay as they are.
  std::vector<bool> fixed(cfg.nonterminals, false);
  for (const Infix& table : cfg.infixes)
    for (const Infix::Level& level : table.levels) {
      fixed[cfg.productions[level.node].lhs] = true;
      fixed[level.operators] = true;
    }
  const auto nullable = [&](Symbol s) {
    return !is_terminal(s) && it.nullable[index_of(s)];
  };
  // Per nonterminal, its copy that reads nothing and its copy that reads
  // something, made where asked.
  std::vector<std::uint32_t> empty(cfg.nonterminals, kNone),
      full(cfg.nonterminals, kNone);
  std::vector<std::pair<std::uint32_t, bool>> asked;
  const auto copy = [&](Symbol s, bool reads) -> Symbol {
    const std::uint32_t nt = index_of(s);
    if (!reads && it.blank[nt]) return s;
    std::uint32_t& made = (reads ? full : empty)[nt];
    if (made == kNone) {
      made = cfg.nonterminals++;
      asked.emplace_back(nt, reads);
    }
    return nonterminal(made);
  };
  // The nonterminals whose way to read nothing tests or writes.
  std::vector<bool> acts(cfg.nonterminals);
  const auto users = cfg.productionUsers();
  std::vector<std::uint32_t> acting;
  const auto act = [&](std::uint32_t q) {
    const Production& p = cfg.productions[q];
    if (acts[p.lhs] || !std::ranges::all_of(p.rhs, nullable)) return;
    acts[p.lhs] = true;
    acting.insert(acting.end(), users[p.lhs].begin(), users[p.lhs].end());
  };
  for (std::uint32_t q = 0; q < hidden.size(); ++q) {
    const Production& p = cfg.productions[q];
    if (p.entry != kNone || p.tested() || p.implied) act(q);
  }
  while (!acting.empty()) {
    const std::uint32_t q = acting.back();
    acting.pop_back();
    act(q);
  }
  // Gives `each` the ways `p` reads something, the ways it reads nothing, or
  // both. A nullable prefix has two forms: it read a token, or it stayed empty,
  // and is left out before a call that starts the rule again. Each pair extends
  // the preceding pair by one symbol and keeps the scopes and takes of the
  // symbols it reads.
  const auto ways = [&](const Production& p, bool reads, bool blank,
                        auto&& each) {
    const auto& rhs = p.rhs;
    Symbol read = kNone, skipped = kNone;
    std::size_t i = 0;
    // `made` reads `sym` past the prefix it skipped.
    const auto lead = [&](Production& made, Symbol sym) {
      if (i == 0 || is_terminal(sym) || group[index_of(sym)] != group[p.lhs])
        return;
      if (std::any_of(rhs.begin(), rhs.begin() + static_cast<std::ptrdiff_t>(i),
                      [&](Symbol s) { return acts[index_of(s)]; }))
        throw Refused(
            "a condition, an implied token or an empty node stands before a "
            "call that starts its rule again");
      made.erase(0, 1);
    };
    for (; i + 1 < rhs.size() && nullable(rhs[i]); ++i) {
      const Symbol sym = rhs[i];
      const bool canRead = reads && !it.blank[index_of(sym)];
      if (i == 0) {
        if (canRead) read = copy(sym, true);
        skipped = copy(sym, false);
        continue;
      }
      const auto extend = [&](Symbol lhs, Symbol before, Symbol after) {
        if (lhs == kNone) lhs = nonterminal(cfg.nonterminals++);
        Production& pair = cfg.productions.emplace_back();
        pair.lhs = index_of(lhs);
        pair.rule = p.rule;
        pair.alternative = p.alternative;
        pair.rhs = {before, after};
        pair.region = p.region;
        // Past the first pair, a pair reads the one before it, not the prefix.
        pair.prefixTurn = i > 1 && p.prefixTurn == Production::PrefixTurn::reads
                              ? Production::PrefixTurn::led
                              : p.prefixTurn;
        if (!p.scopes.empty()) pair.scopes = {p.scope_at(0), p.scope_at(i)};
        if (!p.takes.empty())
          pair.takes = {i == 1 ? p.takes[0] : kNone, p.takes[i]};
        return lhs;
      };
      Symbol next = kNone;
      if (read != kNone) next = extend(next, read, sym);
      if (canRead) {
        next = extend(next, skipped, copy(sym, true));
        lead(cfg.productions.back(), sym);
      }
      read = next;
      skipped = extend(kNone, skipped, copy(sym, false));
    }
    if (rhs.empty()) {
      if (blank) each({}, 0);
      return;
    }
    const auto finish = [&](Symbol prefix, Symbol at) -> Production& {
      const auto folded = i == 0 ? 0 : i - 1;
      std::vector<Symbol> way(rhs.begin() + folded, rhs.end());
      if (i != 0) way.front() = prefix;
      way[i - folded] = at;
      return each(std::move(way), folded);
    };
    if (read != kNone) finish(read, rhs[i]);
    if (!nullable(rhs[i])) {
      lead(finish(skipped, rhs[i]), rhs[i]);
    } else {
      if (reads && !it.blank[index_of(rhs[i])])
        lead(finish(skipped, copy(rhs[i], true)), rhs[i]);
      if (blank) finish(skipped, copy(rhs[i], false));
    }
  };
  // A pair stands for the symbols folded into it: it takes nothing, a turn
  // that read the prefix leads with it, and the rest keep their scopes and
  // takes.
  const auto replace = [](Production& p, std::vector<Symbol> rhs,
                          std::size_t folded) -> Production& {
    p.erase(1, folded);
    if (folded != 0 && !p.takes.empty()) p.takes[0] = kNone;
    if (folded != 0 && p.prefixTurn == Production::PrefixTurn::reads)
      p.prefixTurn = Production::PrefixTurn::led;
    p.rhs = std::move(rhs);
    return p;
  };
  // The productions a nullable symbol begins, each split at most once.
  std::vector<std::vector<std::uint32_t>> begun(cfg.nonterminals);
  const auto split = [&](std::uint32_t q) {
    bool first = true;
    const Production& from = source(q);
    ways(from, true, true,
         [&](std::vector<Symbol>&& rhs, std::size_t folded) -> Production& {
           Production& made = std::exchange(first, false)
                                  ? cfg.productions[q]
                                  : cfg.productions.emplace_back(from);
           return replace(made, std::move(rhs), folded);
         });
  };
  // A production that tests the end of input reads it after its symbols.
  for (std::uint32_t q = 0; q < hidden.size(); ++q) {
    const Production& p = cfg.productions[q];
    if (fixed[p.lhs] || p.rhs.size() < (it.ends(q) ? 1u : 2u) ||
        !nullable(p.rhs[0]))
      continue;
    if (hidden[q] || it.begins[p.lhs].any_but(p.region))
      split(q);
    else if (index_of(p.rhs[0]) != p.lhs)
      begun[index_of(p.rhs[0])].push_back(q);
  }
  while (!asked.empty()) {
    const auto [nt, reads] = asked.back();
    asked.pop_back();
    // A prefix read by its copy in one production is read by it in all.
    if (reads)
      for (const std::uint32_t q : begun[nt]) split(q);
    const std::uint32_t made = (reads ? full : empty)[nt];
    for (const std::uint32_t q : cfg.productionsOf[nt]) {
      const Production& p = source(q);
      const auto add = [&](std::vector<Symbol>&& rhs,
                           std::size_t folded) -> Production& {
        cfg.productions.push_back(p);
        cfg.productions.back().lhs = made;
        return replace(cfg.productions.back(), std::move(rhs), folded);
      };
      if (reads || std::ranges::all_of(p.rhs, nullable))
        ways(p, reads, !reads, add);
    }
  }
  cfg.index_productions();
}

void shadow_tests(Cfg& cfg, const std::vector<RivalRow>& reads) {
  Bits shadow(cfg.terminals.size()), trivia(cfg.terminals.size());
  for (const auto& scope : cfg.regions)
    for (const auto* list : {&scope.ignored, &scope.hidden})
      for (auto t : *list) trivia.set(t);
  std::vector<bool> narrower;
  for (Region& scope : cfg.regions) {
    shadow.clear();
    Bits foreign = trivia;
    for (const auto* list : {&scope.ignored, &scope.hidden})
      for (const std::uint16_t t : *list) {
        shadow.merge(reads[t]);
        foreign.reset(t);
      }
    narrower.push_back(foreign.any());
    shadow.each([&](std::size_t s) {
      if (cfg.terminals[s].trivia == Trivia::none)
        scope.shadows.push_back(static_cast<std::uint16_t>(s));
    });
  }
  for (Production& p : cfg.productions)
    for (Test& test : p.tests) {
      if (test.ahead.empty()) continue;
      shadow.clear();
      for (const std::uint16_t t : cfg.regions[p.region].shadows) shadow.set(t);
      for (const std::uint16_t t : test.ahead)
        if (t != kEndOfInput && !test.elected) shadow.merge(reads[t]);
      for (const std::uint16_t t : test.ahead) shadow.reset(t);
      // A held end may stand past trivia this scope would have stopped at, and
      // acts as a dedent where a level is open.
      if (test.namesEnd()) {
        if (narrower[p.region]) shadow.set(kEndOfInput);
        if (cfg.dedent != 0) shadow.set(cfg.dedent);
      }
      shadow.each([&](std::size_t s) {
        if (cfg.terminals[s].trivia == Trivia::none)
          test.shadows.push_back(static_cast<std::uint16_t>(s));
      });
    }
}

static bool atomic_test(const Production& q) {
  return q.rhs.empty() && q.tests.size() == 1 && !q.implied && !q.start &&
         q.entry == kNone;
}

Bits trivia_of(const Cfg& cfg, const Bits& scopes) {
  Bits out(cfg.terminals.size());
  scopes.each([&](std::size_t r) {
    for (const std::uint16_t t : cfg.regions[r].ignored) out.set(t);
    for (const std::uint16_t t : cfg.regions[r].hidden) out.set(t);
  });
  return out;
}

Bits trivia_shadows(const Cfg& cfg, const Bits& scopes) {
  Bits out(cfg.terminals.size());
  scopes.each([&](std::size_t r) {
    for (const std::uint16_t t : cfg.regions[r].shadows) out.set(t);
  });
  return out;
}

std::uint32_t reduced_alone(const Cfg& cfg, const LrState& state) {
  if (!state.shifts.empty() || state.reduces.size() != 1 ||
      !state.barred.empty())
    return kNone;
  const std::uint32_t lone = state.reduces.front().first;
  const Production& q = cfg.productions[lone];
  const bool emptyNode =
      state.height(cfg, lone) == 0 && q.entry != kNone &&
      cfg.rows[cfg.entries[q.entry].action]->kind == WriteKind::create;
  return lone != 0 && (!q.tested() || q.conditionedOnly()) &&
                 (q.start || !emptyNode)
             ? lone
             : kNone;
}

// The state `state` goes to on `x`, kNone where it has no edge on it.
static std::uint32_t target(const LrState& state, Symbol x) {
  const auto* to = is_terminal(x) ? find_key(state.shifts, x)
                                  : find_key(state.gotos, index_of(x));
  return to ? *to : kNone;
}

// `state` once its stack refused token `t`, read as one of `takers` in its
// place, but for the tested alternatives that read `t`: their tests answered on
// it. None where nothing is read and no trivia may be, `passed`.
static std::optional<LrState> rest_of(const Items& it, const LrState& state,
                                      std::uint16_t t, const Bits& takers,
                                      bool passed) {
  if (std::ranges::find(state.barred, t) != state.barred.end())
    return std::nullopt;
  LrState rest = state;
  rest.gotos.clear();
  rest.waits.clear();
  rest.reduces.clear();
  Bits kept(it.nterms), read(it.nterms);
  for (const std::uint16_t bar : state.barred) kept.set(bar);
  std::vector<std::uint32_t> gone;
  for (const auto& [prod, tokens] : state.waits) {
    Bits reads = it.named(prod);
    reads.merge(tokens);
    if (reads.test(t)) {
      gone.push_back(prod);
    } else {
      kept.merge(reads);
      rest.waits.emplace_back(prod, tokens).second &= takers;
    }
  }
  for (const auto& [prod, tokens] : state.reduces) {
    Bits on = tokens;
    if (!(on &= takers).any() || std::ranges::binary_search(gone, prod))
      continue;
    read.merge(on);
    rest.reduces.emplace_back(prod, std::move(on));
  }
  std::erase_if(rest.shifts,
                [&](const auto& shift) { return !takers.test(shift.first); });
  for (const auto& [terminal, to] : rest.shifts) read.set(terminal);
  std::erase_if(rest.named, [&](std::uint16_t name) {
    return !kept.test(name) || !takers.test(name);
  });
  if (!passed && !read.any()) return std::nullopt;
  return rest;
}

// Whether all that `state` does on the tokens `next` is what it does on `t`:
// reductions without tests.
static bool same_way(const Items& it, const LrState& state, const Bits& next,
                     std::uint16_t t) {
  const auto among = [&](std::uint16_t name) { return next.test(name); };
  return target(state, t) == kNone &&
         std::ranges::none_of(
             state.shifts, among,
             &std::pair<std::uint16_t, std::uint32_t>::first) &&
         std::ranges::none_of(state.named, among) &&
         std::ranges::all_of(state.reduces, [&](const auto& reduce) {
           const bool left = reduce.second.intersects(next);
           return reduce.second.test(t) == left &&
                  !(left && it.cfg.productions[reduce.first].tested());
         });
}

// Each nonterminal that can pass without a frame stands for its first
// mute production by rank whose symbols can all pass.
static std::vector<std::uint32_t> passed_of(const Cfg& cfg,
                                            std::vector<bool>& kept) {
  for (const Production& q : cfg.productions) {
    // Keep the last reduction before a scope end so recovery can stop
    // before the trivia that its end test refuses.
    if (!q.rhs.empty() && !is_terminal(q.rhs.back()) &&
        !cfg.allowsFollowingToken(q))
      kept[index_of(q.rhs.back())] = true;
    // A take needs the suffix from its symbol to the end of the reduction.
    for (std::size_t i = 0; i < q.takes.size(); ++i)
      if (q.takes[i] != kNone) {
        for (const Symbol s : std::span(q.rhs).subspan(i))
          if (!is_terminal(s)) kept[index_of(s)] = true;
        break;
      }
    for (const auto& [dot, terms] : q.bars)
      if (dot < q.rhs.size() && !is_terminal(q.rhs[dot]))
        kept[index_of(q.rhs[dot])] = true;
  }
  for (const Infix& table : cfg.infixes)
    for (const Infix::Level& level : table.levels) kept[level.operators] = true;
  std::vector<std::uint32_t> passed(cfg.nonterminals, kNone);
  cfg.eachNullable([&](std::uint32_t p) {
    const Production& q = cfg.productions[p];
    if (p == 0 || kept[q.lhs] || !q.mute()) return false;
    auto& best = passed[q.lhs];
    const bool first = best == kNone;
    if (first ||
        std::pair{q.rank, p} < std::pair{cfg.productions[best].rank, best})
      best = p;
    return first;
  });
  return passed;
}

// The cores of `cfg`, whose nonterminals they cannot pass are reduced.
static std::vector<Core> cores_of(Cfg& cfg, const Items& it, Closure& closure,
                                  const std::vector<Start>& starts,
                                  std::vector<std::uint32_t>& startCores,
                                  std::vector<bool> kept = {}) {
  kept.resize(cfg.nonterminals);
  cfg.passed.clear();
  for (;;) {
    cfg.passed = passed_of(cfg, kept);
    startCores.clear();
    if (auto made = try_cores(it, closure, starts, startCores, kept))
      return std::move(*made);
  }
}

std::vector<std::size_t> shift_counts(Cfg& cfg) {
  const Items it(cfg);
  Closure closure(it);
  std::vector<std::uint32_t> startCores;
  const std::vector<Core> cores =
      cores_of(cfg, it, closure, start_kernels(it), startCores);
  cfg.passed.clear();
  const auto spelling = [&](std::size_t t) {
    return GrammarWord::key(cfg.terminals[t].text);
  };
  std::unordered_map<std::uint64_t, std::size_t> alike;
  for (const Core& core : cores)
    for (const Symbol symbol : core.edges | std::views::keys)
      if (is_terminal(symbol)) ++alike[spelling(symbol)];
  std::vector<std::size_t> counts(it.nterms);
  for (std::size_t t = 0; t < it.nterms; ++t) counts[t] = alike[spelling(t)];
  return counts;
}

std::vector<std::vector<std::uint32_t>> LrAutomaton::entered() const {
  std::vector<std::vector<std::uint32_t>> out(states.size());
  for (std::uint32_t s = 0; s < stacked; ++s) {
    for (const auto& [terminal, to] : states[s].shifts) out[to].push_back(s);
    for (const auto& [nt, to] : states[s].gotos) out[to].push_back(s);
  }
  return out;
}

// Per terminal, those whose row holds it.
static std::vector<Bits> turned(const std::vector<RivalRow>& rows) {
  std::vector<Bits> of(rows.size(), Bits(rows.size()));
  for (std::size_t u = 0; u < rows.size(); ++u)
    for (const auto& [block, mask] : rows[u])
      for (std::uint64_t bits = mask; bits != 0; bits &= bits - 1)
        of[block * 64u + static_cast<std::size_t>(std::countr_zero(bits))].set(
            u);
  return of;
}

// A test that only refuses tokens becomes a bar in all the productions that
// read it, or in none: the copies of a production keep one shape.
static void bar_tests(Cfg& cfg, const std::vector<RivalRow>& takes) {
  if (std::ranges::none_of(cfg.productions, atomic_test)) return;
  std::vector<const Test*> refuses(cfg.nonterminals, nullptr);
  for (std::uint32_t nt = 0; nt < cfg.nonterminals; ++nt) {
    const auto& ways = cfg.productionsOf[nt];
    if (ways.size() != 1) continue;
    const auto& q = cfg.productions[ways.front()];
    if (!atomic_test(q)) continue;
    const Test& test = q.tests.front();
    if (test.unless && !test.ahead.empty() && test.condition == 0 &&
        test.gap == Test::Gap::any && test.shadows.empty() && !test.elected)
      refuses[nt] = &test;
  }
  if (std::ranges::none_of(refuses,
                           [](const Test* test) { return test != nullptr; }))
    return;
  const auto refusal = [&](Symbol s) -> const Test* {
    return is_terminal(s) ? nullptr : refuses[index_of(s)];
  };
  // What a test refuses may not be what its production reads next.
  const Items it(cfg);
  for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
    const auto& rhs = cfg.productions[p].rhs;
    for (std::size_t at = 0; at < rhs.size(); ++at)
      if (const Test* test = refusal(rhs[at]);
          test && std::ranges::any_of(test->ahead, [&](std::uint16_t t) {
            return it.after[it.base[p] + at].test(t);
          }))
        refuses[index_of(rhs[at])] = nullptr;
  }
  // Nor may another alternative read its text, or a trivia before one.
  const std::vector<Bits> takers = turned(takes);
  if (std::ranges::any_of(refuses, [&](const Test* test) {
        return test != nullptr &&
               std::ranges::any_of(test->ahead, [&](std::uint16_t t) {
                 return takers[t].any();
               });
      })) {
    Bits trivia(it.nterms);
    for (std::size_t t = 1; t < it.nterms; ++t)
      if (cfg.terminals[t].trivia != Trivia::none) trivia.set(t);
    const std::vector<Start> starts = start_kernels(it);
    std::vector<std::uint32_t> startCores;
    Closure closure(it);
    const std::vector<Core> cores =
        cores_of(cfg, it, closure, starts, startCores);
    const Graph g(cores);
    const Nodes nodes(cores, g);
    const std::vector<Bits> la =
        lookaheads(it, cores, g, nodes, starts, startCores);
    // Whether what is read next, or a trivia before it, may be the text of `t`.
    const auto meets = [&](const Bits& reads, std::uint16_t t) {
      return reads.intersects(takers[t]) ||
             (reads.any() && trivia.intersects(takers[t]));
    };
    const auto refused = [&](std::uint32_t prod) {
      return refuses[cfg.productions[prod].lhs] != nullptr;
    };
    for (std::uint32_t c = 0; c < cores.size(); ++c) {
      const auto& reduces = cores[c].reduces;
      if (std::ranges::none_of(reduces | std::views::keys, refused)) continue;
      // What the alternatives read next: all of them, those without a test, and
      // each of the others.
      Bits all(it.nterms);
      Bits plain(it.nterms);
      std::vector<std::pair<const std::vector<Test>*, Bits>> tested;
      for (const auto& [symbol, to] : cores[c].edges)
        if (is_terminal(symbol)) plain.set(symbol);
      for (const auto& [prod, flow] : reduces) {
        const std::vector<Test>& tests = cfg.productions[prod].tests;
        Bits& reads = tests.empty()
                          ? plain
                          : tested.emplace_back(&tests, Bits(it.nterms)).second;
        reads.merge(reduced_on(flow, std::span(la).subspan(nodes.first[c])));
        all.merge(reads);
      }
      all.merge(plain);
      // Whether an alternative that does not refuse `t` reads it.
      const auto read = [&](std::uint16_t t) {
        return meets(all, t) &&
               (meets(plain, t) ||
                std::ranges::any_of(tested, [&](const auto& other) {
                  return meets(other.second, t) &&
                         !std::ranges::all_of(
                             *other.first, [&](const Test& test) {
                               return test.unless && test.names(t);
                             });
                }));
      };
      for (const std::uint32_t prod : reduces | std::views::keys)
        if (const Test*& test = refuses[cfg.productions[prod].lhs];
            test != nullptr && std::ranges::any_of(test->ahead, read))
          test = nullptr;
    }
  }
  // A bar stands on the next symbol kept, which takes the gap of the first test
  // cut before it; of tests that end their production, the first stays where
  // its gap is not the production's scope.
  for (Production& q : cfg.productions) {
    std::size_t last = q.rhs.size();
    while (last > 0 && refusal(q.rhs[last - 1])) --last;
    const bool keeps = last < q.rhs.size() && q.scope_at(last) != q.region;
    std::uint32_t keep = 0;
    std::size_t gap = 0;
    for (std::size_t at = 0; at < q.rhs.size(); ++at) {
      const Symbol s = q.rhs[at];
      if (const Test* test = keeps && at == last ? nullptr : refusal(s)) {
        // Without its first symbol, a production stands on no prefix.
        if (at == 0) q.prefixTurn = Production::PrefixTurn::none;
        if (q.bars.empty() || q.bars.back().first != keep)
          q.bars.emplace_back(keep, std::vector<std::uint16_t>{});
        q.bars.back().second.insert(q.bars.back().second.end(),
                                    test->ahead.begin(), test->ahead.end());
        continue;
      }
      if (keep != at) {
        q.rhs[keep] = s;
        if (!q.scopes.empty()) q.scopes[keep] = q.scopes[gap];
        if (!q.takes.empty()) q.takes[keep] = q.takes[at];
      }
      gap = at + 1;
      ++keep;
    }
    if (keep < q.rhs.size()) q.erase(keep, q.rhs.size() - keep);
  }
}

LrAutomaton build_lr1(Cfg& cfg, const LexRivals& rivals, bool lalr,
                      std::vector<bool> kept) {
  bar_tests(cfg, rivals.takes);
  const Items it(cfg);
  const std::vector<Start> starts = start_kernels(it);
  std::vector<std::uint32_t> startCores;
  Closure closure(it);
  const std::vector<Core> cores =
      cores_of(cfg, it, closure, starts, startCores, std::move(kept));
  Graph g(cores);
  Nodes nodes(cores, g);
  auto la = lookaheads(it, cores, g, nodes, starts, startCores);
  // The trivia every state reads.
  Bits always(it.nterms);
  for (std::size_t t = 1; t < it.nterms; ++t)
    if (cfg.terminals[t].trivia != Trivia::none && cfg.terminals[t].twin == 0)
      always.set(t);
  const InfixOrder infix(it);
  std::vector<Bits> cells(cores.size(), Bits(it.nterms)), rivalled = cells;
  cells_of(it, closure, cores, nodes, la, rivals.takes, infix, always, cells,
           rivalled, lalr);
  const auto wanted =
      wanted_of(it, cores, nodes, la, rivals.takes, always, cells);
  // One state per core and choice its contexts make on its cells.
  std::vector<std::uint32_t> startStates = startCores;
  if (auto seeds = seeds_of(it, cores, nodes, la, cells);
      std::ranges::any_of(seeds, &Bits::any)) {
    spread(Relation(cores, g, nodes), seeds);
    g = split(cores, nodes, seeds, starts, startCores, startStates);
    nodes = Nodes(cores, g);
    la = lookaheads(it, cores, g, nodes, starts, startStates);
  }
  std::vector<LrState> states;
  states.reserve(g.coreOf.size());
  for (std::uint32_t s = 0; s < g.coreOf.size(); ++s) {
    const Core& core = cores[g.coreOf[s]];
    const auto lookahead =
        std::span(la).subspan(nodes.first[s], core.kernel.size());
    auto& state =
        states.emplace_back(facts(it, closure, core.kernel, lookahead));
    for (std::size_t e = 0; e < core.edges.size(); ++e) {
      const Symbol symbol = core.edges[e].first;
      if (is_terminal(symbol))
        state.shifts.emplace_back(static_cast<std::uint16_t>(symbol),
                                  g.to[s][e]);
      else
        state.gotos.emplace_back(index_of(symbol), g.to[s][e]);
    }
  }
  pass_trivia(it, states);
  for (LrState& state : states) infix.settle(state);
  const auto part =
      join_states(it, states, g, cells, rivals.takes, wanted, always);
  // A part keeps its first state's edges and kernel and all its reductions and
  // test tokens.
  std::vector<std::vector<std::uint32_t>> groups;
  for (std::uint32_t s = 0; s < states.size(); ++s) {
    if (part[s] == groups.size()) groups.emplace_back();
    groups[part[s]].push_back(s);
  }
  LrAutomaton out;
  out.nullable = it.nullable;
  out.states.reserve(groups.size());
  for (const auto& group : groups) {
    const auto first = group.front();
    LrState& state = out.states.emplace_back(std::move(states[first]));
    for (auto& [terminal, to] : state.shifts) to = part[to];
    for (auto& [nt, to] : state.gotos) to = part[to];
    if (group.size() > 1) {
      std::map<std::uint32_t, Bits> reduces;
      for (const auto s : group) {
        auto& from = s == first ? state : states[s];
        for (auto& [prod, on] : from.reduces) {
          const auto [at, fresh] = reduces.try_emplace(prod, std::move(on));
          if (!fresh) at->second.merge(on);
        }
        if (s == first) continue;
        state.named.insert(state.named.end(), from.named.begin(),
                           from.named.end());
        state.barred.insert(state.barred.end(), from.barred.begin(),
                            from.barred.end());
        for (auto& [prod, tokens] : from.waits) {
          const auto at = std::ranges::lower_bound(
              state.waits, prod, {}, [](const auto& w) { return w.first; });
          if (at == state.waits.end() || at->first != prod)
            state.waits.emplace(at, prod, std::move(tokens));
          else
            at->second.merge(tokens);
        }
      }
      state.reduces.assign(std::make_move_iterator(reduces.begin()),
                           std::make_move_iterator(reduces.end()));
    }
    sort_unique(state.named);
    sort_unique(state.barred);
  }
  out.stacked = out.states.size();
  // Per token, the others that may stand in its place, those it may be told in
  // the place of, and those it reads as far as on some text of theirs; a trivia
  // and what reads a text with it are both, for the text goes on past it.
  const std::vector<Bits> takers = turned(rivals.takes),
                          told = turned(rivals.tells);
  std::vector<Bits> readers = turned(rivals.reads);
  Bits ignorable(it.nterms);
  for (std::size_t n = 0; n < it.nterms; ++n) {
    if (cfg.terminals[n].trivia == Trivia::none) continue;
    ignorable.set(n);
    readers[n].merge(rivals.reads[n]);
    const Bits with = readers[n];
    with.each([&](std::size_t t) { readers[t].set(n); });
  }
  // Per test of each production, the tokens it may refuse where the gap before
  // them reads as it asks; and those that begin the texts it refuses, with the
  // trivia it passes before them, all where it tells nothing of these texts.
  std::vector<std::vector<Bits>> refusable, begins;
  // Whether the condition of `test` may read nothing.
  const auto blank = [&](const Test& test) {
    return test.condition != 0 && it.nullable[cfg.asked(test)];
  };
  // What the tests ask of that gap: one reads the same for all of them.
  using Question = std::pair<Test::Gap, std::uint32_t>;
  constexpr std::size_t kMostQuestions = 4;
  std::vector<Question> questions;
  const auto question = [&](const Test& test) {
    return std::ranges::find(questions, Question{test.gap, test.gapMonitor});
  };
  for (const Production& p : cfg.productions) {
    std::vector<Bits>& tests = refusable.emplace_back();
    begins.emplace_back(p.tests.size(), it.every);
    for (const Test& test : p.tests) {
      if (test.gap != Test::Gap::any && questions.size() < kMostQuestions &&
          question(test) == questions.end())
        questions.emplace_back(test.gap, test.gapMonitor);
      Bits& may = tests.emplace_back(it.nterms);
      Bits named(it.nterms);
      for (const std::uint16_t t : test.ahead) named.set(t);
      if (!test.unless) {
        if (!test.ahead.empty() || test.condition != 0) may = it.every;
        may.remove(named);
        continue;
      }
      // What may end where a named token does is refused with it.
      for (const std::uint16_t t : test.shadows) may.set(t);
      Bits scopes(cfg.regions.size());
      if (!test.ahead.empty()) scopes.set(p.region);
      if (test.condition != 0) {
        named.merge(it.first[cfg.asked(test)]);
        named.each([&](std::size_t t) {
          may.merge(rivals.tells[t]);
          may.merge(told[t]);
        });
        const Bits& passed =
            out.states[part[startStates[test.condition]]].scopes;
        trivia_of(cfg, passed).each([&](std::size_t t) {
          may.merge(readers[t]);
        });
        scopes.merge(passed);
      }
      may.merge(blank(test) ? it.every : named);
      if (blank(test) || test.gap != Test::Gap::any) continue;
      const Bits trivia = trivia_of(cfg, scopes);
      named.merge(trivia);
      Bits others = ignorable;
      others.remove(trivia).each([&](std::size_t t) {
        if (named.test(t) || readers[t].intersects(named)) named = it.every;
      });
      begins.back()[tests.size() - 1] = std::move(named);
    }
  }
  // A refusal of a nonterminal can change the states that reduce it.
  std::vector<std::vector<std::uint32_t>> users(cfg.nonterminals);
  for (std::uint32_t s = 0; s < out.states.size(); ++s) {
    const auto read = out.states[s].read(cfg);
    if (!read || is_terminal(*read)) continue;
    for (const auto& [prod, on] : out.states[s].reduces)
      users[cfg.productions[prod].lhs].push_back(s);
  }
  // The trivia a state may pass before a token, each set once.
  std::vector<Bits> gaps;
  std::vector<std::size_t> gapOf;
  for (const LrState& state : out.states) {
    const Bits trivia = trivia_of(cfg, state.scopes);
    const auto at = std::ranges::find(gaps, trivia);
    gapOf.push_back(static_cast<std::size_t>(at - gaps.begin()));
    if (at == gaps.end()) gaps.push_back(trivia);
  }
  // Under one reading of the gap, the trivia it holds and a bit per question:
  // per production, the tokens its tests may refuse, and per nonterminal, those
  // refused once it is reduced. A question past the first few may refuse them
  // always.
  struct Refused {
    Bits trivia;
    std::vector<Bits> tested, reduced;
  };
  Bits checked(it.nterms), taken(it.nterms), plain(it.nterms), next, passed;
  // Of the tokens the tests of a production ask for, those what follows it in
  // `state` does not read.
  const auto unread = [&](const LrState& state, std::uint32_t prod) {
    Bits names = it.asks[prod];
    if (names.any()) names.remove(*find_key(state.waits, prod));
    return names;
  };
  // Whether an action under `scopes` refuses a gap that holds `trivia`.
  const auto stops = [&](const Bits* scopes, Bits trivia) {
    return scopes != nullptr && trivia.remove(trivia_of(cfg, *scopes)).any();
  };
  // The tokens a state may not take under a reading: those a test or the trivia
  // before them may refuse to each of its actions, there or once it reduced,
  // and those only tests name. An implied token gives way to an action no test
  // refuses.
  const auto checked_in = [&](const LrState& state, const Refused& refused,
                              Bits& into) {
    checked.clear();
    taken.clear();
    plain.clear();
    for (const std::uint16_t t : state.named) checked.set(t);
    for (const auto& [terminal, to] : state.shifts)
      (stops(find_key(state.governs, terminal), refused.trivia) ? checked
                                                                : taken)
          .set(terminal);
    for (const auto& [prod, on] : state.reduces) {
      const Production& rule = cfg.productions[prod];
      if (!rule.checks() && !rule.implied) plain.merge(on);
    }
    for (const auto& [prod, on] : state.reduces) {
      const Production& rule = cfg.productions[prod];
      next = unread(state, prod);
      next.merge(refused.reduced[rule.lhs]);
      next.merge(refused.tested[prod]);
      if (stops(find_key(state.behind, prod), refused.trivia)) next.merge(on);
      next &= on;
      checked.merge(next);
      passed = on;
      passed.remove(next);
      if (rule.implied) passed.remove(plain);
      taken.merge(passed);
    }
    return into.merge(checked.remove(taken));
  };
  Worklist work(out.states.size());
  // Has `grow` tell, of each state that reads a nonterminal, whether what is
  // known of that one grew, until nothing does.
  const auto settle = [&](const auto& grow) {
    work.all();
    while (!work.empty()) {
      const auto& state = out.states[work.take()];
      const auto read = state.read(cfg);
      if (!read || is_terminal(*read)) continue;
      const auto nt = index_of(*read);
      if (grow(state, nt))
        for (const auto s : users[nt]) work.add(s);
    }
  };
  const std::size_t answers = std::size_t{1} << questions.size();
  std::vector<Refused> readings(gaps.size() * answers);
  for (std::size_t reading = 0; reading < readings.size(); ++reading) {
    Refused& refused = readings[reading];
    refused.trivia = gaps[reading / answers];
    for (std::size_t p = 0; p < refusable.size(); ++p) {
      const std::vector<Test>& tests = cfg.productions[p].tests;
      Bits& all = refused.tested.emplace_back(it.nterms);
      if (!tests.empty()) all = it.every;
      for (std::size_t k = 0; k < tests.size(); ++k) {
        const auto asked = question(tests[k]);
        if (tests[k].gap == Test::Gap::any ||
            (asked != questions.end() &&
             (reading >> (asked - questions.begin()) & 1) !=
                 unsigned{tests[k].gapUnless}))
          all &= refusable[p][k];
      }
    }
    refused.reduced.assign(cfg.nonterminals, Bits(it.nterms));
    settle([&](const LrState& state, std::uint32_t nt) {
      return checked_in(state, refused, refused.reduced[nt]);
    });
  }
  // Per nonterminal, the tokens a test may ask for once it is reduced.
  std::vector<Bits> asked(cfg.nonterminals, Bits(it.nterms));
  settle([&](const LrState& state, std::uint32_t nt) {
    bool grew = false;
    for (const auto& [prod, on] : state.reduces) {
      next = asked[cfg.productions[prod].lhs];
      next.merge(it.asks[prod]);
      grew |= asked[nt].merge(next &= on);
    }
    return grew;
  });
  // Those that begin the texts `state` refuses in the place of token `t` past
  // `trivia`, there or once it reduced: `reduced` tells them per nonterminal.
  const auto refused_in = [&](const LrState& state, std::uint16_t t,
                              const Bits& trivia,
                              const std::vector<Bits>& reduced) {
    Bits out = it.every;
    const bool shifts = target(state, t) != kNone;
    bool acts = shifts || std::ranges::binary_search(state.named, t);
    for (const auto& [prod, on] : state.reduces) {
      const Production& rule = cfg.productions[prod];
      if (!on.test(t)) continue;
      acts = true;
      if (rule.implied) continue;
      Bits by(it.nterms);
      if (!rule.tests.empty()) by = it.every;
      for (std::size_t k = 0; k < rule.tests.size(); ++k)
        if (rule.tests[k].gap != Test::Gap::any || refusable[prod][k].test(t))
          by &= begins[prod][k];
        else
          by.clear();
      if (unread(state, prod).test(t) ||
          stops(find_key(state.behind, prod), trivia))
        by = it.every;
      by.merge(reduced[rule.lhs]);
      out &= by;
    }
    if (!acts || (shifts && !stops(find_key(state.governs, t), trivia)))
      out.clear();
    return out;
  };
  std::map<std::pair<std::size_t, std::uint16_t>, std::vector<Bits>> refusedAs;
  // The states that read again the text of a token the stack refuses, one per
  // state, reductions and tokens left; they may refuse the next one too.
  std::map<std::vector<std::uint64_t>, std::uint32_t> known;
  std::vector<std::uint32_t> pending;
  for (std::uint32_t s = 0; s < out.stacked; ++s) {
    if (const std::uint32_t lone = reduced_alone(cfg, out.states[s]);
        lone != kNone && !cfg.productions[lone].tested())
      continue;
    known.clear();
    pending.assign(1, s);
    const Bits& trivia = gaps[gapOf[s]];
    // The tokens another context may have given a state they share.
    const std::uint32_t core = g.coreOf[groups[s].front()];
    Bits other = rivalled[core];
    other.remove(cells[core]);
    while (!pending.empty()) {
      const std::uint32_t at = pending.back();
      pending.pop_back();
      const LrState& state = out.states[at];
      const Bits own = state.own(cfg);
      Bits doubted(it.nterms), late = other;
      for (const auto& [prod, on] : state.reduces) doubted.merge(on);
      for (const std::uint16_t t : state.named) doubted.set(t);
      doubted &= other;
      for (const Refused& refused :
           std::span(readings).subspan(gapOf[s] * answers, answers)) {
        checked_in(state, refused, doubted);
        for (const auto& [prod, on] : state.reduces) {
          next = refused.reduced[cfg.productions[prod].lhs];
          next.merge(it.asks[prod]);
          if (stops(find_key(state.behind, prod), refused.trivia))
            next.merge(on);
          late.merge(next &= on);
        }
      }
      std::vector<LrState::Rest> rests;
      std::vector<LrState> made;
      doubted.each([&](std::size_t token) {
        const auto t = static_cast<std::uint16_t>(token);
        std::vector<Bits>& texts = refusedAs[{gapOf[s], t}];
        if (texts.empty()) {
          texts.assign(cfg.nonterminals, Bits(it.nterms));
          settle([&](const LrState& by, std::uint32_t nt) {
            return texts[nt].merge(refused_in(by, t, trivia, texts));
          });
        }
        const Bits names =
            other.test(t) ? it.every : refused_in(state, t, trivia, texts);
        // Those that read from a text of `t` some test refuses: one that no
        // other token the state reads is told on first.
        Bits before = own, refused = readers[t];
        before.remove(told[t]);
        refused.remove(before);
        refused.set(t);
        refused &= names;
        Bits may = refused;
        refused.each([&](std::size_t n) { may.merge(readers[n]); });
        may &= takers[t];
        const bool passed = may.intersects(trivia);
        // What the text read again leaves out: the reductions whose tests may
        // hold, or lead to one that asks for the token.
        LrState::Rest again{t, !late.test(t), kNone};
        for (const auto& [prod, on] : state.reduces) {
          const Production& rule = cfg.productions[prod];
          if (on.test(t) && !again.settled &&
              (rule.tested() || asked[rule.lhs].test(t)))
            again.again.push_back(prod);
        }
        auto rest = rest_of(it, state, t, may, passed);
        if (!rest) {
          if (other.test(t) && !again.again.empty())
            rests.push_back(std::move(again));
          return;
        }
        // What it reads next, after a trivia too: any token, unless the tests
        // passed the same one and tell what they read there.
        Bits next = may;
        if (passed) {
          Bits unknown = names;
          unknown &= ignorable;
          unknown.merge(refused);
          if (unknown.remove(trivia).any())
            next = it.every;
          else {
            next.merge(names);
            names.each([&](std::size_t n) { next.merge(readers[n]); });
          }
        }
        // The states its reductions lead to decide, the one of a single
        // reduction given the text back where it may not know the token.
        if (same_way(it, state, next, t)) {
          if (!other.test(t)) return;
          if (rest->reduces.size() == 1) {
            rests.push_back(std::move(again));
            return;
          }
        }
        std::vector<std::uint64_t> left;
        Bits read(it.nterms);
        for (const auto& [prod, on] : rest->reduces) {
          left.push_back(prod);
          read.merge(on);
        }
        for (const auto& [terminal, to] : rest->shifts) read.set(terminal);
        for (const std::uint16_t name : rest->named) read.set(name);
        left.insert(left.end(), read.words().begin(), read.words().end());
        const auto [found, fresh] = known.try_emplace(
            std::move(left),
            static_cast<std::uint32_t>(out.states.size() + made.size()));
        if (fresh) {
          pending.push_back(found->second);
          made.push_back(std::move(*rest));
        }
        again.state = found->second;
        rests.push_back(std::move(again));
      });
      out.states[at].rests = std::move(rests);
      std::ranges::move(made, std::back_inserter(out.states));
    }
  }
  for (std::size_t i = 1; i < startStates.size(); ++i)
    out.conditions.push_back(part[startStates[i]]);
  out.asked = std::move(asked);
  return out;
}

}  // namespace cursiv::engine::gen
