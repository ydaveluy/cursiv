#include "cursiv/engine/completion/Caret.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/engine/ast/AstBuilder.hpp"
#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Routes.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"

namespace cursiv::engine {

namespace {

// Every way a lexer state ends a terminal.
std::span<const LexAccept> all_endings(const Tables& t) {
  const auto last = std::ranges::max(t.lexStates, {}, &LexState::accept).accept;
  return {t.lexEnds, t.lexEndAt[last + 1]};
}

// DFA states at the cut, sharing the suffix of walks that meet at a block
// boundary.
class CutLexer {
 public:
  CutLexer(const Tables& tables, std::string_view prefix,
           const CancellationToken& stop)
      : t(tables), _prefix(prefix), _stop(stop), _met(tables.lexStates.size()) {
    for (const LexAccept& a : all_endings(t))
      _back = std::max<unsigned>(_back, a.back);
  }

  std::uint16_t operator()(TextOffset from) {
    std::uint16_t state = 1;
    _path.clear();
    for (std::size_t i = from; i < _prefix.size() && state; ++i) {
      if ((i & 63) == 0 && _prefix.size() - i >= 64) {
        if ((i & 1023) == 0) throwIfCancelled(_stop);
        const auto key = std::uint64_t{i} << 16 | state;
        if (const auto it = _ends.find(key); it != _ends.end()) {
          state = it->second;
          break;
        }
        _path.push_back(key);
      }
      state = t.transition(state, t.byteClass[byte_at(_prefix.data() + i)]);
    }
    for (const auto key : _path) _ends.emplace(key, state);
    return state;
  }

  // Calls `visit(accept, n)` with the ends of each lexer state `n` bytes past
  // `state`, as far as a token looks past its end: over the bytes of `after`,
  // then over any.
  template <class Visit>
  void past(std::uint16_t state, std::string_view after, Visit&& visit) {
    std::vector<std::uint16_t> states{state}, further;
    for (unsigned n = 0; n <= _back && !states.empty(); ++n) {
      for (const auto s : states) {
        visit(t.lexStates[s].accept, n);
        if (n == _back) continue;
        if (n < after.size()) {
          if (const auto to =
                  t.transition(s, t.byteClass[byte_at(after.data() + n)]))
            further.push_back(to);
        } else {
          const auto* list = t.lexLeads + t.lexLeadAt[s];
          for (const auto to : std::span(list + 1, *list))
            if (!std::exchange(_met[to], 1)) further.push_back(to);
        }
      }
      for (const auto to : further) _met[to] = 0;
      states.swap(further);
      further.clear();
    }
  }

  // The furthest place past `from` where a token of `mode` may end, as what
  // follows the cut decides; `from` for none.
  TextOffset furthest(const LexMode& mode, TextOffset from) {
    std::uint16_t state = 1;
    TextOffset last = from;
    for (TextOffset i = from; i < _prefix.size() && state != 0;) {
      state = t.transition(state, t.byteClass[byte_at(_prefix.data() + i++)]);
      ends(mode, t.lexStates[state].accept, 0,
           [&](unsigned before) { last = std::max(last, i - before); });
    }
    past(state, {}, [&](std::uint16_t accept, unsigned n) {
      ends(mode, accept, n, [&](unsigned before) {
        last = std::max(last, static_cast<TextOffset>(_prefix.size() - before));
      });
    });
    return last;
  }

  // Whether a token of `mode` goes on from `state`, where none ends whatever
  // follows.
  bool inside(const LexMode& mode, std::uint16_t state) {
    if (!lex_continues(mode.onward, state)) return false;
    bool ended = false;
    past(state, {}, [&](std::uint16_t accept, unsigned n) {
      ends(mode, accept, n, [&](unsigned) { ended = true; });
    });
    return !ended;
  }

  // Visit token starts before `limit` that reach the cut, from last to first.
  template <class Visit>
  void reaching(TextOffset limit, Visit&& visit) const {
    // Sets of lexer states, a flag per state: none, then all, then the ones
    // met.
    const std::size_t count = t.lexStates.size();
    ValueIndex<std::string> sets;
    // Per set and byte class, one plus the predecessor set, zero until
    // computed.
    std::vector<std::uint32_t> before;
    const auto id = [&](std::string&& states) {
      const auto set = sets.intern(std::move(states));
      before.resize(sets.values.size() * t.lexClassCount);
      return static_cast<std::uint32_t>(set);
    };
    id(std::string(count, 0));
    std::uint32_t set = id('\0' + std::string(count - 1, 1));
    const char* const text = _prefix.data();
    std::size_t i = limit == 0 ? 0 : _prefix.size();
    // A byte back, the stop read every 64 KiB.
    const auto back = [&] {
      if ((--i & 0xFFFF) == 0) throwIfCancelled(_stop);
    };
    while (i != 0 && set != 0) {
      const std::string& on = *sets.values[set];
      const std::size_t row = static_cast<std::size_t>(set) * t.lexClassCount;
      // A set that begins no token is left as it is by the bytes that lead to
      // it.
      if (!on[1])
        while (i != 0 &&
               before[row + t.byteClass[byte_at(text + i - 1)]] == set + 1)
          back();
      if (i == 0) break;
      back();
      const unsigned cls = t.byteClass[byte_at(text + i)];
      if (before[row + cls] == 0) {
        std::string led(count, 0);
        for (std::uint32_t s = 1; s < count; ++s)
          led[s] = on[t.transition(s, cls)];
        before[row + cls] = id(std::move(led)) + 1;
      }
      set = before[row + cls] - 1;
      if (i < limit && (*sets.values[set])[1])
        visit(static_cast<TextOffset>(i));
    }
  }

 private:
  // Calls `visit` with how far before the cut each token of `mode` ends that
  // `accept` ends, `n` bytes past the cut.
  template <class Visit>
  void ends(const LexMode& mode, std::uint16_t accept, unsigned n,
            Visit&& visit) const {
    auto word = mode.win.at(0, accept);
    while (word > kWinNone) {
      const LexResolution& end = t.resolutions[word & ~kWinResolved];
      if (end.back >= n) visit(end.back - n);
      word = end.otherwise;
    }
    if (word != kWinNone && n == 0) visit(0U);
  }

