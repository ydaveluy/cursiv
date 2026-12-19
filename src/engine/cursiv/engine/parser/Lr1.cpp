#include "cursiv/engine/parser/Lr1.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <queue>
#include <ranges>
#include <span>
#include <unordered_map>

#include "cursiv/engine/grammar/StatePartition.hpp"
#include "cursiv/engine/grammar/StrongComponents.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"

namespace cursiv::engine::gen {

// One-action conditions preserve the alphabet and actions of their LR context.
struct TurnContexts {
  // A specialized infix node, gate or guarded copy, and its original.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> infixCopies;
  // Initial condition states, ordered by the production in their kernel.
  std::vector<LrState> readers;

  TurnContexts(Cfg& cfg, const LrAutomaton& lr,
               std::span<const std::uint32_t> guarded);
};

namespace {

// An item is a production and a dot, numbered in one sequence.
struct Items {
  explicit Items(const Cfg& cfg, std::vector<bool> blanks = {})
      : cfg(cfg), nterms(cfg.terminals.size()) {
    const std::size_t nnts = cfg.nonterminals;
    base.reserve(cfg.productions.size());
    for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
      base.push_back(static_cast<std::uint32_t>(prod.size()));
      for (std::size_t dot = 0; dot <= cfg.productions[p].rhs.size(); ++dot) {
        prod.push_back(p);
        this->dot.push_back(static_cast<std::uint32_t>(dot));
      }
    }

    // What each nonterminal may begin with, whether it may read nothing, and
    // whether it then lets any token follow: a production that reads nothing
    // and holds only before tokens it names begins with them instead.
    nullable = blanks.empty() ? cfg.nullable() : std::move(blanks);
    std::vector<bool> open(nnts);
    std::vector<Bits> lets(nnts);
    first.assign(nnts, Bits(nterms));
    if (cfg.turnContexts)
      for (const auto& reader : cfg.turnContexts->readers) {
        auto& alphabet =
            first[cfg.productions[reader.kernel.front().first].lhs];
        for (const auto& [p, on] : reader.reduces) alphabet.merge(on);
        for (const auto* row : {&reader.named, &reader.follow})
          for (const auto t : *row) alphabet.set(t);
      }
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
          for (const std::uint16_t t : test.shadows) gate.set(t);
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
            for (const std::uint16_t t : test.shadows) gate.set(t);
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
    const Bits none(cfg.regions.size());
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