  const Tables& t;
  std::string_view _prefix;
  const CancellationToken& _stop;
  std::unordered_map<std::uint64_t, std::uint16_t> _ends;
  std::vector<std::uint64_t> _path;
  // How far past its end a token may look, and the states met on the way.
  unsigned _back = 0;
  std::vector<std::uint8_t> _met;
};

// The text before a caret read as far as it goes: the stacks left where the
// caret stands, and what may be written there.
class Stand : private Machine::CaretTests {
 public:
  // Reads `cst` up to `cut` from the last edit before `from` that the text
  // before `forced` made: one reading up to `from`, then all of them; `loose`,
  // all past an edit, else one. The token at the caret begins at `held`.
  Stand(const Language& language, const Cst& cst, TextOffset from,
        TextOffset forced, TextOffset held, TextOffset gap, TextOffset cut,
        bool loose, CutLexer& atCut, const CancellationToken& cancelToken)
      : _language(language),
        t(language.tables),
        _stop(cancelToken),
        _held(held),
        _gap(gap),
        _cut(cut),
        _atCut(atCut),
        _before(cst.text()),
        _builder(_before),
        _m(t, _before.text(), _builder.stream(), cancelToken, this) {
    reserve_for(_builder.stream(), cut);
    Machine& m = _m;
    _edited = m.stand(CstBuilder::stands(cst), from, forced);
    _began = static_cast<TextOffset>(m.at - m.src);
    if (loose) from = _edited ? _began : cut;
    // The end of the text read stands for a token no state acts on, so the
    // stack is left as the tokens made it.
    m.read_to(m.src + from, t.terminalCount);
    const NodeCount stood = m.tape.records();
    // An edit that stands at `from` leaves nothing to read up to there.
    const bool begun = _edited && !loose && _began == from;
    const Exit exit = begun ? Exit::refused : run(m);
    // Truncation can change the last token's guard even before the caret.
    // Resume at the earlier boundary when its reading differs from the tree.
    if (!loose && exit == Exit::refused && m.endReads &&
        m.tok.terminal() == t.terminalCount) {
      m.forked = std::min(m.forked, m.tok.begin());
      if (m.tape.records() != stood && m.forked == from) {
        const auto& last = _before[_before.leafBefore(_before.size())];
        const auto id = cst.leafAfter(from - 1);
        const auto rule = [&](const CstNode& leaf) {
          const auto* e = language.grammar.element(leaf.element());
          return e && e->terminal ? e->rule : 0;
        };
        if (last.end == from && id < cst.size() && !cst[id].isRecovered() &&
            (last.begin != cst[id].begin || rule(last) != rule(cst[id])))
          m.forked = std::min({m.forked, last.begin, cst[id].begin});
      }
    }
    if ((!loose && m.forked < from) || exit != Exit::refused ||
        (!begun && m.tok.begin() < from))
      return;
    _capture = true;
    _stacks.clear(std::span<const Frame>(m.frames, m.top));
    const auto top = static_cast<std::uint32_t>(m.top - m.frames) - 1;
    const char* const past = m.at;
    if (from == cut) {
      _roots.push_back({top, past, kNoStack, m.indented});
      return;
    }
    // From there on every reading is kept: each action of a split, to the
    // caret. The token that touches the caret is told with the mode of the
    // state that read it.
    m.read_to(m.src + cut, m.ended);
    // A terminal can end here after looking further ahead. A matcher may have
    // taken over earlier.
    std::vector<std::uint64_t> words(t.followWords);
    std::uint64_t previous = 0;
    const auto possible = [&](TextOffset begin, const char* end) {
      const auto key = span(m, token(begin, end, 0));
      if (key == previous) return words.data();
      previous = key;
      std::ranges::fill(words, 0);
      const auto mark = [&](std::uint16_t term) {
        words[term / 64] |= std::uint64_t{1} << (term % 64);
      };
      std::uint16_t state = 1;
      for (const char* p = m.src + begin; p < end && state; ++p) {
        if (p >= m.watchedTo) m.watch(p);
        if (t.match && t.lexStates[state].accept)
          for (const auto& a : t.endings(t.lexStates[state].accept))
            if (a.guard == LexTest::match) mark(a.term);
        state = t.transition(state, t.byteClass[byte_at(p)]);
      }
      _atCut.past(state, {end, m.end}, [&](std::uint16_t accept, unsigned n) {
        for (const auto& a : t.endings(accept))
          if (a.back == n) mark(a.term);
      });
      return words.data();
    };
    // The readings of one place and context take their tokens in one round,
    // those furthest back first, on stacks they share: readings that meet go
    // on as one. A split met again in the same context and way opens nothing.
    struct Live {
      Reading reading;
      TextOffset invented;
      Routes::Again again;
      Root context;
      bool alone = false;
    };
    // The readings to come, by the place of their round and the order of its
    // first reading, in the order a reading at a time would meet them; and the
    // number of the round to come of each place and context, in that order.
    std::map<std::pair<const char*, std::uint32_t>, std::vector<Live>> later;
    std::map<std::pair<const char*, std::uint64_t>, std::uint32_t> rounds;
    std::uint32_t numbered = 1;
    later[{past, 0}].push_back(
        {{top, 2 * m.under(), past, Token{nullptr, 0}, m.indented}, 0, {}, {}});
    std::vector<Live> open, made, ways;
    Routes routes;
    std::set<std::tuple<SplitSite, std::uint64_t, std::uint32_t>> splits;
    std::unordered_set<Root, Root::Hash> known;
    // The spans of the tokens whose reading read the caret.
    std::unordered_set<std::uint64_t> reached;
    // Per node a shift made, the tokens held by the reading that made it.
    std::unordered_map<std::uint32_t, std::uint32_t> shiftedBy;
    const auto context = [](const Root& r) {
      return std::uint64_t{r.held} << 32 | r.tests;
    };
    // The rounds one place may take: the readings of any further one are lost.
    constexpr unsigned kMaxRounds = 128;
    const char* here = past;
    std::uint64_t round = 0;
    unsigned spent = 0;
    // The readings a step made, in that order: those in the round's context
    // and place take their tokens next, the first first; any other in its own
    // round.
    const auto add = [&] {
      const auto mid =
          std::ranges::stable_partition(made, [&](const Live& l) {
            return l.reading.at != here || context(l.context) != round;
          }).begin();
      for (auto l = made.begin(); l != mid; ++l) {
        const auto [at, fresh] =
            rounds.try_emplace({l->reading.at, context(l->context)}, numbered);
        numbered += fresh ? 1 : 0;
        later[{l->reading.at, at->second}].push_back(*l);
      }
      for (auto l = made.end(); l != mid;) open.push_back(*--l);
      made.clear();
    };
    // Of the readings made that differ by the tokens they hold alone, the first
    // goes on, holding the tokens of any.
    std::map<std::tuple<std::uint32_t, TextOffset, Indented, std::uint32_t,
                        TextOffset>,
             std::size_t>
        waits;
    const auto meet = [&] {
      waits.clear();
      std::size_t count = 0;
      for (const Live& l : made) {
        const auto held = l.context.held;
        if (held != kNoStack) {
          const TextOffset begin = holder(held).begin;
          const auto [first, fresh] =
              waits.try_emplace({alike(l.reading.node), l.invented,
                                 l.reading.indented, l.context.tests, begin},
                                count);
          if (!fresh) {
            auto& any = made[first->second].context.held;
            if (any != held)
              any = static_cast<std::uint32_t>(_readers.intern(
                  {kNoStack, 0, {}, kNoToken, begin, begin, any, held}));
            continue;
          }
        }
        made[count++] = l;
      }
      made.resize(count);
    };
    // A repaired leaf can span several tokens of the reading.
    const auto lastLeaf = cst.leafAfter(held);
    const bool repaired = lastLeaf < cst.size() && cst[lastLeaf].isRecovered();
    // A speculative token is held once at its reader, before any split or
    // reduction.
    const auto holds_after = [&](const Live& o, Token taken,
                                 std::uint32_t node) {
      if (taken.head & kReplaced) return o.context.held;
      const auto begin = taken.begin();
      const auto mode = t.stateMode[_stacks.state(node)];
      const bool touches =
          taken.end == m.end &&
          (begin == held || (repaired && begin > held && begin < cut));
      if (!touches && !reads_on(taken, reached, mode, _chain))
        return o.context.held;
      const auto from = static_cast<TextOffset>(o.reading.at - m.src);
      const auto end = static_cast<TextOffset>(taken.end - m.src);
      // One in hand is held already, where it was read.
      if (o.reading.tok.end != nullptr && o.context.held != kNoStack &&
          holder(o.context.held).begin == begin) {
        Holder kept = holder(o.context.held);
        kept.terminal = taken.terminal();
        kept.end = end;
        return static_cast<std::uint32_t>(_readers.intern(std::move(kept)));
      }
      return static_cast<std::uint32_t>(
          _readers.intern({node, from, o.reading.indented, taken.terminal(),
                           begin, end, o.context.held, kNoStack}));
    };
    while (!later.empty()) {
      if (const char* const at = later.begin()->first.first; at != here) {
        here = at;
        spent = 0;
        const auto rest = later.upper_bound({here, ~std::uint32_t{0}});
        if (std::next(later.begin()) != rest) {
          for (auto l = later.begin(); l != rest; l = later.erase(l)) {
            rounds.erase({here, context(l->second.front().context)});
            made.insert(made.end(), l->second.begin(), l->second.end());
          }
          meet();
          round = ~std::uint64_t{0};
          add();
        }
      }
      auto next = later.extract(later.begin());
      if (++spent > kMaxRounds) continue;
      open = std::move(next.mapped());
      round = context(open.front().context);
      rounds.erase({here, round});
      std::ranges::reverse(open);
      _stacks.round();
      while (!open.empty()) {
        throwIfCancelled(_stop);
        Live o = open.back();
        open.pop_back();
        if (o.alone) _stacks.round();
        const auto state = _stacks.state(o.reading.node);
        const std::uint16_t mode = t.stateMode[state];
        _chain = o.context.tests;
        Explorer x(m, _stacks, o.reading, {.routes = &routes});
        x.invented = o.invented;
        const auto reads = m.endReads;
        _sharing = &routes;
        const Exit exit = step_down(x, o.again);
        _sharing = nullptr;
        // The first state that reads after unconditional reductions owns the
        // token.
        const auto node = mode != kNoToken       ? o.reading.node
                          : x.reader != kNoStack ? x.reader
                          : x.taken.end          ? _stacks.parent(x.node)
                                                 : x.node;
        Token seen = x.taken.end != nullptr ? x.taken : x.tok;
        // A step with no token in hand reads the one it acts on.
        if (o.reading.tok.end == nullptr && seen.end != nullptr &&
            m.endReads != reads)
          reached.insert(span(m, seen));
        // Met where its token's shift made a node another reading went on
        // from, it takes its step again alone if it holds other tokens; met
        // before, if it holds the token it read.
        if (exit == Exit::joined && !o.alone && _turns.empty()) {
          auto maker = shiftedBy.find(x.node);
          if (maker == shiftedBy.end())
            maker = shiftedBy.find(_stacks.first_of(x.node));
          if (x.taken.end != nullptr
                  ? maker == shiftedBy.end() ||
                        maker->second != holds_after(o, seen, node)
                  : mode != kNoToken && o.reading.tok.end == nullptr &&
                        o.again.step == nullptr && seen.terminal() != m.ended &&
                        holds_after(o, seen, node) != o.context.held) {
            routes.entries.clear();
            o.alone = true;
            open.push_back(o);
            continue;
          }
        }
        const bool turned = !_turns.empty();
        each_way(
            routes, o.context.tests,
            [&](const Routes::Entry& way, std::uint32_t tests) {
              Root parted = o.context;
              parted.tests = tests;
              ways.push_back({way.reading, way.invented, way.again, parted});
            });
        const Root before = o.context;
        o.context.tests = _chain;
        if (exit == Exit::split) {
          if (splits.emplace(x.site(x.arms), context(o.context), routes.tail)
                  .second) {
            const Followed arms =
                followed(m, _stacks, x, x.arms, x.armCount, x.rereads);
            Reading r = x.reading();
            if (o.reading.tok.end == nullptr && r.tok.end != nullptr)
              o.context.held = holds_after(o, r.tok, node);
            for (std::uint32_t arm = arms.begin; arm != arms.end; ++arm) {
              r.resume = arm;
              made.push_back({r, x.invented, {.pin = routes.tail}, o.context});
            }
          }
        } else if (exit == Exit::shifted) {
          // The tokens read on to the caret, the one touching it last, are
          // held.
          o.context.held = holds_after(o, x.taken, node);
          shiftedBy.emplace(x.node, o.context.held);
          Reading next = x.reading();
          next.tok = {nullptr, 0};
          made.push_back({next, x.invented, {}, o.context});
        } else if (exit == Exit::refused && x.tok.terminal() == m.ended &&
                   (held == cut || (o.context.held != kNoStack &&
                                    holder(o.context.held).begin >= held))) {
          // A guard may need the candidate to finish reading the gap.
          const auto at = x.tok.begin();
          o.context.pendingGap = at < cut && held == cut &&
                                 x.at == m.src + gap && at >= gap &&
                                 m.endReads != reads;
          o.context.node = x.node;
          o.context.at = x.at;
          o.context.indented = x.indented;
          if ((at == cut || o.context.pendingGap) &&
              known.insert(o.context).second)
            _roots.push_back(o.context);
        }
        // The cut may shorten the preceding token or turn it into trivia.
        // Try its other readings at the original boundary and validate them on
        // the edit.
        const auto initial = _stacks.state(node);
        const auto lexer = t.stateMode[initial];
        const bool reading =
            lexer != kNoToken && !o.again.step && o.reading.resume == 2 * state;
        if (reading && seen.begin() == cut && o.reading.at < m.end &&
            m.endReads != reads) {
          const auto prior = m.endReads;
          seen = m.walk(o.reading.at, lexer, 1, o.reading.at);
          if (m.endReads != prior) reached.insert(span(m, seen));
        }
        const auto begin = seen.begin();
        // Where the caret decides whether a token goes on, it may also read up
        // to the furthest end.
        const char* furthest = seen.end;
        if (reading && begin < held && seen.end != nullptr &&
            m.endReads != reads) {
          furthest = std::max(seen.end,
                              m.src + _atCut.furthest(t.modes[lexer], begin));
          if (seen.end == m.src + begin) seen.end = furthest;
          reached.insert(span(m, seen));
        }
        if (reading && seen.terminal() != t.indentTerminal &&
            seen.terminal() != t.dedentTerminal &&
            o.reading.at <= m.src + begin && begin < cut &&
            seen.end != nullptr &&
            (begin == held || reads_on(seen, reached, lexer, _chain))) {
          auto end = m.end;
          if (begin < held) {
            const auto leaf = cst.leafAfter(begin);
            end = seen.end;
            if (begin < gap && leaf < cst.size() && cst[leaf].begin == begin)
              end = m.src + (cst[leaf].isRecovered() ? gap : cst[leaf].end);
            end = std::min(end, m.src + held);
            reached.insert(span(m, token(begin, end, 0)));
          }
          const auto follow = t.setOf(t.followOf[initial]);
          o.context = before;
          // The other terminals, the highest first.
          const auto others = [&](const char* to) {
            const auto reach = possible(begin, to);
            for (std::uint32_t w = t.followWords; w-- != 0;)
              for (auto bits = reach[w] & follow[w]; bits;) {
                const auto bit =
                    static_cast<unsigned>(std::bit_width(bits) - 1);
                bits &= ~(std::uint64_t{1} << bit);
                const auto term = static_cast<std::uint16_t>(64 * w + bit);
                if (term == seen.terminal() && seen.end == to) continue;
                Reading other = o.reading;
                other.node = node;
                other.resume = 2 * initial + 1;
                other.tok = token(begin, to, term);
                Root pending = before;
                pending.held = holds_after(o, other.tok, node);
                other.tok.head |= kReplaced | kTold;
                made.push_back({other, o.invented, {}, pending});
              }
          };
          others(end);
          if (furthest > end && furthest <= m.src + held) {
            reached.insert(span(m, token(begin, furthest, 0)));
            others(furthest);
          }
        }
        made.insert(made.end(), ways.begin(), ways.end());
        ways.clear();
        add();
        if (turned || o.alone) _stacks.round();
      }
    }
  }