  // Whether a test of production `p` names the end of its scope's text.
  [[nodiscard]] bool ends(std::uint32_t p) const {
    const Production& q = cfg.productions[p];
    return std::ranges::any_of(q.tests, [&](const Test& test) {
      return std::ranges::find(test.ahead, cfg.regions[q.region].end) !=
             test.ahead.end();
    });
  }
  // Adds to `into` the scopes the token after production `p` is read under,
  // true where it grew: its own where it tests its scope's end, those after its
  // nonterminal where another may come; where given, `at` and `tail` stand for
  // them.
  bool behind(Bits& into, std::uint32_t p, const Bits* at = nullptr,
              const Bits* tail = nullptr) const {
    const Production& q = cfg.productions[p];
    bool grew = false;
    if (ends(p) && at) {
      grew = into.merge(*at);
    } else if (ends(p) && !into.test(q.region)) {
      into.set(q.region);
      grew = true;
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
  // Adds to `into` the scopes of the token after the symbol at the dot of
  // `item` where it reads nothing, true where it grew: `at` where a token or a
  // tested end may still come in its production, those behind it where all past
  // may pass.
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

  const Cfg& cfg;
  const std::size_t nterms;
  std::vector<std::uint32_t> base, prod, dot;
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
  // and let a token other than their scope's end through begin, and where
  // those that read nothing whatever they derive do.
  std::vector<std::uint32_t> passFrom, blankFrom;
  // Per nonterminal, the scopes its first token is read under; per item,
  // whether the symbols before its dot read nothing, where scopes are told.
  std::vector<Bits> begins;
  std::vector<bool> blankBefore;
  [[nodiscard]] bool blank_before(std::uint32_t item) const {
    return !blankBefore.empty() && blankBefore[item];
  }
};

// A kernel item and the scopes its context tells while the symbols before
// its dot read nothing: of its production's first token and of the token past
// it.
struct Position {
  std::uint32_t item;
  Bits lead;
  Bits tail;
};

struct Start {
  Position position;
  Bits lookahead;
};

// A key of words, hashed whole.
struct WordsHash {
  std::size_t operator()(const std::vector<std::uint64_t>& words) const {
    std::uint64_t h = 1469598103934665603ull;
    for (const std::uint64_t w : words) h = (h ^ w) * 1099511628211ull;
    return static_cast<std::size_t>(h);
  }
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
        _terminals(it.nterms),
        _leads(it.cfg.nonterminals, Bits(it.cfg.regions.size())),
        _tails(_leads),
        _isOpen(it.cfg.nonterminals, false),
        _work(it.cfg.nonterminals) {
    for (std::size_t t = 0; t < it.nterms; ++t) _terminals.set(t);
  }

  // Visits each kernel item and the items it opens, with their lookahead, the
  // scopes at the dot and those their context tells, and the lookaheads that
  // flow in through gates.
  template <class Take>
  void close(std::span<const Position> kernel, std::span<const Bits> la,
             Take&& take) {
    const auto under = [&](std::size_t k) -> const Bits& {
      if (_it.under.empty()) return _it.begins[0];
      return _it.blank_before(kernel[k].item) ? kernel[k].lead
                                              : _it.under[kernel[k].item];
    };
    for (std::size_t k = 0; k < kernel.size(); ++k)
      offer(kernel[k].item, la[k], la[k], nullptr, nullptr, under(k),
            kernel[k].tail);
    while (!_work.empty()) {
      const std::uint32_t nt = _work.take();
      for (const std::uint32_t p : _it.cfg.productionsOf[nt])
        offer(_it.base[p], _opened[nt], _here.empty() ? _opened[nt] : _here[nt],
              gated_of(_gated, nt), gated_of(_gatedHere, nt), _leads[nt],
              _tails[nt]);
    }
    for (std::size_t k = 0; k < kernel.size(); ++k) {
      const std::uint32_t item = kernel[k].item;
      take(item, silent(item) ? barred(la[k], item) : la[k], under(k),
           kernel[k].lead, kernel[k].tail, nullptr);
    }
    for (const std::uint32_t nt : _open) {
      for (const std::uint32_t p : _it.cfg.productionsOf[nt]) {
        const std::uint32_t item = _it.base[p];
        if (!_here.empty() && silent(item))
          take(item, barred(_here[nt], item), _leads[nt], _leads[nt],
               _tails[nt], gated_of(_gatedHere, nt));
        else
          take(item, _opened[nt], _leads[nt], _leads[nt], _tails[nt],
               gated_of(_gated, nt));
      }
      _isOpen[nt] = false;
    }
    _open.clear();
  }

 private:
  // Opens the nonterminal at the dot of `item` with what may follow it:
  // what the item reads next, then `la` and the lookaheads `via` where that
  // may be nothing; `here` and `viaHere` stand for them where the
  // nonterminal reads nothing.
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
  // follow of its lookahead `la` and of the lookaheads `via`: all of it where
  // they may read nothing; else the tokens their gate lets through, and its
  // marks behind that gate. True where something was added.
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
    _marks.remove(_terminals);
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
  // Every terminal.
  Bits _terminals;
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
  const Bits none(cfg.regions.size());
  const auto add = [&](std::uint32_t p) -> Bits& {
    const auto item = it.base[p];
    const Bits& scopes =
        it.blank_before(item) ? it.begins[cfg.productions[p].lhs] : none;
    return starts.emplace_back(Position{item, scopes, scopes}, Bits(it.nterms))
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

// Each kernel item and the scopes its context tells, each set as many words
// long as the grammar's scopes need, identify the core.
std::vector<std::uint64_t> core_key(std::span<const Position> items) {
  std::vector<std::uint64_t> key;
  key.reserve(items.size() * (1 + 2 * items.front().lead.words().size()));
  for (const auto& pos : items) {
    key.push_back(pos.item);
    for (const Bits* scopes : {&pos.lead, &pos.tail})
      for (const std::uint64_t word : scopes->words()) key.push_back(word);
  }
  return key;
}

// The cores, from the start kernels on, each closed once with a mark in place
// of the lookahead of each of its kernel items, numbered past the terminals.
// `startCores` names the core of each start.
std::vector<Core> cores_of(const Items& it, Closure& closure,
                           const std::vector<Start>& starts,
                           std::vector<std::uint32_t>& startCores,
                           std::uint32_t maxStates) {
  Bits every(it.nterms);
  for (std::size_t t = 0; t < it.nterms; ++t) every.set(t);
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
        Bits less = every;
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
    if (fresh) {
      if (maxStates && cores.size() == maxStates)
        throw Refused(
            "the grammar has more LR states than LR_MAX_STATES allows (" +
            std::to_string(maxStates) + ")");
      cores.emplace_back().kernel = std::move(items);
    }
    return at->second;
  };
  for (const Start& start : starts)
    startCores.push_back(intern({start.position}));
  const Bits none(it.cfg.regions.size());
  struct Move {
    Position position;
    Flow flow;
  };
  std::vector<Bits> marked;
  for (std::uint32_t c = 0; c < cores.size(); ++c) {
    const auto& kernel = cores[c].kernel;
    marked.assign(kernel.size(), Bits(it.nterms + kernel.size()));
    for (std::size_t k = 0; k < marked.size(); ++k)
      marked[k].set(it.nterms + k);
    std::map<Symbol, std::vector<Move>> moves;
    std::vector<std::pair<std::uint32_t, Flow>> reduces;
    closure.close(
        kernel, marked,
        [&](std::uint32_t item, const Bits& la, const Bits&, const Bits& lead,
            const Bits& tail, const Closure::Gated* via) {
          if (it.complete(item)) {
            reduces.emplace_back(it.prod[item], flow(la, via));
            return;
          }
          const auto next = item + 1;
          const bool blank = it.blank_before(next);
          const bool tailed =
              blank && it.dot[next] >= it.passFrom[it.prod[next]];
          moves[it.symbol(item)].emplace_back(
              Position{next, blank ? lead : none, tailed ? tail : none},
              flow(la, via));
        });
    for (auto& [symbol, way] : moves) {
      std::ranges::sort(way, {}, [](const Move& m) { return m.position.item; });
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
  return cores;
}

// The states: per state its core, and per edge of its core the state it
// moves to.
struct Graph {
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
// edges to the target's set, less the edge's filter where it has one.
struct Relation {
  // Forward moves seed lookaheads, with what gates let through where `gated`.
  // Reversing them carries relevance back through the same edges, excluding
  // each move's own terminals.
  Relation(const std::vector<Core>& cores, const Graph& g, const Nodes& nodes,
           std::span<Bits> lookaheads = {}, bool gated = false)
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
      if (lookaheads.empty()) {
        first[target + 1] += static_cast<std::uint32_t>(flow.from.size());
      } else {
        lookaheads[target].merge(flow.terminals);
        for (auto from : flow.from) ++first[base + from + 1];
        if (gated)
          for (const auto& [from, less] : flow.gated) ++first[base + from + 1];
      }
    });
    for (std::size_t x = 1; x < first.size(); ++x) first[x] += first[x - 1];
    to.resize(first.back());
    if (lookaheads.empty() || gated) filter.resize(to.size(), &kNoTerminal);
    auto at = first;
    moves([&](auto base, auto target, const Flow& flow) {
      for (auto from : flow.from) {
        if (lookaheads.empty()) {
          filter[at[target]] = &flow.terminals;
          to[at[target]++] = base + from;
        } else {
          to[at[base + from]++] = target;
        }
      }
      if (!gated) return;
      for (const auto& [from, less] : flow.gated) {
        filter[at[base + from]] = &less;
        to[at[base + from]++] = target;
      }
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
  std::vector<Bits> gained(r.filter.empty() ? 0 : sets.size());
  Worklist work(gained.size());
  Bits delta, add;
  for (std::size_t c = starts.size() - 1; c-- > 0;) {
    const auto part =
        std::span(members).subspan(starts[c], starts[c + 1] - starts[c]);
    const bool filtered =
        !r.filter.empty() && std::ranges::any_of(part, [&](auto x) {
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
        if (r.filter.empty()) {
          sets[y].merge(sets[x]);
        } else {
          add = sets[x];
          sets[y].merge(add.remove(*r.filter[e]));
        }
      }
  }
}

// The lookaheads of the kernel items of `g`, a set per node: what flows into
// each, then what spreads along the moves, those of `starts` given. With
// `gated`, what gates let through spreads too.
std::vector<Bits> lookaheads(const Items& it, const std::vector<Core>& cores,
                             const Graph& g, const Nodes& nodes,
                             const std::vector<Start>& starts,
                             const std::vector<std::uint32_t>& startStates,
                             bool gated = false) {
  std::vector<Bits> la(nodes.size(), Bits(it.nterms));
  for (std::size_t i = 0; i < starts.size(); ++i)
    la[nodes.first[startStates[i]]].merge(starts[i].lookahead);
  const Relation r(cores, g, nodes, la, gated);
  spread(r, la);
  return la;
}

// The states, from the starts on: one per core and part of its kernel items'
// lookaheads that `rel` keeps. `limit`, zero for no limit, bounds construction.
std::optional<Graph> split(const std::vector<Core>& cores, const Nodes& perCore,
                           const std::vector<Bits>& rel,
                           const std::vector<Start>& starts,
                           const std::vector<std::uint32_t>& startCores,
                           std::vector<std::uint32_t>& startStates,
                           std::uint32_t limit) {
  Graph g;
  // A state's key: its core, then the words of its kernel items' parts.
  std::unordered_map<std::vector<std::uint64_t>, std::uint32_t, WordsHash> ids;
  std::vector<std::vector<Bits>> parts;
  const auto intern = [&](std::uint32_t c, std::vector<Bits>&& part) {
    std::vector<std::uint64_t> key{c};
    for (std::size_t k = 0; k < part.size(); ++k) {
      part[k] &= rel[perCore.first[c] + k];
      key.insert(key.end(), part[k].words().begin(), part[k].words().end());
    }
    const auto [at, fresh] = ids.try_emplace(
        std::move(key), static_cast<std::uint32_t>(parts.size()));
    if (fresh) {
      if (limit != 0 && parts.size() == limit) return kNone;
      g.coreOf.push_back(c);
      parts.push_back(std::move(part));
    }
    return at->second;
  };
  startStates.clear();
  for (std::size_t i = 0; i < starts.size(); ++i) {
    const auto start = intern(startCores[i], {starts[i].lookahead});
    if (start == kNone) return std::nullopt;
    startStates.push_back(start);
  }
  for (std::uint32_t s = 0; s < parts.size(); ++s) {
    const Core& core = cores[g.coreOf[s]];
    std::vector<std::uint32_t> to;
    for (std::size_t e = 0; e < core.edges.size(); ++e) {
      std::vector<Bits> part;
      for (const Flow& f : core.moves[e]) {
        Bits& la = part.emplace_back(f.terminals);
        for (const std::uint32_t from : f.from) la.merge(parts[s][from]);
      }
      const auto target = intern(core.edges[e].second, std::move(part));
      if (target == kNone) return std::nullopt;
      to.push_back(target);
    }
    g.to.push_back(std::move(to));
  }
  return g;
}

// Close the kernel under its lookaheads. A second closure through token
// gates needs only the reductions.
LrState facts(const Items& it, Closure& closure,
              std::span<const Position> kernel, std::span<const Bits> lookahead,
              bool reductionsOnly = false) {
  LrState state;
  const Cfg& cfg = it.cfg;
  if (cfg.turnContexts && kernel.size() == 1 &&
      it.dot[kernel.front().item] == 0) {
    const auto root = it.prod[kernel.front().item];
    const auto& readers = cfg.turnContexts->readers;
    const auto gate = std::ranges::lower_bound(
        readers, root, {},
        [](const LrState& s) { return s.kernel.front().first; });
    if (gate != readers.end() && gate->kernel.front().first == root) {
      if (reductionsOnly)
        state.reduces = gate->reduces;
      else
        state = *gate;
      return state;
    }
  }
  if (!reductionsOnly) state.scopes = Bits(cfg.regions.size());
  // Per item before a terminal, the terminal and the scopes it is read under.
  std::vector<std::pair<std::uint16_t, const Bits*>> reads;
  closure.close(
      kernel, lookahead,
      [&](std::uint32_t item, const Bits& la, const Bits& at, const Bits&,
          const Bits& tail, const Closure::Gated*) {
        // The token that comes where a bar stands is read as one it refuses.
        if (!reductionsOnly) {
          if (const auto* bar =
                  find_key(cfg.productions[it.prod[item]].bars, it.dot[item])) {
            state.barred = true;
            for (const std::uint16_t t : *bar)
              if (t != kEndOfInput) state.named.push_back(t);
          }
        }
        if (!it.complete(item)) {
          if (!reductionsOnly && is_terminal(it.symbol(item)))
            reads.emplace_back(static_cast<std::uint16_t>(it.symbol(item)),
                               &at);
          return;
        }
        const Production& p = cfg.productions[it.prod[item]];
        if (!reductionsOnly) {
          // Behind symbols that read nothing at a scope's head, its end is read
          // where the head's first token is, another token past the head. An
          // end written first in its scope stands behind its own.
          const bool head = it.blank_before(item) && at.any_but(p.region) &&
                            !(p.rhs.empty() && it.ends(it.prod[item]));
          Bits& then =
              state.behind.emplace_back(it.prod[item], state.scopes).second;
          it.behind(then, it.prod[item], head ? &at : nullptr,
                    head ? &tail : nullptr);
        }
        // Tests reduce on the tokens they name or all that may follow but
        // those. The state reads both what follows and what the test names.
        if (p.tests.empty()) {
          state.reduces.emplace_back(it.prod[item], la);
          return;
        }
        Bits on(it.nterms);
        Bits through(it.nterms);
        for (const Test& test : p.tests) {
          through.clear();
          if (test.unless || test.ahead.empty()) through = la;
          if (!reductionsOnly) {
            if (test.condition != 0)
              it.first[cfg.productions[cfg.conditions[test.condition - 1]].lhs]
                  .each([&](std::size_t t) {
                    state.named.push_back(static_cast<std::uint16_t>(t));
                  });
            else if (!test.unless &&
                     std::ranges::any_of(test.ahead, [&](std::uint16_t t) {
                       return t != kEndOfInput &&
                              t != cfg.regions[p.region].end;
                     }))
              la.each([&](std::size_t t) {
                if (t != kEndOfInput)
                  state.follow.push_back(static_cast<std::uint16_t>(t));
              });
          }
          for (const std::uint16_t t : test.ahead) {
            if (test.unless)
              through.reset(t);
            else if (t != kEndOfInput || la.test(t))
              through.set(t);
            if (!reductionsOnly && t != kEndOfInput) state.named.push_back(t);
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
  if (reductionsOnly) return state;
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

// Cells hold terminals whose lookaheads change the action, rivalled those
// reduced only as rivals of a token read. Seed the kernel items that supply
// those lookaheads.
std::vector<Bits> cells_of(const Items& it, Closure& closure,
                           const std::vector<Core>& cores, const Nodes& nodes,
                           const std::vector<Bits>& la,
                           const std::vector<RivalRow>& takes,
                           const Bits& always, std::vector<Bits>& cells,
                           std::vector<Bits>& rivalled) {
  const std::size_t n = it.nterms;
  std::vector<Bits> seeds(nodes.size(), Bits(n));
  Bits shifted(n), once(n), twice(n), read(n), own(n), rivals(n), told(n),
      mark(n), let(n);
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
      on[r] = f.terminals;
      for (const std::uint32_t from : f.from)
        on[r].merge(la[nodes.first[c] + from]);
      for (const auto& [from, less] : f.gated) {
        let = la[nodes.first[c] + from];
        on[r].merge(let.remove(less));
      }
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
    told.merge(twice);
    if (!told.any()) continue;
    // A core that reduces unconditionally has no decision to split on.
    if (core.reduces.size() == 1 && !shifted.any() &&
        reduced_alone(it.cfg, facts(it, closure, core.kernel,
                                    std::span(la).subspan(
                                        nodes.first[c], core.kernel.size()))) !=
            kNone)
      continue;
    cells[c] = told;
    for (std::size_t r = 0; r < core.reduces.size(); ++r) {
      const Flow& f = core.reduces[r].second;
      mark = on[r];
      mark &= told;
      mark.remove(f.terminals);
      for (const std::uint32_t from : f.from)
        seeds[nodes.first[c] + from].merge(mark);
      for (const auto& [from, less] : f.gated) {
        let = mark;
        seeds[nodes.first[c] + from].merge(let.remove(less));
      }
    }
  }
  return seeds;
}

// Settles which operator an operand belongs to. Where a node of level `l`
// is whole and a binary or postfix operator of level `m` comes, the tighter
// level takes the operand between them; at one level its grouping tells, or
// forbids both: the state then reads the token to refuse it.
void settle_infix(const Items& it, std::vector<LrState>& states) {
  const Cfg& cfg = it.cfg;
  if (cfg.infixes.empty()) return;
  // Per infix node or operator gate: its table, level and role.
  struct Place {
    std::uint32_t table = kNone, level = kNone;
    bool gate = false;
    std::span<const std::pair<std::uint16_t, std::uint32_t>> past{};
  };
  std::vector<Place> places(cfg.productions.size());
  // Per table, the terminals that begin binary or postfix operators, each
  // with the level of those operators; ascending.
  std::vector<std::vector<std::pair<std::uint16_t, std::uint32_t>>> opens(
      cfg.infixes.size());
  for (std::uint32_t x = 0; x < cfg.infixes.size(); ++x) {
    const Infix& table = cfg.infixes[x];
    for (std::uint32_t l = 0; l < table.levels.size(); ++l) {
      places[table.levels[l].node] = {x, l, false, table.levels[l].past};
      if (table.levels[l].group == Association::Prefix) continue;
      for (const auto p : cfg.productionsOf[table.levels[l].operators])
        if (cfg.productions[p].rhs.empty()) places[p] = {x, l, true};
      it.first[table.levels[l].operators].each([&](std::size_t t) {
        opens[x].emplace_back(static_cast<std::uint16_t>(t), l);
      });
    }
    std::ranges::sort(opens[x]);
  }
  std::map<std::uint32_t, std::vector<std::pair<std::uint16_t, std::uint32_t>>>
      copiedPast;
  if (cfg.turnContexts) {
    std::map<std::uint32_t, std::vector<std::uint16_t>> on;
    for (const auto& table : cfg.infixes)
      for (const auto& level : table.levels)
        for (const auto [t, p] : level.past) on[p].push_back(t);
    for (const auto [p, original] : cfg.turnContexts->infixCopies) {
      places[p] = places[original];
      places[p].past = {};
      if (const auto from = on.find(original); from != on.end()) {
        for (const auto t : from->second)
          copiedPast[cfg.productions[p].copyOf].emplace_back(t, p);
      }
    }
    for (auto& [p, row] : copiedPast) {
      std::ranges::sort(row);
      places[p].past = row;
    }
  }
  // The terminals on which a state does not begin the operator that comes;
  // the copies of nodes it reduces where the operator's gap test fails.
  Bits unread(it.nterms);
  std::map<std::pair<std::uint32_t, std::uint16_t>, std::uint32_t> limits;
  std::vector<std::tuple<std::uint32_t, std::uint16_t, std::uint32_t>> past;
  for (LrState& state : states) {
    bool emptied = false;
    past.clear();
    limits.clear();
    for (auto& [prod, on] : state.reduces) {
      const auto [x, l, gate, copies] = places[prod];
      if (x == kNone || gate) continue;
      const Infix::Level& level = cfg.infixes[x].levels[l];
      unread.clear();
      // Where the token begins operators of several levels, a reading
      // stays where one of them lets it.
      on.each([&](std::size_t t) {
        const auto [from, to] =
            std::ranges::equal_range(opens[x], static_cast<std::uint16_t>(t),
                                     {}, [](const auto& o) { return o.first; });
        if (from == to) return;
        if (cfg.terminals[t].body == kNoImage &&
            level.group != Association::Postfix) {
          const auto limit =
              l + cfg.infixes[x].order(l, std::span(&l, 1)).second;
          const auto [at, fresh] = limits.try_emplace(
              std::pair(x, static_cast<std::uint16_t>(t)), limit);
          if (!fresh) at->second = std::min(at->second, limit);
        }
        const auto [before, coming] = cfg.infixes[x].order(
            l, std::ranges::subrange(from, to) | std::views::values);
        const auto* copy = find_key(copies, static_cast<std::uint16_t>(t));
        if (!before || (copy && cfg.terminals[t].body == kNoImage)) {
          on.reset(t);
          if (copy)
            past.emplace_back(*copy, static_cast<std::uint16_t>(t), prod);
        }
        if (!coming) unread.set(t);
        if (!before && !coming) {
          state.barred = true;
          state.follow.push_back(static_cast<std::uint16_t>(t));
        }
      });
      if (!unread.any()) continue;
      // An operator begins with a token the state shifts, or with a symbol
      // that reads nothing, which it reduces.
      std::erase_if(state.shifts, [&](const auto& shift) {
        return unread.test(shift.first);
      });
      for (auto& [begun, with] : state.reduces)
        if (cfg.productions[begun].rhs.empty() && with.intersects(unread)) {
          with.remove(unread);
          emptied = emptied || !with.any();
        }
    }
    // A virtual token's gates retain the precedence of their individual levels.
    for (auto& [prod, on] : state.reduces) {
      const auto [x, l, gate, copies] = places[prod];
      if (x == kNone || !gate) continue;
      on.each([&](std::size_t t) {
        const auto limit = limits.find({x, static_cast<std::uint16_t>(t)});
        if (limit != limits.end() && l >= limit->second) on.reset(t);
      });
      emptied = emptied || !on.any();
    }
    if (emptied)
      std::erase_if(state.reduces,
                    [](const auto& reduce) { return !reduce.second.any(); });
    // A copy is reduced where its node is, under the node's scopes.
    for (const auto& [copy, t, original] : past) {
      auto at = std::ranges::lower_bound(state.reduces, copy, {},
                                         [](const auto& r) { return r.first; });
      if (at == state.reduces.end() || at->first != copy) {
        at = state.reduces.emplace(at, copy, Bits(it.nterms));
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
}

// The states joined wherever that changes neither a cell nor a token: the
// coarsest partition whose parts hold states of one core that decide alike
// on each terminal of their core's `cells` and move to one part on each
// symbol. A state that neither acts on such a terminal nor reads a rival of
// it decides there as the states it is grouped with do. Per state, its part;
// parts are numbered in the order of their first state.
std::vector<std::uint32_t> join_states(const Items& it,
                                       const std::vector<LrState>& states,
                                       const Graph& g,
                                       const std::vector<Bits>& cells,
                                       const std::vector<RivalRow>& takes,
                                       const Bits& always) {
  const std::size_t n = states.size();
  // Every core is reachable. With one state per core all parts are singletons.
  if (n == cells.size()) {
    std::vector<std::uint32_t> part(n);
    std::iota(part.begin(), part.end(), 0u);
    return part;
  }
  // What a state decides on a terminal of its core's cells: free, blocked
  // (no action, where it reads a rival), or the actions it takes, each set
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
      rivals.clear();
      read.each([&](std::size_t t) { rivals.merge(takes[t]); });
      cells[c].each([&](std::size_t t) {
        actions.clear();
        if (find_key(state.shifts, t)) actions.push_back(kNone);
        for (const auto& [prod, on] : state.reduces)
          if (on.test(t)) actions.push_back(prod);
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

std::vector<std::uint32_t> left_components(
    const Cfg& cfg, std::span<const std::uint32_t> prefix,
    const std::vector<bool>& nullable) {
  std::vector<std::uint32_t> starts{0}, edges;
  for (const auto& rules : cfg.productionsOf) {
    for (const auto p : rules) {
      const auto& rhs = cfg.productions[p].rhs;
      for (auto at = prefix.empty() ? 0u : prefix[p];
           at < rhs.size() && !is_terminal(rhs[at]); ++at) {
        const auto child = index_of(rhs[at]);
        edges.push_back(child);
        if (nullable.empty() || !nullable[child]) break;
      }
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
  const auto group = left_components(cfg, {}, blanks);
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
  // A nullable prefix has two forms: it read a token, or it stayed empty.
  // Each pair extends the preceding pair by one symbol and keeps the scopes
  // and takes of the symbols it reads.
  const auto ways = [&](const Production& p, bool blank, auto&& each) {
    const auto& rhs = p.rhs;
    Symbol read = kNone, skipped = kNone;
    std::size_t i = 0;
    for (; i + 1 < rhs.size() && nullable(rhs[i]); ++i) {
      const Symbol sym = rhs[i];
      const bool canRead = !it.blank[index_of(sym)];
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
      if (canRead) next = extend(next, skipped, copy(sym, true));
      read = next;
      skipped = extend(kNone, skipped, copy(sym, false));
    }
    if (rhs.empty()) return;
    const auto finish = [&](Symbol prefix, Symbol at) {
      const auto folded = i == 0 ? 0 : i - 1;
      std::vector<Symbol> way(rhs.begin() + folded, rhs.end());
      if (i != 0) way.front() = prefix;
      way[i - folded] = at;
      each(std::move(way), folded);
    };
    if (read != kNone) finish(read, rhs[i]);
    if (!nullable(rhs[i])) {
      finish(skipped, rhs[i]);
    } else {
      if (!it.blank[index_of(rhs[i])]) finish(skipped, copy(rhs[i], true));
      if (blank) finish(skipped, copy(rhs[i], false));
    }
  };
  // A pair stands for the symbols folded into it: it takes nothing, a turn
  // that read the prefix leads with it, and the rest keep their scopes and
  // takes.
  const auto replace = [](Production& p, std::vector<Symbol> rhs,
                          std::size_t folded) {
    p.erase(1, folded);
    if (folded != 0 && !p.takes.empty()) p.takes[0] = kNone;
    if (folded != 0 && p.prefixTurn == Production::PrefixTurn::reads)
      p.prefixTurn = Production::PrefixTurn::led;
    p.rhs = std::move(rhs);
  };
  // A production that tests its scope's end reads that end after its symbols.
  for (std::uint32_t q = 0; q < hidden.size(); ++q) {
    const Production& p = cfg.productions[q];
    if (fixed[p.lhs] || p.rhs.size() < (it.ends(q) ? 1u : 2u) ||
        !nullable(p.rhs[0]) ||
        (!hidden[q] && !it.begins[p.lhs].any_but(p.region)))
      continue;
    bool first = true;
    const Production& from = source(q);
    ways(from, true, [&](std::vector<Symbol>&& rhs, std::size_t folded) {
      if (first) {
        replace(cfg.productions[q], std::move(rhs), folded);
        first = false;
        return;
      }
      cfg.productions.push_back(from);
      replace(cfg.productions.back(), std::move(rhs), folded);
    });
  }
  while (!asked.empty()) {
    const auto [nt, reads] = asked.back();
    asked.pop_back();
    const std::uint32_t made = (reads ? full : empty)[nt];
    for (const std::uint32_t q : cfg.productionsOf[nt]) {
      const Production& p = source(q);
      const auto add = [&](std::vector<Symbol>&& rhs, std::size_t folded) {
        cfg.productions.push_back(p);
        cfg.productions.back().lhs = made;
        replace(cfg.productions.back(), std::move(rhs), folded);
      };
      if (reads) {
        ways(p, false, add);
      } else if (std::ranges::all_of(p.rhs, nullable)) {
        std::vector<Symbol> rhs;
        for (const Symbol s : p.rhs) rhs.push_back(copy(s, false));
        add(std::move(rhs), 0);
      }
    }
  }
  cfg.productionsOf.assign(cfg.nonterminals, {});
  for (std::uint32_t q = 0; q < cfg.productions.size(); ++q)
    if (cfg.productions[q].copyOf == kNone)
      cfg.productionsOf[cfg.productions[q].lhs].push_back(q);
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
      // A held end may stand past trivia this scope would have stopped at.
      if (narrower[p.region] &&
          std::ranges::find(test.ahead, kEndOfInput) != test.ahead.end())
        shadow.set(kEndOfInput);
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

// Each entry leaves its prefix conditions on the stack for its turns to
// consult. Implied prefixes are returned for context specialization first.
static std::vector<std::uint32_t> guard_turns(Cfg& cfg) {
  const std::size_t n = cfg.productions.size();
  std::vector<std::uint32_t> prefix(n);
  // A choice or sequence of conditions still reads no input. A transparent
  // unary rule uses the same marker as its child.
  std::vector<Symbol> guard(cfg.nonterminals, kNone);
  std::vector<bool> writes(cfg.nonterminals), tested(cfg.nonterminals),
      fallback(cfg.nonterminals);
  std::vector<std::uint32_t> pending(cfg.nonterminals);
  std::vector<std::vector<std::uint32_t>> parents(cfg.nonterminals);
  std::vector<std::uint32_t> work;
  for (std::uint32_t nt = 0; nt < cfg.nonterminals; ++nt) {
    for (const auto p : cfg.productionsOf[nt]) {
      const auto& q = cfg.productions[p];
      writes[nt] = writes[nt] || q.entry != kNone;
      tested[nt] = tested[nt] || q.tested();
      fallback[nt] = fallback[nt] || q.implied;
      if (q.start || std::ranges::any_of(q.rhs, is_terminal)) {
        pending[nt] = kNone;
        break;
      }
      for (const auto s : q.rhs) {
        ++pending[nt];
        parents[index_of(s)].push_back(nt);
      }
    }
    if (pending[nt] == 0 && !cfg.productionsOf[nt].empty()) work.push_back(nt);
  }
  while (!work.empty()) {
    const auto nt = work.back();
    work.pop_back();
    guard[nt] = nonterminal(nt);
    const auto& ways = cfg.productionsOf[nt];
    if (ways.size() == 1) {
      const auto& q = cfg.productions[ways.front()];
      if (q.rhs.size() == 1 && q.entry == kNone && !q.tested() &&
          q.takes.empty())
        guard[nt] = guard[index_of(q.rhs.front())];
    }
    for (const auto parent : parents[nt]) {
      tested[parent] = tested[parent] || tested[nt];
      writes[parent] = writes[parent] || writes[nt];
      fallback[parent] = fallback[parent] || fallback[nt];
      if (pending[parent] != kNone && --pending[parent] == 0)
        work.push_back(parent);
    }
  }
  bool needed = false;
  for (std::uint32_t p = 0; p < n; ++p) {
    const auto& rhs = cfg.productions[p].rhs;
    auto& at = prefix[p];
    while (at < rhs.size() && !is_terminal(rhs[at]) &&
           guard[index_of(rhs[at])] != kNone)
      ++at;
    needed |= at != 0 && at < rhs.size() && !is_terminal(rhs[at]);
  }
  if (!needed) return {};
  const auto group = left_components(cfg, prefix);
  struct Mark {
    Symbol symbol;
    std::uint16_t scope;
    std::uint32_t take;
    auto operator<=>(const Mark&) const = default;
  };
  const auto mark_at = [&](const Production& q, std::size_t i) {
    return Mark{guard[index_of(q.rhs[i])], q.scope_at(i),
                q.takes.empty() ? kNone : q.takes[i]};
  };
  std::map<std::uint32_t, std::map<Mark, std::uint32_t>> marks;
  std::vector<bool> turn(n);
  std::vector<std::uint32_t> deferred;
  for (std::uint32_t p = 0; p < n; ++p) {
    const auto& q = cfg.productions[p];
    const auto at = prefix[p];
    if (at == q.rhs.size() || is_terminal(q.rhs[at]) ||
        group[q.lhs] != group[index_of(q.rhs[at])])
      continue;
    turn[p] = true;
    for (std::uint32_t i = 0; i < at; ++i) {
      const auto nt = index_of(q.rhs[i]);
      if (fallback[nt]) deferred.push_back(nt);
      if (tested[nt] || writes[nt])
        marks[group[q.lhs]].try_emplace(mark_at(q, i), 0);
    }
  }
  if (!deferred.empty()) return deferred;
  std::map<Mark, std::pair<Symbol, Symbol>> answers;
  for (auto& [component, tests] : marks) {
    auto depth = static_cast<std::uint32_t>(tests.size());
    for (auto& [mark, index] : tests) {
      index = --depth;
      const auto [it, fresh] = answers.try_emplace(mark);
      if (!fresh) continue;
      auto& [yes, no] = it->second;
      yes = mark.symbol;
      no = kNone;
      const auto& ways = cfg.productionsOf[index_of(yes)];
      Production q;
      if (writes[index_of(yes)]) {
        q.lhs = cfg.nonterminals++;
        q.rhs = {yes};
        q.region = mark.scope;
        q.capture = true;
        if (mark.take != kNone) q.takes = {mark.take};
        yes = nonterminal(q.lhs);
        cfg.recordInputs.push_back(
            {static_cast<std::uint32_t>(cfg.productions.size()), {}, {}});
        cfg.productions.push_back(std::move(q));
        if (!tested[index_of(mark.symbol)]) continue;
        q = {};
      }
      if (ways.size() == 1 && atomic_test(cfg.productions[ways.front()])) {
        q = cfg.productions[ways.front()];
      } else {
        // A compound condition uses the same subparser for both answers.
        q.region = mark.scope;
        q.tests.emplace_back().condition =
            cfg.addCondition(index_of(mark.symbol), mark.scope);
        if (yes == mark.symbol) {
          q.lhs = cfg.nonterminals++;
          yes = nonterminal(q.lhs);
          cfg.productions.push_back(q);
        }
      }
      q.lhs = cfg.nonterminals++;
      no = nonterminal(q.lhs);
      q.tests.front().negate();
      cfg.productions.push_back(std::move(q));
    }
  }
  std::map<Symbol, Symbol> wrapped;
  for (std::uint32_t p = 0; p < n; ++p) {
    auto& q = cfg.productions[p];
    const auto at = turn[p] ? prefix[p] : 0;
    if (at) {
      std::vector<Cfg::Opening> opening;
      for (std::uint32_t i = 0; i < at; ++i) {
        const auto mark = mark_at(q, i);
        const auto nt = index_of(mark.symbol);
        if (tested[nt] || writes[nt])
          opening.push_back({index_of(answers.at(mark).first),
                             marks.at(group[q.lhs]).at(mark), writes[nt]});
      }
      if (std::ranges::any_of(opening, &Cfg::Opening::writes))
        cfg.recordInputs.push_back({p, q.rhs, q.takes});
      if (!opening.empty()) {
        cfg.openings.push_back(std::move(opening));
        q.opening = static_cast<std::uint32_t>(cfg.openings.size());
      }
      q.erase(0, at);
    }
    for (std::size_t i = turn[p] ? 1 : 0; i < q.rhs.size(); ++i) {
      auto& symbol = q.rhs[i];
      if (is_terminal(symbol) || !marks.contains(group[index_of(symbol)]))
        continue;
      const auto [it, fresh] =
          wrapped.try_emplace(symbol, nonterminal(cfg.nonterminals));
      if (fresh) ++cfg.nonterminals;
      symbol = it->second;
    }
  }
  for (const auto& [nt, outer] : wrapped) {
    const auto& tests = marks.at(group[index_of(nt)]);
    Symbol target = nt;
    for (const auto& [mark, depth] : std::views::reverse(tests)) {
      const auto lhs =
          depth + 1 == tests.size() ? outer : nonterminal(cfg.nonterminals++);
      const auto [yes, no] = answers.at(mark);
      for (const auto answer : {yes, no}) {
        if (answer == kNone) continue;
        auto& q = cfg.productions.emplace_back();
        q.lhs = index_of(lhs);
        q.region = mark.scope;
        q.rhs = {answer, target};
      }
      target = lhs;
    }
  }
  cfg.productionsOf.resize(cfg.nonterminals);
  for (std::uint32_t p = n; p < cfg.productions.size(); ++p)
    cfg.productionsOf[cfg.productions[p].lhs].push_back(p);
  return {};
}

// Token-only refusals become item bars except where their stack slots belong
// to an opening, whether that opening's conditions held or failed.
static std::vector<std::uint32_t> bar_tests(Cfg& cfg) {
  if (auto deferred = guard_turns(cfg); !deferred.empty()) return deferred;
  if (std::ranges::none_of(cfg.productions, atomic_test)) return {};
  std::vector<const Test*> refuses(cfg.nonterminals, nullptr);
  const auto ends_scope = [&](std::uint16_t t) {
    return t != kEndOfInput &&
           std::ranges::any_of(cfg.regions,
                               [&](const Region& r) { return r.end == t; });
  };
  for (std::uint32_t nt = 0; nt < cfg.nonterminals; ++nt) {
    const auto& ways = cfg.productionsOf[nt];
    if (ways.size() != 1) continue;
    const auto& q = cfg.productions[ways.front()];
    if (!atomic_test(q)) continue;
    const Test& test = q.tests.front();
    if (test.unless && !test.ahead.empty() && test.condition == 0 &&
        test.gap == Test::Gap::any && test.shadows.empty() && !test.elected &&
        std::ranges::none_of(test.ahead, ends_scope))
      refuses[nt] = &test;
  }
  if (std::ranges::none_of(refuses,
                           [](const Test* test) { return test != nullptr; }))
    return {};
  // Slots required below a nonterminal propagate to its callers, less the
  // symbols before the call. Largest first settles each nonterminal once.
  std::vector<std::uint32_t> needs(cfg.nonterminals);
  if (!cfg.openings.empty()) {
    std::vector<std::uint32_t> depths(cfg.openings.size());
    for (std::size_t i = 0; i < cfg.openings.size(); ++i)
      for (const auto& slot : cfg.openings[i])
        depths[i] = std::max(depths[i], slot.depth + 1);
    std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> callers(
        cfg.nonterminals);
    for (const auto& q : cfg.productions) {
      if (q.opening)
        needs[q.lhs] = std::max(needs[q.lhs], depths[q.opening - 1]);
      for (std::uint32_t at = 0; at < q.rhs.size(); ++at)
        if (!is_terminal(q.rhs[at]))
          callers[index_of(q.rhs[at])].emplace_back(q.lhs, at);
    }
    std::priority_queue<std::pair<std::uint32_t, std::uint32_t>> work;
    for (std::uint32_t nt = 0; nt < needs.size(); ++nt)
      if (needs[nt]) work.emplace(needs[nt], nt);
    while (!work.empty()) {
      const auto [depth, nt] = work.top();
      work.pop();
      if (needs[nt] != depth) continue;
      for (const auto [lhs, at] : callers[nt]) {
        if (depth <= at || depth - at <= needs[lhs]) continue;
        needs[lhs] = depth - at;
        work.emplace(needs[lhs], lhs);
      }
    }
  }
  const Items it(cfg);
  std::vector<bool> held;
  for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
    Production& q = cfg.productions[p];
    held.assign(q.rhs.size(), false);
    std::uint32_t depth = 0;
    for (std::size_t at = q.rhs.size(); at-- > 0;) {
      if (depth) {
        held[at] = true;
        --depth;
      }
      const auto s = q.rhs[at];
      if (!is_terminal(s)) depth = std::max(depth, needs[index_of(s)]);
    }
    // A disjoint negative test becomes a bar on the next symbol kept, which
    // takes the gap of the first test cut before it; of tests that end their
    // production, the first stays where its gap is not the production's scope.
    const auto cut = [&](std::size_t at) -> const Test* {
      const Symbol s = q.rhs[at];
      const Test* test =
          held[at] || is_terminal(s) ? nullptr : refuses[index_of(s)];
      if (test && std::ranges::any_of(test->ahead, [&](std::uint16_t t) {
            return it.after[it.base[p] + at].test(t);
          }))
        return nullptr;
      return test;
    };
    std::size_t last = q.rhs.size();
    while (last > 0 && cut(last - 1)) --last;
    const bool keeps = last < q.rhs.size() && q.scope_at(last) != q.region;
    std::uint32_t keep = 0;
    std::size_t gap = 0;
    for (std::size_t at = 0; at < q.rhs.size(); ++at) {
      const Symbol s = q.rhs[at];
      if (const Test* test = keeps && at == last ? nullptr : cut(at)) {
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
  return {};
}

Bits trivia_shadows(const Cfg& cfg, const Bits& scopes) {
  Bits out(cfg.terminals.size());
  scopes.each([&](std::size_t r) {
    for (const std::uint16_t t : cfg.regions[r].shadows) out.set(t);
  });
  return out;
}

std::uint32_t reduced_alone(const Cfg& cfg, const LrState& state) {
  if (!state.shifts.empty() || state.reduces.size() != 1 || state.barred)
    return kNone;
  const std::uint32_t lone = state.reduces.front().first;
  const Production& q = cfg.productions[lone];
  const bool emptyNode =
      q.rhs.empty() && q.entry != kNone &&
      cfg.rows[cfg.entries[q.entry].action]->kind == WriteKind::create;
  return lone != 0 && (!q.tested() || q.conditionedOnly()) && !q.start &&
                 !emptyNode
             ? lone
             : kNone;
}

// The state `state` goes to on `x`, kNone where it has no edge on it.
static std::uint32_t target(const LrState& state, Symbol x) {
  const auto* to = is_terminal(x) ? find_key(state.shifts, x)
                                  : find_key(state.gotos, index_of(x));
  return to ? *to : kNone;
}

// Adds the tokens gates let through to the reductions of `states` where one
// may be in hand, and to a state's `through` those it does not read.
// `gated` holds the reductions closed with them, or none where they add
// nothing.
static void reduce_through_gates(
    const Items& it, std::vector<LrState>& states,
    const std::vector<decltype(LrState::reduces)>& gated) {
  const Cfg& cfg = it.cfg;
  Bits let(it.nterms);
  for (const Bits& gate : it.gates) let.merge(gate);
  // Per state, the tokens its lexer reads, and of those gates let through,
  // the ones that may be in hand.
  std::vector<Bits> reads(states.size(), Bits(it.nterms)), held;
  for (std::size_t s = 0; s < states.size(); ++s) {
    for (const auto& [terminal, to] : states[s].shifts) reads[s].set(terminal);
    for (const auto& [prod, on] : states[s].reduces)
      if (!cfg.productions[prod].testedOnly()) reads[s].merge(on);
  }
  held = reads;
  for (Bits& tokens : held) tokens &= let;
  // Per state, each production reduced there with a state the reduction
  // leads to: where the production is read from, the state its symbol leads to.
  std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> leads(
      states.size());
  for (std::uint32_t from = 0; from < states.size(); ++from)
    for (const auto& [nt, to] : states[from].gotos)
      for (const std::uint32_t p : cfg.productionsOf[nt]) {
        std::uint32_t at = from;
        for (const Symbol x : cfg.productions[p].rhs)
          if (at != kNone) at = target(states[at], x);
        if (at != kNone) leads[at].emplace_back(p, to);
      }
  for (auto& list : leads) sort_unique(list);
  std::vector<Bits> added(states.size(), Bits(it.nterms));
  Worklist work(states.size());
  work.all();
  Bits more, fired;
  while (!work.empty()) {
    const std::uint32_t s = work.take();
    for (auto& [prod, on] : states[s].reduces) {
      if (const auto* also = find_key(gated[s], prod)) {
        more = *also;
        more.remove(on);
        more &= held[s];
        on.merge(more);
        added[s].merge(more);
      }
      fired = on;
      fired &= held[s];
      if (!fired.any()) continue;
      for (auto to = std::ranges::lower_bound(
               leads[s], std::pair{prod, std::uint32_t{0}});
           to != leads[s].end() && to->first == prod; ++to)
        if (held[to->second].merge(fired)) work.add(to->second);
    }
  }
  for (std::size_t s = 0; s < states.size(); ++s) {
    added[s].remove(reads[s]);
    added[s].each([&](std::size_t t) {
      states[s].through.push_back(static_cast<std::uint16_t>(t));
    });
  }
}

static LrAutomaton automaton_of(const Cfg& cfg,
                                const std::vector<RivalRow>& takes,
                                const Bits& always, std::uint32_t maxStates) {
  const Items it(cfg);
  const std::vector<Start> starts = start_kernels(it);
  std::vector<std::uint32_t> startCores;
  Closure closure(it);
  const std::vector<Core> cores =
      cores_of(it, closure, starts, startCores, maxStates);
  Graph g;
  for (std::uint32_t c = 0; c < cores.size(); ++c) {
    g.coreOf.push_back(c);
    std::vector<std::uint32_t>& to = g.to.emplace_back();
    for (const auto& [symbol, target] : cores[c].edges) to.push_back(target);
  }
  Nodes nodes(cores, g);
  std::vector<Bits> cells(cores.size(), Bits(it.nterms));
  std::vector<Bits> rivalled(cores.size(), Bits(it.nterms));
  auto la = lookaheads(it, cores, g, nodes, starts, startCores);
  std::vector<std::uint32_t> startStates = startCores;
  std::vector<Bits> selected;
  if (auto seeds = cells_of(it, closure, cores, nodes, la, takes, always, cells,
                            rivalled);
      std::ranges::any_of(seeds, &Bits::any)) {
    la.clear();
    const Relation flow(cores, g, nodes);
    auto full = maxStates ? seeds : std::move(seeds);
    spread(flow, full);
    if (auto made = split(cores, nodes, full, starts, startCores, startStates,
                          maxStates)) {
      g = std::move(*made);
    } else {
      // Choices rank by reductions, rivals and incoming contexts per estimated
      // propagation work. Only context-dependent choices need refinement.
      struct Hot {
        std::uint32_t core;
        std::uint16_t terminal;
        double score;
      };
      std::vector<Hot> hot;
      std::vector<std::uint32_t> incoming(cores.size(), 0);
      std::vector<std::size_t> cost(it.nterms, 0), uses(it.nterms, 0);
      for (const Bits& bits : full)
        bits.each([&](std::size_t t) { ++cost[t]; });
      for (const Core& core : cores)
        for (const auto& [symbol, target] : core.edges) ++incoming[target];
      Bits varying(it.nterms);
      for (std::uint32_t c = 0; c < cores.size(); ++c) {
        varying.clear();
        for (std::uint32_t k = nodes.first[c]; k != nodes.first[c + 1]; ++k)
          seeds[k].each([&](std::size_t t) {
            if (uses[t]++ == 0) varying.set(t);
          });
        varying.each([&](std::size_t t) {
          const double score = static_cast<double>(cores[c].reduces.size() + 1 +
                                                   rivalled[c].test(t)) *
                               std::max(incoming[c], 1u) /
                               (static_cast<double>(cost[t]) * uses[t]);
          hot.push_back({c, static_cast<std::uint16_t>(t), score});
          uses[t] = 0;
        });
      }
      std::ranges::sort(hot, [](const auto& a, const auto& b) {
        return a.score != b.score ? a.score > b.score
                                  : std::pair{a.core, a.terminal} <
                                        std::pair{b.core, b.terminal};
      });
      const auto select = [&](std::size_t keep) {
        selected.assign(cores.size(), Bits(it.nterms));
        for (std::size_t i = 0; i < keep; ++i)
          selected[hot[i].core].set(hot[i].terminal);
      };
      const auto refine = [&](std::size_t keep,
                              std::vector<std::uint32_t>& startsOf) {
        select(keep);
        std::vector<Bits> rel = seeds;
        for (std::uint32_t c = 0; c < cores.size(); ++c)
          for (std::uint32_t k = nodes.first[c]; k != nodes.first[c + 1]; ++k)
            rel[k] &= selected[c];
        spread(flow, rel);
        return split(cores, nodes, rel, starts, startCores, startsOf,
                     maxStates);
      };
      full.clear();
      // More seeds can only split states. Find the largest prefix that fits.
      std::size_t fits = 0, fails = hot.size();
      Graph best = std::move(g);
      std::vector<std::uint32_t> bestStarts = startCores;
      while (fits + 1 < fails) {
        const std::size_t mid = fits + (fails - fits) / 2;
        std::vector<std::uint32_t> trialStarts;
        if (auto trial = refine(mid, trialStarts)) {
          fits = mid;
          best = std::move(*trial);
          bestStarts = std::move(trialStarts);
        } else {
          fails = mid;
        }
      }
      select(fits);
      g = std::move(best);
      startStates = std::move(bestStarts);
    }
    nodes = Nodes(cores, g);
    la = lookaheads(it, cores, g, nodes, starts, startStates);
  }
  std::vector<Bits> through;
  if (!it.gates.empty())
    through = lookaheads(it, cores, g, nodes, starts, startStates, true);
  std::vector<LrState> states;
  std::vector<decltype(LrState::reduces)> gated(
      through.empty() ? 0 : g.coreOf.size());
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
    if (through.empty()) continue;
    const auto in =
        std::span(through).subspan(nodes.first[s], core.kernel.size());
    if (!std::ranges::equal(in, lookahead))
      gated[s] = facts(it, closure, core.kernel, in, true).reduces;
  }
  if (!through.empty()) reduce_through_gates(it, states, gated);
  pass_trivia(it, states);
  settle_infix(it, states);
  const auto part = join_states(it, states, g, cells, takes, always);
  // A part keeps its first state's edges and kernel and all its reductions and
  // test tokens.
  std::vector<std::vector<std::uint32_t>> groups;
  for (std::uint32_t s = 0; s < states.size(); ++s) {
    if (part[s] == groups.size()) groups.emplace_back();
    groups[part[s]].push_back(s);
  }
  LrAutomaton out;
  out.states.reserve(groups.size());
  for (const auto& group : groups) {
    const auto first = group.front(), core = g.coreOf[first];
    LrState& state = out.states.emplace_back(std::move(states[first]));
    for (auto& [terminal, to] : state.shifts) to = part[to];
    for (auto& [nt, to] : state.gotos) to = part[to];
    if (state.kernel.empty()) {
      for (const auto& pos : cores[core].kernel)
        state.kernel.emplace_back(it.prod[pos.item], it.dot[pos.item]);
      if (!selected.empty())
        rivalled[core].each([&](std::size_t t) {
          if (!selected[core].test(t))
            state.doubted.push_back(static_cast<std::uint16_t>(t));
        });
    }
    if (group.size() > 1) {
      std::map<std::uint32_t, Bits> reduces;
      // What one of them reads for itself, the part reads.
      Bits read(it.nterms);
      std::vector<std::uint16_t> through;
      for (const auto s : group) {
        auto& from = s == first ? state : states[s];
        for (auto& [prod, on] : from.reduces) {
          if (!cfg.productions[prod].testedOnly()) {
            Bits own = on;
            for (const std::uint16_t t : from.through) own.reset(t);
            read.merge(own);
          }
          const auto [at, fresh] = reduces.try_emplace(prod, std::move(on));
          if (!fresh) at->second.merge(on);
        }
        through.insert(through.end(), from.through.begin(), from.through.end());
        if (s == first) continue;
        state.named.insert(state.named.end(), from.named.begin(),
                           from.named.end());
        state.follow.insert(state.follow.end(), from.follow.begin(),
                            from.follow.end());
        state.barred = state.barred || from.barred;
      }
      state.reduces.assign(std::make_move_iterator(reduces.begin()),
                           std::make_move_iterator(reduces.end()));
      std::erase_if(through, [&](std::uint16_t t) { return read.test(t); });
      state.through = std::move(through);
    }
    for (std::vector<std::uint16_t>* list :
         {&state.named, &state.follow, &state.through})
      sort_unique(*list);
  }
  for (std::size_t i = 1; i < startStates.size(); ++i)
    out.conditions.push_back(part[startStates[i]]);
  return out;
}

TurnContexts::TurnContexts(Cfg& cfg, const LrAutomaton& lr,
                           std::span<const std::uint32_t> guarded) {
  const auto& productions = cfg.productions;
  const auto original = productions.size();
  auto of = std::move(cfg.productionsOf);
  const auto conditions = cfg.conditions.size();
  const auto nnts = cfg.nonterminals;
  // Infix nodes stay whole; nodes, gates and guarded copies inherit their
  // level.
  std::vector<std::uint8_t> infix(original);
  for (const auto& table : cfg.infixes)
    for (const auto& level : table.levels) {
      infix[level.node] = 2;
      for (const auto p : of[level.operators])
        if (productions[p].rhs.empty()) infix[p] = 1;
      for (const auto [t, p] : level.past) infix[p] = 1;
    }
  std::vector<bool> affected(nnts);
  std::vector<std::vector<std::uint32_t>> parents(nnts), inverses(original);
  std::vector<std::uint32_t> work;
  for (std::uint32_t p = 0; p < original; ++p) {
    const auto& q = productions[p];
    if (q.copyOf != kNone) inverses[q.copyOf].push_back(p);
    for (const auto s : q.rhs)
      if (!is_terminal(s)) parents[index_of(s)].push_back(q.lhs);
  }
  std::vector<bool> visited(nnts);
  const auto visit = [&](std::uint32_t nt) {
    if (!visited[nt]) {
      visited[nt] = true;
      work.push_back(nt);
    }
  };
  for (const auto nt : guarded) visit(nt);
  std::vector<std::uint32_t> leaves;
  while (!work.empty()) {
    const auto nt = work.back();
    work.pop_back();
    for (const auto p : of[nt]) {
      const auto& q = productions[p];
      if (q.implied && !affected[nt]) {
        affected[nt] = true;
        leaves.push_back(nt);
      }
      for (const auto symbol : q.rhs)
        if (!is_terminal(symbol)) visit(index_of(symbol));
    }
  }
  // Omissions competing in one state keep the same fallback decision.
  std::vector<std::vector<std::uint32_t>> statesOf(nnts),
      impliedIn(lr.states.size());
  for (std::uint32_t s = 0; s < lr.states.size(); ++s)
    for (const auto& [p, on] : lr.states[s].reduces)
      if (productions[p].implied) {
        const auto nt = productions[p].lhs;
        statesOf[nt].push_back(s);
        impliedIn[s].push_back(nt);
      }
  std::vector<bool> reached(lr.states.size());
  for (std::size_t i = 0; i < leaves.size(); ++i)
    for (const auto s : statesOf[leaves[i]]) {
      if (reached[s]) continue;
      reached[s] = true;
      for (const auto nt : impliedIn[s])
        if (!affected[nt]) {
          affected[nt] = true;
          leaves.push_back(nt);
        }
    }
  work = std::move(leaves);
  while (!work.empty()) {
    const auto nt = work.back();
    work.pop_back();
    for (const auto parent : parents[nt])
      if (!affected[parent]) {
        affected[parent] = true;
        work.push_back(parent);
      }
  }
  const auto append = [&](Production q, std::uint32_t original = kNone) {
    const auto p = static_cast<std::uint32_t>(cfg.productions.size());
    cfg.productions.push_back(std::move(q));
    if (original != kNone && infix[original])
      infixCopies.emplace_back(p, original);
    return p;
  };
  std::uint32_t falseCondition = 0;
  const auto false_test = [&] {
    if (falseCondition == 0)
      falseCondition = cfg.addCondition(cfg.nonterminals++, 0);
    return falseCondition;
  };
  std::unordered_map<std::uint32_t, Symbol> gateOf;
  const auto gate = [&](std::uint32_t state, std::uint16_t scope) {
    if (const auto known = gateOf.find(state); known != gateOf.end())
      return known->second;
    const auto& from = lr.states[state];
    const auto active = cfg.nonterminals++;
    const auto condition = cfg.addCondition(active, scope);
    const auto root = cfg.conditions[condition - 1];
    Production negative;
    negative.lhs = cfg.nonterminals++;
    negative.region = scope;
    negative.tests.emplace_back().condition = condition;
    negative.tests.back().unless = true;
    const auto answer = nonterminal(negative.lhs);
    append(std::move(negative));
    gateOf.emplace(state, answer);
    LrState reader;
    reader.named = from.named;
    reader.follow = from.follow;
    reader.barred = from.barred;
    reader.scopes = from.scopes;
    reader.doubted = from.doubted;
    reader.through = from.through;
    reader.kernel = {{root, 0}};
    const auto action = [&](Production q, const Bits& on, const Bits& scopes) {
      q.lhs = active;
      const auto p = append(std::move(q));
      reader.reduces.emplace_back(p, on);
      reader.behind.emplace_back(p, scopes);
    };
    const auto terms = [](const Bits& on) {
      std::vector<std::uint16_t> out;
      on.each(
          [&](std::size_t t) { out.push_back(static_cast<std::uint16_t>(t)); });
      return out;
    };
    for (const auto& [p, on] : from.reduces) {
      Production q;
      q.region = productions[p].region;
      if (productions[p].implied) {
        q.tests.emplace_back().condition = false_test();
        q.tests.back().ahead = terms(on);
      } else {
        q.tests = productions[p].tests;
        if (q.tests.empty()) q.tests.emplace_back().ahead = terms(on);
      }
      const auto* behind = find_key(from.behind, p);
      action(std::move(q), on, behind ? *behind : from.scopes);
    }
    for (const auto [t, target] : from.shifts) {
      Production q;
      q.region = scope;
      q.tests.emplace_back().ahead = {t};
      Bits on(cfg.terminals.size());
      on.set(t);
      const auto* under = find_key(from.governs, t);
      action(std::move(q), on, under ? *under : from.scopes);
    }
    readers.push_back(std::move(reader));
    return answer;
  };
  // Callers are specialized by entry state; converged item tails are shared.
  std::unordered_map<std::uint64_t, Symbol> copies;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> sites;
  const auto symbol_at = [&](std::uint32_t state, Symbol symbol) {
    if (is_terminal(symbol) || !affected[index_of(symbol)]) return symbol;
    const auto key = std::uint64_t{state} << 32 | index_of(symbol);
    const auto [known, fresh] =
        copies.try_emplace(key, nonterminal(cfg.nonterminals));
    if (fresh) {
      ++cfg.nonterminals;
      sites.emplace_back(state, index_of(symbol));
    }
    return known->second;
  };
  const auto rewrite = [&](Production& q, std::uint32_t state) {
    for (auto& symbol : q.rhs) {
      const auto old = symbol;
      symbol = symbol_at(state, old);
      state = target(lr.states[state], old);
      if (state == kNone) return;
    }
  };
  rewrite(cfg.productions[0], 0);
  for (std::size_t i = 0; i < conditions; ++i)
    rewrite(cfg.productions[cfg.conditions[i]], lr.conditions[i]);
  struct Tail {
    std::uint32_t production, dot, state;
    Symbol symbol = kNone;
    std::uint32_t next = kNone, uses = 0;
    bool complete = false;
  };
  std::vector<std::uint32_t> base(original);
  std::uint32_t items = 0;
  for (std::uint32_t p = 0; p < original; ++p) {
    base[p] = items;
    items += static_cast<std::uint32_t>(productions[p].rhs.size());
  }
  std::unordered_map<std::uint64_t, std::uint32_t> tailOf;
  std::vector<Tail> tails;
  const auto tail_at = [&](std::uint32_t p, std::uint32_t dot,
                           std::uint32_t state) {
    const auto key = std::uint64_t{base[p] + dot} << 32 | state;
    const auto [at, fresh] =
        tailOf.try_emplace(key, static_cast<std::uint32_t>(tails.size()));
    if (fresh) tails.push_back({p, dot, state});
    ++tails[at->second].uses;
    return at->second;
  };
  struct Alternative {
    std::uint32_t production, lhs, state, tail;
  };
  std::vector<Alternative> alternatives;
  std::size_t site = 0, tail = 0;
  while (site < sites.size() || tail < tails.size()) {
    while (site < sites.size()) {
      const auto [state, nt] = sites[site++];
      const auto lhs = index_of(copies.at(std::uint64_t{state} << 32 | nt));
      for (const auto p : of[nt])
        alternatives.push_back(
            {p, lhs, state,
             productions[p].rhs.empty() ? kNone : tail_at(p, 0, state)});
    }
    while (tail < tails.size()) {
      const auto at = tail++;
      const auto [p, dot, state, symbol, next, uses, complete] = tails[at];
      const auto old = productions[p].rhs[dot];
      tails[at].symbol = symbol_at(state, old);
      const auto reached = target(lr.states[state], old);
      if (reached == kNone) continue;
      if (dot + 1 == productions[p].rhs.size())
        tails[at].complete = true;
      else {
        const auto next = tail_at(p, dot + 1, reached);
        tails[at].next = next;
      }
    }
  }
  // An absent transition discards its entire alternative, including shared
  // tails.
  std::vector<std::uint8_t> viable(tails.size());
  for (std::uint32_t t = 0; t < tails.size(); ++t) {
    auto at = t;
    work.clear();
    while (viable[at] == 0) {
      work.push_back(at);
      if (tails[at].next == kNone) {
        viable[at] = tails[at].complete ? 2 : 1;
        break;
      }
      at = tails[at].next;
    }
    for (const auto part : work) viable[part] = viable[at];
  }
  std::vector<Symbol> shared(tails.size(), kNone);
  std::vector<std::uint32_t> pending;
  const auto share = [&](std::uint32_t at) {
    if (shared[at] == kNone) {
      shared[at] = nonterminal(cfg.nonterminals++);
      pending.push_back(at);
    }
    return shared[at];
  };
  const auto emit = [&](std::uint32_t p, std::uint32_t lhs, std::uint32_t state,
                        std::uint32_t first, bool whole) {
    const auto& from = productions[p];
    Production q;
    q.lhs = lhs;
    q.rule = from.rule;
    q.alternative = from.alternative;
    q.region = from.region;
    if (whole) {
      q.prefixTurn = from.prefixTurn;
      q.entry = from.entry;
      q.tests = from.tests;
      q.opening = from.opening;
      q.capture = from.capture;
      q.start = from.start;
      q.rank = from.rank;
    }
    const auto begin = first == kNone ? 0 : tails[first].dot;
    auto end = static_cast<std::uint32_t>(from.rhs.size());
    for (auto at = first; at != kNone; at = tails[at].next) {
      const auto& part = tails[at];
      q.rhs.push_back(part.symbol);
      if (!from.scopes.empty()) q.scopes.push_back(from.scope_at(part.dot));
      if (!from.takes.empty()) q.takes.push_back(from.takes[part.dot]);
      if (part.next != kNone && tails[part.next].uses > 1 && infix[p] != 2) {
        end = tails[part.next].dot;
        q.rhs.push_back(share(part.next));
        if (!from.scopes.empty()) q.scopes.push_back(from.scope_at(end));
        if (!from.takes.empty()) q.takes.push_back(kNone);
        break;
      }
    }
    const auto bars = std::ranges::lower_bound(
        from.bars, begin, {}, [](const auto& b) { return b.first; });
    for (auto b = bars; b != from.bars.end() && b->first <= end; ++b)
      q.bars.emplace_back(b->first - begin, b->second);
    if (from.implied) q.rhs.push_back(gate(state, q.region));
    return append(std::move(q), whole ? p : kNone);
  };
  for (const auto& [p, lhs, state, first] : alternatives) {
    if (first != kNone && viable[first] != 2) continue;
    const auto made = emit(p, lhs, state, first, true);
    for (const auto inverse : inverses[p]) {
      Production copy = productions[inverse];
      copy.lhs = lhs;
      copy.rhs = cfg.productions[made].rhs;
      copy.copyOf = made;
      append(std::move(copy), inverse);
    }
  }
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto at = pending[i];
    emit(tails[at].production, index_of(shared[at]), tails[at].state, at,
         false);
  }
  cfg.productionsOf = std::move(of);
  cfg.productionsOf.resize(cfg.nonterminals);
  for (auto& row : cfg.productionsOf) row.clear();
  for (std::uint32_t p = 0; p < cfg.productions.size(); ++p) {
    const auto& q = cfg.productions[p];
    if (q.copyOf == kNone &&
        (p >= original || !affected[q.lhs] || p == 0 || q.start))
      cfg.productionsOf[q.lhs].push_back(p);
  }
}

LrAutomaton build_lr1(Cfg& cfg, const std::vector<RivalRow>& takes,
                      const Bits& always, std::uint32_t maxStates) {
  if (!cfg.turnContexts) {
    if (const auto deferred = bar_tests(cfg); !deferred.empty()) {
      cfg.turnContexts = std::make_shared<TurnContexts>(
          cfg, automaton_of(cfg, takes, always, maxStates), deferred);
      bar_tests(cfg);
    }
  }
  return automaton_of(cfg, takes, always, maxStates);
}

}  // namespace cursiv::engine::gen