  // Where the first split began whose readings the text before the caret
  // did not tell apart; past every offset for none.
  [[nodiscard]] TextOffset forked() const { return _m.forked; }
  // Where the reading set out from, and whether past an edit.
  [[nodiscard]] TextOffset began() const { return _began; }
  [[nodiscard]] bool edited() const { return _edited; }
  [[nodiscard]] bool stands() const { return !_roots.empty(); }

  // Offer terminals that can replace the text up to `resume` while
  // preserving the reading before the caret.
  void offer(TextOffset resume, std::vector<NextFeature>& out) {
    const auto text = _before.text();
    Machine& m = _m;
    const AstTables& ast = _language.ast;
    const auto replaced = text.substr(_cut, resume - _cut);
    _suffix = text.substr(resume);
    // By lexer mode, and whether a bracket mutes line ends.
    std::map<std::pair<std::uint16_t, bool>, Mode> modes;
    std::vector<std::uint64_t> candidates(t.followWords);
    for (const Root& root : _roots) {
      const auto state = _stacks.state(root.node);
      const auto reader = t.stateMode[state];
      const Indented in = root.indented;
      auto [it, added] = modes.try_emplace({reader, in.muted()}, reader);
      if (added && (!replaced.empty() || _gap < _cut)) {
        Mode& mode = it->second;
        Machine source(t, text, _builder.stream(), _stop);
        if (!replaced.empty()) {
          const auto begin = source.src + _cut;
          source.matchTies = m.matchTies;
          mode.replaced = source.walk(begin, reader, 1, begin);
          mode.scanReach = source.scanReach;
          m.matchTies = source.matchTies;
        }
        if (_gap < _cut) {
          source.ended = t.terminalCount;
          mode.trivia = trivia_at(source, _gap, mode.mode, in);
          const auto* cut = text.data() + _cut;
          if (mode.trivia.end && mode.trivia.end > cut) {
            const auto width = t.word_width(cut, text.data() + text.size());
            source.read_to(source.src + _cut + width, t.terminalCount);
            mode.inside =
                trivia_at(source, mode.trivia.begin, mode.mode, in).end != cut;
          }
        }
      }
      const auto* follow = t.setOf(t.followOf[state]);
      for (std::uint32_t w = 0; w < t.followWords; ++w)
        candidates[w] |= follow[w];
    }
    struct Continuation {
      std::uint32_t tests, fresh;
      Routes::Again again;
    };
    Walk<Continuation> paths;
    auto& open = paths.open;
    Routes routes;
    std::map<std::uint32_t, bool> fits;
    // Each feature offered once, in the order first found.
    using Key = std::tuple<std::uint16_t, const PropertyMetaData*,
                           const ReferenceFilter*, bool>;
    const auto key = [](const NextFeature& f) {
      return Key{f.feature, f.property, f.narrow, f.entered};
    };
    std::set<Key> offered;
    candidates[0] &= ~std::uint64_t{1};
    std::vector<std::uint16_t> terminals;
    for (std::uint32_t w = 0; w < t.followWords; ++w)
      for (auto bits = candidates[w]; bits != 0; bits &= bits - 1)
        terminals.push_back(
            static_cast<std::uint16_t>(64 * w + std::countr_zero(bits)));
    std::ranges::sort(terminals, {}, [&](std::uint16_t terminal) {
      return t.terminalOrder[terminal];
    });
    for (const std::uint16_t terminal : terminals) {
      // Indentation is made by the parse, never written.
      if (t.terminalTrivia[terminal] != Trivia::none ||
          terminal == t.indentTerminal || terminal == t.dedentTerminal)
        continue;
      throwIfCancelled(_stop);
      // The text ends at the caret in the token tried: a state that reads
      // the text again there reads it.
      m.read_to(m.end, terminal);
      const Token pinned = token(_cut, m.src + _cut, terminal);
      Explorer::Closure closure{_chain};
      for (const Root& root : _roots) {
        // A terminal the root's state has no action for is refused there.
        const std::uint32_t state = _stacks.state(root.node);
        if (!t.inSet(t.followOf[state], terminal)) continue;
        const Mode& mode =
            modes.at({t.stateMode[state], root.indented.muted()});
        fits.clear();
        const auto fits_text = [&](std::uint32_t tests) {
          const auto [fit, fresh] = fits.try_emplace(tests);
          if (fresh)
            fit->second = written(terminal, mode, root, tests, replaced);
          return fit->second;
        };
        // Validate a spelling only for a shift that can add a distinct
        // feature.
        const auto keep = [&](const NextFeature& f) {
          const auto item = key(f);
          if (offered.contains(item)) return;
          if (!fits_text(root.tests))
            open.clear();
          else if (_chain == root.tests || fits_text(_chain)) {
            offered.insert(item);
            out.push_back(f);
          }
        };
        closure.context = std::uint64_t{mode.mode} << 32 | root.held;
        paths.clear();
        routes.pins.clear();
        open.push_back(
            {{root.node, 2 * state + 1, root.at, pinned, root.indented},
             {root.tests, 0, {}}});
        // Each way down the stacks the readings share.
        while (!open.empty()) {
          throwIfCancelled(_stop);
          const auto r = open.back().reading;
          const auto [tests, fresh, way] = open.back().context;
          _chain = tests;
          open.pop_back();
          Explorer x(
              m, _stacks, r,
              {.routes = &routes, .closure = &closure, .keepShift = false});
          x.fresh = fresh;
          _sharing = &routes;
          const Exit exit = step_down(x, way);
          _sharing = nullptr;
          each_way(
              routes, tests,
              [&](const Routes::Entry& other, std::uint32_t parted) {
                open.push_back({other.reading, {parted, fresh, other.again}});
              });
          if (exit == Exit::split) {
            if (paths.first(x, std::uint64_t{_chain} << 32 | x.fresh)) {
              // The arms go on with the tests before `takes` probes them.
              const Continuation arms{_chain, x.fresh, {.pin = routes.tail}};
              paths.branch(
                  x, followed(m, _stacks, x, x.arms, x.armCount, x.rereads),
                  arms);
            }
            continue;
          }
          if (exit != Exit::shifted || x.taken.terminal() != terminal) continue;
          // The member the token is read for: the write its own leaf
          // carries, else that of the innermost rule it begins.
          const std::uint32_t below = x.node;
          bool named = false;
          const auto each = [&](std::uint32_t state, auto&& visit) {
            if (const std::uint32_t list = ast.caretOf[state]; list != 0)
              for (std::uint32_t k = ast.caretAt[list - 1];
                   k != ast.caretAt[list]; ++k)
                visit(ast.caretWord[k]);
          };
          // Offers `write` told at `node`, `above` frames under the token:
          // its node begins with the token where its rule's state is reached
          // through frames this reading made of no text and repetitions.
          const auto add = [&](std::uint32_t write, std::uint32_t node,
                               std::uint32_t above) {
            NextFeature next;
            next.feature = terminal;
            next.property = &ast.meta->fields[ast.memberOf[write]];
            if (ast.meta->narrowOf != nullptr)
              next.narrow = ast.meta->narrowOf[write];
            for (; node != kNoStack && !next.entered;
                 node = _stacks.parent(node), ++above) {
              bool turn = false;
              each(_stacks.state(node), [&](std::uint32_t word) {
                next.entered =
                    next.entered || word == (kCaretNode | write << 16);
                turn = turn || word == kCaretTurn;
              });
              if (above >= x.fresh && !turn) break;
            }
            keep(next);
            named = true;
          };
          each(x.under(), [&](std::uint32_t word) {
            if (word >> 30 == 0 && (word & 0xFFFF) == terminal)
              add(word >> 16, below, 0);
          });
          for (std::uint32_t node = below, above = 0;
               !named && node != kNoStack;
               node = _stacks.parent(node), ++above) {
            each(_stacks.state(node), [&](std::uint32_t word) {
              if (word >> 30 != kCaretRule >> 30) return;
              const std::uint64_t* const set =
                  ast.caretSets + std::size_t{word & 0xFFFF} * t.followWords;
              if (((set[terminal / 64] >> (terminal % 64)) & 1) != 0)
                add((word >> 16) & 0x3FFF, node, above);
            });
            if (above >= x.fresh) break;
          }
          if (!named) {
            NextFeature next;
            next.feature = terminal;
            keep(next);
          }
        }
      }
    }
  }

 private:
  using Question =
      std::tuple<Machine::Predicate, const char*, const char*, const char*,
                 std::uint64_t, std::uint32_t, std::uint32_t>;
  // A test left to the candidate, and the first place it or one before it
  // in its chain reads from.
  struct PendingTest {
    Machine::Predicate predicate;
    const char* at;
    const char* gap;
    Token token;
    Indented indent;
    std::uint32_t prior;
    const char* first;
    // What it asks, whatever was asked before it.
    [[nodiscard]] Question question() const {
      return {predicate,  at,           gap,           token.end,
              token.head, indent.level, indent.bracket};
    }
  };

  bool test(Machine::Predicate predicate, const char* p, const char* gap,
            Token tok, Indented indent) override {
    if (!_capture || tok.end != _m.end) {
      const auto result =
          _m.on_text([&] { return predicate(_m, p, gap, tok, indent); });
      if (!result.atCut && tok.end != _m.end) return result.value;
      if (!_capture) {
        _m.forked = std::min(_m.forked, static_cast<TextOffset>(p - _m.src));
        return result.value;
      }
    }
    PendingTest asked{predicate, p, gap, tok, indent, _chain, std::min(p, gap)};
    // One its chain asked at this place adds nothing.
    for (auto k = _chain; k != 0 && _tests[k - 1].at == p;
         k = _tests[k - 1].prior)
      if (_tests[k - 1].question() == asked.question()) return true;
    if (_chain) asked.first = std::min(asked.first, _tests[_chain - 1].first);
    const auto [number, fresh] = _numberOf.try_emplace(
        std::pair(asked.question(), _chain), _tests.size() + 1);
    if (fresh) _tests.push_back(asked);
    _chain = number->second;
    // A reading on the shared stacks goes on in a context of its own: it
    // meets no node made before.
    if (_sharing != nullptr) {
      _turns.emplace_back(_sharing->entries.size(), _chain);
      _stacks.round();
    }
    return true;
  }

  // Visits each way down the last step on the shared stacks parted into, with
  // the tests it parted in: `tests`, or those the step had left by then.
  template <class Visit>
  void each_way(Routes& routes, std::uint32_t tests, Visit&& visit) {
    for (std::size_t k = 0, turn = 0; k < routes.entries.size(); ++k) {
      for (; turn < _turns.size() && _turns[turn].first <= k; ++turn)
        tests = _turns[turn].second;
      visit(routes.entries[k], tests);
    }
    routes.entries.clear();
    _turns.clear();
  }

  // Keep the longer side of an edit in place across candidates.
  std::string_view splice(std::string_view word) {
    const auto limit = std::min(kMaxDocument, _spliced.max_size());
    const auto size = std::uint64_t{_cut} + word.size() + _suffix.size();
    if (size > limit)
      throw std::length_error(
          "completion text exceeds the document size limit");
    std::size_t at = _cut;
    const std::size_t room = limit - _suffix.size();
    if (_cut <= _suffix.size()) {
      const auto head = _spliced.empty() ? 0 : _spliced.size() - _suffix.size();
      const auto need = _cut + word.size();
      const auto grown = std::min<std::uint64_t>(
          room, std::max<std::uint64_t>(need, 2 * std::uint64_t{head}));
      at = (head >= need ? head : grown) - word.size();
    }
    if (_spliced.size() != at + word.size() + _suffix.size()) {
      _spliced.resize(at + word.size());
      _spliced.append(_suffix);
    }
    char* begin = _spliced.data() + (at - _cut);
    if (at != _wordAt) _before.text().copy(begin, _cut);
    _wordAt = at;
    word.copy(_spliced.data() + at, word.size());
    return {begin, static_cast<std::size_t>(size)};
  }

  // How a spelling fares, from worst to best: refused, undecided, left open by
  // a scanner that a check ran past the caret, or read.
  enum class Fit : std::uint8_t { refused, opaque, open, fits };

  // One check of a spelling: passed, refused, or open where a scanner it ran
  // read past the caret.
  template <class Check>
  Fit judged(Machine& m, Check&& check) const {
    m.scanReach = 0;
    if (check()) return Fit::fits;
    return m.scanReach > _cut ? Fit::open : Fit::refused;
  }

  Fit holds(Machine& m, std::uint32_t tests, std::size_t length) {
    unsigned checked = 0;
    Fit held = Fit::fits;
    for (; tests && held != Fit::refused; tests = _tests[tests - 1].prior) {
      if ((checked++ & 1023) == 0) throwIfCancelled(_stop);
      const auto& test = _tests[tests - 1];
      Token tok = test.token;
      tok.end = m.src + (tok.end - _m.src);
      if (tok.begin() == _cut && tok.end == m.src + _cut) tok.end += length;
      held = std::min(held, judged(m, [&] {
                        return test.predicate(m, m.src + (test.at - _m.src),
                                              m.src + (test.gap - _m.src), tok,
                                              test.indent);
                      }));
    }
    return held;
  }

  // A stack left at the caret, by its top, with where its last token ends;
  // and the stack whose state read the token that touches the caret, where
  // this reading read one.
  struct Root {
    std::uint32_t node = 0;
    const char* at = nullptr;
    std::uint32_t held = kNoStack;
    Indented indented{};
    std::uint32_t tests = 0;
    bool pendingGap = false;
    bool operator==(const Root&) const = default;
    struct Hash {
      std::size_t operator()(const Root& r) const {
        return std::hash<std::uint64_t>{}(
            std::uint64_t{r.node} << 32 ^
            reinterpret_cast<std::uintptr_t>(r.at) ^
            std::uint64_t{r.held} << 40 ^ r.indented.level ^ r.tests);
      }
    };
  };

  // The trivia that covers the byte before the caret: where it begins and
  // ends, a null end for none.
  struct TriviaSpan {
    TextOffset begin = 0;
    const char* end = nullptr;
  };
  // What the mode reads of the replaced text and the trivia before the caret.
  struct Mode {
    std::uint16_t mode;
    Token replaced{nullptr, kNoToken};
    TextOffset scanReach = 0;
    TriviaSpan trivia;
    bool inside = false;
  };

  // A token whose reading went on to the caret, from `begin` to `end`: the
  // stack and indentation that read it, and the one held before it. With no
  // stack, no token: what `prior` or `other` holds.
  struct Holder {
    std::uint32_t node;
    TextOffset from;
    Indented indented;
    std::uint16_t terminal;
    TextOffset begin, end;
    std::uint32_t prior, other;
    auto operator<=>(const Holder&) const = default;
  };

  [[nodiscard]] const Holder& holder(std::uint32_t held) const {
    return *_readers.values[held];
  }

  // A node for the stacks of `node`, the same for stacks of the same states.
  std::uint32_t alike(std::uint32_t node) {
    std::vector<std::uint32_t> open{node}, under;
    while (!open.empty()) {
      const auto at = open.back();
      if (at < _stacks.base() || _alike.contains(at)) {
        open.pop_back();
        continue;
      }
      under.assign(1, _stacks.parent(at));
      _stacks.others(at, [&](std::uint32_t other) {
        under.push_back(_stacks.parent(other));
      });
      const auto count = open.size();
      for (auto& parent : under)
        if (const auto known = _alike.find(parent); known != _alike.end())
          parent = known->second;
        else if (parent >= _stacks.base())
          open.push_back(parent);
      if (open.size() != count) continue;
      std::ranges::sort(under);
      under.erase(std::ranges::unique(under).begin(), under.end());
      _alike.emplace(
          at,
          _firstOf.try_emplace({_stacks.state(at), under}, at).first->second);
      open.pop_back();
    }
    return node < _stacks.base() ? node : _alike.at(node);
  }

  // Re-read a held token in the edited text, from the stack and indentation
  // that read it before the edit.
  [[nodiscard]] bool keeps_held(Machine& m, const Holder& held) {
    const std::uint32_t state = _stacks.state(held.node);
    const std::uint16_t mode = t.stateMode[state];
    const bool indent =
        held.terminal == t.indentTerminal || held.terminal == t.dedentTerminal;
    if (indent) {
      Indented level = held.indented;
      const Token token = m.indentation(m.src + held.from, level);
      return token.end == m.src + held.end && token.terminal() == held.terminal;
    }
    const char* const start = m.src + held.begin;
    Token tok = m.walk(start, mode, 1, start);
    const auto ends = [&] { return tok.end == m.src + held.end; };
    // Its state may also read a longer text as this token.
    return (ends() && tok.terminal() == held.terminal) ||
           (takes(m, _stacks,
                  {held.node, 0, m.src + held.from, tok, held.indented},
                  2 * state, 1, held.terminal, &tok) &&
            ends());
  }

  // The candidate's opening must leave the tokens read on to it, and the token
  // or trivia to its left, intact.
  Fit keeps_before(Machine& m, std::string_view word, const Mode& site,
                   const Root& root) {
    unsigned checked = 0;
    Fit kept = Fit::refused;
    std::vector<std::pair<std::uint32_t, Fit>> open{{root.held, Fit::fits}};
    std::set<std::pair<std::uint32_t, Fit>> met;
    while (!open.empty() && kept != Fit::fits) {
      auto [k, fit] = open.back();
      open.pop_back();
      if (k == kNoStack) {
        kept = std::max(kept, fit);
        continue;
      }
      if ((checked++ & 1023) == 0) throwIfCancelled(_stop);
      if (!met.emplace(k, fit).second) continue;
      const Holder& held = holder(k);
      if (held.node == kNoStack)
        open.emplace_back(held.other, fit);
      else
        fit = std::min(fit, judged(m, [&] { return keeps_held(m, held); }));
      if (fit != Fit::refused) open.emplace_back(held.prior, fit);
    }
    if (kept == Fit::refused) return kept;
    return std::min(
        kept, judged(m, [&] {
          if (site.trivia.end || root.pendingGap) {
            const auto from = root.pendingGap ? _gap : site.trivia.begin;
            return (!root.pendingGap &&
                    site.trivia.end != _before.text().data() + _cut &&
                    !t.word_width(word.data(), word.data() + word.size())) ||
                   trivia_at(m, from, site.mode, root.indented).end ==
                       m.src + _cut;
          }
          const char* start = m.src + _held;
          return root.held != kNoStack || _held == _cut ||
                 m.walk(start, site.mode, 1, start).end <= m.src + _cut;
        }));
  }

  // A pending test can read the token in any mode.
  std::uint16_t reader(TextOffset begin, std::uint16_t mode,
                       std::uint32_t tests) const {
    return tests && _tests[tests - 1].first <= _m.src + begin ? kNoToken : mode;
  }

  // Where a token begins and ends, as one key.
  static std::uint64_t span(Machine& m, Token tok) {
    return std::uint64_t{tok.begin()} << 32 |
           static_cast<TextOffset>(tok.end - m.src);
  }

  // Whether a token before the one touching the caret is read by a lexer that
  // goes on to the caret: its span is in `reached`, or it is read for every
  // terminal and the automaton from it reaches the caret.
  bool reads_on(Token tok, const std::unordered_set<std::uint64_t>& reached,
                std::uint16_t mode, std::uint32_t tests) {
    const TextOffset begin = tok.begin();
    return begin < _held && tok.end > _m.src + begin &&
           (reached.contains(span(_m, tok)) ||
            (reader(begin, mode, tests) == kNoToken && _atCut(begin) != 0));
  }

  // Whether a spelling can be written between the preceding text and the
  // suffix.
  [[nodiscard]] CURSIV_NOINLINE bool written(std::uint16_t terminal,
                                             const Mode& site, const Root& root,
                                             std::uint32_t tests,
                                             std::string_view replaced) {
    if (site.inside) return false;
    const auto fits = [&](std::string_view word, bool matcher, bool current) {
      if (current && site.replaced.terminal() >= t.terminalCount)
        return Fit::refused;
      Machine m(t, current ? _before.text() : splice(word), _builder.stream(),
                _stop);
      m.matchTies = _m.matchTies;
      m.levels.base = &_m.levels;
      const Fit before = keeps_before(m, word, site, root);
      if (before == Fit::refused) return Fit::refused;
      const char* begin = m.src + _cut;
      Token tok;
      const Fit read = judged(m, [&] {
        if (current) m.scanReach = site.scanReach;
        tok = current ? site.replaced : m.walk(begin, site.mode, 1, begin);
        return tok.terminal() == terminal ||
               (tok.terminal() < t.terminalCount &&
                takes(m, _stacks,
                      {root.node, 0, m.src + (root.at - _m.src), tok,
                       root.indented},
                      2 * _stacks.state(root.node) + 1, 1, terminal, &tok));
      });
      if (read != Fit::fits)
        return matcher || read == Fit::open ? Fit::opaque : Fit::refused;
      const auto length = static_cast<std::size_t>(tok.end - begin);
      if (current && length != word.size()) return Fit::refused;
      return std::min(before, holds(m, tests, length));
    };
    if (!replaced.empty() && fits(replaced, false, true) == Fit::fits)
      return true;
    // The terminal's own spellings, or short texts its lexer reads.
    const auto& own = _language.grammar.terminals[terminal].spellings;
    bool opaque = false;
    const auto tried = [&](std::string_view word, bool matcher) {
      const Fit fit = fits(word, matcher, false);
      opaque |= fit == Fit::opaque;
      return fit == Fit::fits || (fit == Fit::open && own.empty());
    };
    for (const std::string_view word : own) {
      std::uint16_t state = 1;
      for (const char& byte : word)
        state = t.transition(state, t.byteClass[byte_at(&byte)]);
      const auto end = ending(terminal, site.mode, state);
      if (tried(word, end && end->test == LexTest::match)) return true;
    }
    if (own.empty() && any_sample(terminal, site.mode, tried)) return true;
    if (!opaque) return false;
    Machine m(t, splice({}), _builder.stream(), _stop);
    m.matchTies = _m.matchTies;
    m.levels.base = &_m.levels;
    return holds(m, tests, 0) != Fit::refused;
  }

  // The trivia covering the last byte before the cut, when the whole gap is
  // trivia, or line ends that a bracket mutes.
  [[nodiscard]] TriviaSpan trivia_at(Machine& m, TextOffset from,
                                     std::uint16_t mode, Indented at) const {
    for (const char* p = m.src + from; p < m.src + _cut;) {
      if (at.muted() && is_line_end(*p)) {
        ++p;
        continue;
      }
      const Token tok = m.walk(p, mode, 1, p);
      if (tok.end <= p || tok.terminal() >= t.terminalCount ||
          t.terminalTrivia[tok.terminal()] == Trivia::none)
        break;
      if (tok.end >= m.src + _cut) return {tok.begin(), tok.end};
      p = tok.end;
    }
    return {};
  }

  // A text the lexer reads as a terminal, by a scanner with `matcher`; empty
  // where it reads none.
  struct Sample {
    std::string text;
    bool matcher = false;
  };

  // Whether `tried` takes a short text `mode` reads as `terminal`: one per
  // lexer state its first byte leads to.
  template <class Tried>
  bool any_sample(std::uint16_t terminal, std::uint16_t mode, Tried&& tried) {
    if (_bytes.empty()) _bytes = printable(t);
    std::vector<bool> begun(t.lexStates.size());
    for (const auto [c, byte] : _bytes) {
      const auto first = t.transition(1, c);
      if (!reachable(first, terminal) || begun[first]) continue;
      begun[first] = true;
      const auto [at, fresh] =
          _samples.try_emplace(std::tuple{terminal, mode, first});
      if (fresh) at->second = sample(terminal, mode, first, byte);
      const auto& [text, matcher] = at->second;
      if (!text.empty() && tried(text, matcher)) return true;
    }
    return false;
  }

  // How `mode` ends `terminal` in lexer state `state`, none where it does not.
  std::optional<LexResolution> ending(std::uint16_t terminal,
                                      std::uint16_t mode,
                                      std::uint16_t state) const {
    const auto solo = t.tied ? t.tied[terminal].solo : kNoToken;
    const auto accept = t.lexStates[state].accept;
    for (auto how = t.modes[solo == kNoToken ? mode : solo].win.at(0, accept);
         how != kWinNone;) {
      if (how == terminal) return LexResolution{};
      if (how < kWinNone) break;
      const LexResolution& end = t.resolutions[how & ~kWinResolved];
      if (end.token == terminal) return end;
      how = end.otherwise;
    }
    const auto row = t.endings(accept);
    if (row.empty() || row.front().term == row.back().term ||
        !std::ranges::binary_search(row, terminal, {}, &LexAccept::term))
      return {};
    return LexResolution{};
  }

  // Whether the text after the caret goes on from lexer state `state` to an end
  // of `terminal` in `mode`, itself after the caret.
  [[nodiscard]] bool ends_after(std::uint16_t terminal, std::uint16_t mode,
                                std::uint16_t state) const {
    for (std::size_t read = 0; reachable(state, terminal); ++read) {
      if (const auto end = ending(terminal, mode, state);
          end && end->back <= read)
        return true;
      if (read == _suffix.size()) break;
      state = t.transition(state, t.byteClass[byte_at(&_suffix[read])]);
    }
    return false;
  }

  // The shortest of these texts for lexer state `first`, which `byte` leads to;
  // where what follows decides whether it ends, the shortest that the text
  // after the caret ends.
  Sample sample(std::uint16_t terminal, std::uint16_t mode, std::uint16_t first,
                char byte) {
    struct Step {
      std::uint16_t state;
      char byte;
      std::uint32_t prior;
    };
    std::vector<Step> steps{{first, byte, 0}};
    std::vector<bool> met(t.lexStates.size());
    met[first] = true;
    const auto text = [&](std::uint32_t k) {
      std::string spelled(1, steps[k].byte);
      for (; k != 0; k = steps[k].prior)
        spelled.push_back(steps[steps[k].prior].byte);
      std::ranges::reverse(spelled);
      return spelled;
    };
    for (std::uint32_t k = 0; k != steps.size(); ++k) {
      if ((k & 63) == 0) throwIfCancelled(_stop);
      if (const auto end = ending(terminal, mode, steps[k].state);
          end && end->test != LexTest::eof) {
        if (end->back != 0) break;
        return {text(k), end->test == LexTest::match};
      }
      for (const auto [c, next] : _bytes) {
        const auto to = t.transition(steps[k].state, c);
        if (!reachable(to, terminal) || met[to]) continue;
        met[to] = true;
        steps.push_back({to, next, k});
      }
    }
    for (std::uint32_t k = 0; k != steps.size(); ++k) {
      if ((k & 63) == 0) throwIfCancelled(_stop);
      if (ends_after(terminal, mode, steps[k].state)) return {text(k)};
    }
    // A condition that reads far waits for what is still to be written.
    if (std::ranges::any_of(all_endings(t), [&](const LexAccept& a) {
          return a.term == terminal && a.guard == LexTest::ahead;
        }))
      return {text(0), true};
    return {};
  }

  [[nodiscard]] bool reachable(std::uint16_t state,
                               std::uint16_t terminal) const {
    return state != 0 && t.inSet(t.lexStates[state].reach, terminal);
  }

  // The classes and the most printable byte of each.
  static std::vector<std::pair<std::uint8_t, char>> printable(const Tables& t) {
    std::vector<std::pair<std::uint8_t, char>> bytes;
    for (unsigned b = 0; b < 256; ++b)
      bytes.emplace_back(t.byteClass[b], static_cast<char>(b));
    std::ranges::sort(bytes, {}, [&](const auto& entry) {
      const unsigned char b = entry.second;
      return std::tuple{entry.first, t.wordBytes[b] != 1, b < 0x21 || b > 0x7e,
                        b < 'a' || b > 'z', b};
    });
    const auto same =
        std::ranges::unique(bytes, {}, &std::pair<std::uint8_t, char>::first);
    bytes.erase(same.begin(), same.end());
    return bytes;
  }

  const Language& _language;
  const Tables& t;
  const CancellationToken& _stop;
  TextOffset _held;
  TextOffset _gap;
  TextOffset _cut;
  CutLexer& _atCut;
  Cst _before;
  CstBuilder _builder;
  Machine _m;
  TextOffset _began = 0;
  bool _edited = false;
  bool _capture = false;
  // The ways down of the step under way on the shared stacks, and per test it
  // left to the candidate, the ways noted before it and the tests from then on.
  Routes* _sharing = nullptr;
  std::vector<std::pair<std::size_t, std::uint32_t>> _turns;
  std::vector<PendingTest> _tests;
  // Per question and the chain it was asked after, its number.
  std::map<std::pair<Question, std::uint32_t>, std::uint32_t> _numberOf;
  std::uint32_t _chain = 0;
  std::string _spliced;
  std::size_t _wordAt = 0;
  std::string_view _suffix;
  Cactus _stacks;
  ValueIndex<Holder> _readers;
  // Per node, the one its stack is alike; and the first of each state on each
  // such node.
  std::unordered_map<std::uint32_t, std::uint32_t> _alike;
  std::map<std::pair<std::uint32_t, std::vector<std::uint32_t>>, std::uint32_t>
      _firstOf;
  std::vector<Root> _roots;
  // The byte written for each class, and per terminal, mode and first lexer
  // state the text tried.
  std::vector<std::pair<std::uint8_t, char>> _bytes;
  std::map<std::tuple<std::uint16_t, std::uint16_t, std::uint16_t>, Sample>
      _samples;
};

}  // namespace

void next_features(const Language& language, const Cst& cst, TextOffset at,
                   TextOffset resume, std::vector<NextFeature>& out,
                   const CancellationToken& cancelToken) {
  throwIfCancelled(cancelToken);
  const std::string_view text = cst.text();
  if (resume < at || resume > text.size()) return;
  std::uint32_t leaves = 0;
  const auto before = [&](NodeId id) {
    if ((++leaves & 1023) == 0) throwIfCancelled(cancelToken);
    return cst.leafBefore(id);
  };
  const Tables& t = language.tables;
  // In text a repair replaced, nothing completes a token left open at the
  // caret, as a string.
  NodeId around = cst.leafAfter(at);
  if (around != 0 && (around == cst.size() || cst[around].begin > at ||
                      !cst[around].isRecovered()))
    around = before(around);
  if (around < cst.size()) {
    CutLexer atCaret(t, text.substr(0, at), cancelToken);
    for (NodeId id = around;; id = before(id)) {
      const CstNode& leaf = cst[id];
      if (leaf.isRecovered() && leaf.begin < std::min(leaf.end, at))
        if (const auto state = atCaret(leaf.begin);
            t.lexBodies[state] != 0 &&
            std::ranges::any_of(
                std::set(t.modeFault.begin(), t.modeFault.end()),
                [&](auto mode) {
                  return atCaret.inside(t.modes[mode], state);
                }))
          return;
      if (id == 0 ||
          !(leaf.isRecovered() || leaf.isHidden() || leaf.begin == leaf.end))
        break;
    }
  }
  // Where the caret's line begins if blanks alone stand before the caret on it,
  // else zero. A token from a line above that also reads as itself up to this
  // line, as a newline, ends there: the line is typed after it.
  TextOffset line = at;
  while (line != 0 && indent_blank(text[line - 1]))
    if ((--line & 0xFFFF) == 0) throwIfCancelled(cancelToken);
  if (line != 0 && text[line - 1] != '\n' && text[line - 1] != '\r') line = 0;
  const auto above = [&](const CstNode& leaf) {
    if (leaf.begin >= line || leaf.isHidden()) return false;
    CutLexer atLine(t, text.substr(0, line), cancelToken);
    const auto accept = t.lexStates[atLine(leaf.begin)].accept;
    const auto read = [&](std::uint16_t token) {
      return token != kNoToken && t.terminalEntry[token] == leaf.element();
    };
    return std::ranges::any_of(t.modes, [&](const LexMode& mode) {
      auto word = mode.win.at(0, accept);
      for (; word > kWinNone;
           word = t.resolutions[word & ~kWinResolved].otherwise)
        if (read(t.resolutions[word & ~kWinResolved].token)) return true;
      return word != kWinNone && read(word);
    });
  };
  // A caret inside another token or a comment, or behind replaced text, stands
  // where that begins, and the text resumes past it.
  TextOffset cut = at;
  NodeId id = cst.leafAfter(at);
  const bool blank = id < cst.size() && cst[id].begin < at && above(cst[id]);
  if (!blank && id < cst.size() && cst[id].begin < at) {
    cut = cst[id].begin;
    resume = std::max(resume, cst[id].end);
    id = cst.leafAfter(cut);
  }
  // Walk back over contiguous replacements to the last written token.
  TextOffset held = blank ? line : cut, gap = blank ? cut : 0;
  bool retreat = true;
  while (!blank && id > 0) {
    id = before(id);
    const CstNode& leaf = cst[id];
    if (leaf.begin == leaf.end) continue;
    if (id && leaf.element() == kSkippedElement) {
      const CstNode& invented = cst[before(id)];
      if (invented.isRecovered() && invented.begin == leaf.begin &&
          invented.end == leaf.begin) {
        if (retreat && leaf.end == cut)
          held = cut = leaf.begin;
        else
          retreat = false;
        continue;
      }
    }
    retreat = false;
    if (leaf.end > cut || leaf.isHidden()) continue;
    gap = leaf.end;
    if (gap == cut) held = cut == at && above(leaf) ? line : leaf.begin;
    break;
  }
  // A guard on the last written token can read through trailing trivia.
  // Start earlier if a token or a split still depends on the caret.
  CutLexer atCut(t, text.substr(0, cut), cancelToken);
  const TextOffset word = gap ? cst[id].begin : held;
  TextOffset open = word;
  // Candidate starts and leaves both run backwards. Keep the first leaf ending
  // past each start.
  NodeId found = cst.size(), prior = id;
  if (prior < cst.size())
    atCut.reaching(open, [&](TextOffset place) {
      while (prior != kNoNode && cst[prior].end > place) {
        found = prior;
        prior = prior ? before(prior) : kNoNode;
      }
      if (found != cst.size() && cst[found].begin == place) open = place;
    });
  TextOffset from = open;
  constexpr TextOffset kAny = ~TextOffset{0};
  // The start of the last reading that stands and that nothing may follow, and
  // whether it is past an edit.
  std::optional<std::pair<TextOffset, bool>> stood;
  const auto told = [&](Stand& stand) {
    const std::pair start{stand.began(), stand.edited()};
    if (!stand.stands() || stood == start) return false;
    stood = start;
    stand.offer(resume, out);
    return !out.empty();
  };
  for (;;) {
    Stand stand(language, cst, from, open, held, gap, cut, false, atCut,
                cancelToken);
    if (stand.forked() < from) {
      from = from == open ? stand.forked() : stand.began();
      continue;
    }
    if (told(stand) || from == cut ||
        (stood && CstBuilder::stands(cst).empty()))
      return;
    break;
  }
  // The text before the caret as it is, else past the last edit it forced, else
  // past the last one at all; without the last word written where a reading of
  // it stands and nothing may follow.
  for (const auto& [last, forced] :
       {std::pair{held, TextOffset{0}}, std::pair{held, cut},
        std::pair{held, kAny}, std::pair{cut, cut}, std::pair{cut, kAny}}) {
    Stand plain(language, cst, stood ? std::min(last, word) : last, forced,
                held, gap, cut, true, atCut, cancelToken);
    // Every reading of a split the caret leaves open.
    if (plain.forked() < cut) {
      Stand stand(language, cst, plain.forked(), forced, held, gap, cut, false,
                  atCut, cancelToken);
      if (told(stand)) return;
    }
    if (told(plain) || CstBuilder::stands(cst).empty()) return;
  }
}

}  // namespace cursiv::engine
