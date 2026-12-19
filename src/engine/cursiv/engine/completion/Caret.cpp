#include "cursiv/engine/completion/Caret.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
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
#include "cursiv/engine/recovery/Repair.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/utils/Utf8.hpp"

namespace cursiv::engine {

namespace {

// DFA states at the cut, sharing the suffix of walks that meet at a block
// boundary.
class CutLexer {
 public:
  CutLexer(const Tables& tables, std::string_view prefix,
           const CancellationToken& stop)
      : t(tables), _prefix(prefix), _stop(stop) {}

  std::uint16_t operator()(TextOffset from, std::uint16_t state = 1) {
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

  // Visit token starts before `limit` that reach the cut, from last to first.
  template <class Visit>
  void reaching(TextOffset limit, Visit&& visit) {
    if (limit == 0) return;
    using States = std::vector<std::uint16_t>;
    const auto count = static_cast<std::uint32_t>(t.lexStates.size());
    std::map<States, std::uint32_t> ids;
    std::vector<const States*> sets;
    // Per set and byte class, one plus the predecessor set, zero until
    // computed.
    std::vector<std::uint32_t> before;
    std::vector<std::uint8_t> in(count);
    const auto id = [&](States states) {
      const auto [at, fresh] = ids.try_emplace(std::move(states), sets.size());
      if (fresh) {
        sets.push_back(&at->first);
        before.resize(before.size() + t.lexClassCount);
      }
      return at->second;
    };
    States states;
    for (std::uint32_t s = 1; s < count; ++s)
      states.push_back(static_cast<std::uint16_t>(s));
    std::uint32_t set = id(std::move(states));
    const char* const text = _prefix.data();
    std::size_t i = _prefix.size();
    // A byte back, the stop read every 64 KiB.
    const auto back = [&] {
      if ((--i & 0xFFFF) == 0) throwIfCancelled(_stop);
    };
    while (i != 0 && !sets[set]->empty()) {
      const std::size_t row = static_cast<std::size_t>(set) * t.lexClassCount;
      // A set that begins no token is left as it is by the bytes that lead to
      // it.
      if (sets[set]->front() != 1)
        while (i != 0 &&
               before[row + t.byteClass[byte_at(text + i - 1)]] == set + 1)
          back();
      if (i == 0) break;
      back();
      const unsigned cls = t.byteClass[byte_at(text + i)];
      if (before[row + cls] == 0) {
        for (const auto s : *sets[set]) in[s] = 1;
        States led;
        for (std::uint32_t s = 1; s < count; ++s)
          if (in[t.transition(s, cls)])
            led.push_back(static_cast<std::uint16_t>(s));
        for (const auto s : *sets[set]) in[s] = 0;
        before[row + cls] = id(std::move(led)) + 1;
      }
      set = before[row + cls] - 1;
      if (i < limit && !sets[set]->empty() && sets[set]->front() == 1)
        visit(static_cast<TextOffset>(i));
    }
  }

 private:
  const Tables& t;
  std::string_view _prefix;
  const CancellationToken& _stop;
  std::unordered_map<std::uint64_t, std::uint16_t> _ends;
  std::vector<std::uint64_t> _path;
};

// The text before a caret read as far as it goes: the stacks left where the
// caret stands, and what may be written there.
class Stand : private Machine::CaretTests {
 public:
  // The text of `cst` up to `cut`: read by the states up to `from`, then by
  // every reading at once. The token that touches the caret begins at
  // `held`, `cut` for none; with `loose` that token is one the text before
  // it does not read. From `gap` on, only trivia stand before the caret: a
  // reading refused there is not repaired.
  Stand(const Language& language, const Cst& cst, TextOffset from,
        TextOffset held, TextOffset gap, TextOffset cut, bool loose,
        CutLexer& atCut, const CancellationToken& cancelToken)
      : _language(language),
        t(language.tables),
        _stop(cancelToken),
        _held(held),
        _gap(gap),
        _cut(cut),
        _loose(loose),
        _atCut(atCut),
        _before(cst.text()),
        _builder(_before),
        _m(t, _before.text().substr(0, from), _builder.stream(), cancelToken,
           this) {
    const std::string_view read = _before.text();
    reserve_for(_builder.stream(), from);
    // The end of the text read stands for a token no state acts on, so the
    // stack is left as the tokens made it.
    Machine& m = _m;
    m.read_to(m.end, t.terminalCount);
    const Exit exit = run(m);
    // Truncation can change the last token's guard even before the caret.
    // Resume at the earlier boundary when its reading differs from the tree.
    if (!loose && exit == Exit::refused && m.endReads &&
        m.tok.terminal() == t.terminalCount) {
      m.forked = std::min(m.forked, m.tok.begin(m));
      if (from && _before.size() && m.forked == from) {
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
    if ((!loose && m.forked < from) || exit != Exit::refused) return;
    if (m.tok.begin(m) < from && m.tok.begin(m) >= gap) return;
    if (m.tok.begin(m) < from) repair(m, _builder, read.data() + read.size());
    if (m.tok.begin(m) < from) return;
    _capture = true;
    _stacks.clear(std::span<const Frame>(m.frames, m.top));
    const auto top = static_cast<std::uint32_t>(m.top - m.frames) - 1;
    // The readings go on past the text a repair deleted, not yet written.
    const char* past = m.at;
    for (const Machine::Hidden& h : m.pending)
      if (h.entry == kSkippedElement) past = std::max(past, m.src + h.end);
    if (from == cut) {
      _roots.push_back({top, past, kNoStack, m.indented});
      return;
    }
    // From there on every reading is kept: each action of a split, to the
    // caret. The token that touches the caret is told with the mode of the
    // state that read it.
    m.read_to(m.src + cut, m.ended);
    // A terminal can end here after looking further ahead. Walk the known
    // bytes up to the caret, then all distinct successors up to the largest
    // lookahead in the lexer. A matcher may have taken over earlier.
    const auto last =
        std::ranges::max(t.lexStates, {}, &LexState::accept).accept;
    unsigned back = 0;
    for (const auto& a : std::span(t.lexEnds, t.lexEndAt[last + 1]))
      back = std::max<unsigned>(back, a.back);
    std::vector<std::uint64_t> words(t.followWords);
    std::vector<std::uint16_t> states, further;
    std::vector<std::uint8_t> in(t.lexStates.size());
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
        if (p >= m.mark) m.watch(p);
        if (t.match && t.lexStates[state].accept)
          for (const auto& a : t.endings(t.lexStates[state].accept))
            if (a.guard == LexTest::match) mark(a.term);
        state = t.transition(state, t.byteClass[byte_at(p)]);
      }
      states.assign(1, state);
      for (unsigned n = 0; n <= back && !states.empty(); ++n) {
        further.clear();
        for (const auto s : states) {
          for (const auto& a : t.endings(t.lexStates[s].accept))
            if (a.back == n) mark(a.term);
          if (n == back) continue;
          if (n < static_cast<TextOffset>(m.end - end)) {
            if (auto to = t.transition(s, t.byteClass[byte_at(end + n)]))
              further.push_back(to);
          } else {
            const auto* list = t.lexLeads + t.lexLeadAt[s];
            for (const auto to : std::span(list + 1, *list))
              if (!std::exchange(in[to], 1)) further.push_back(to);
          }
        }
        for (const auto to : further) in[to] = 0;
        states.swap(further);
      }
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
    std::map<std::tuple<std::uint32_t, TextOffset, std::uint32_t, std::uint32_t,
                        std::uint16_t, TextOffset, std::uint32_t>,
             std::uint32_t>
        readers;
    // The spans of the tokens whose reading read the caret.
    std::unordered_set<std::uint64_t> reached;
    // Per node a shift made, the tokens held by the reading that made it.
    std::unordered_map<std::uint32_t, std::uint32_t> shiftedBy;
    const auto context = [](const Root& r) {
      return std::uint64_t{r.held} << 32 | r.tests;
    };
    const char* here = past;
    std::uint64_t round = 0;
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
    // A repaired leaf can span several tokens of the reading.
    const auto lastLeaf = cst.leafAfter(held);
    const bool repaired = lastLeaf < cst.size() && cst[lastLeaf].isRecovered();
    // A speculative token is held once at its reader, before any split or
    // reduction.
    const auto holds_after = [&](const Live& o, Token taken,
                                 std::uint32_t node) {
      if (taken.head & kReplaced) return o.context.held;
      const auto begin = taken.begin(m);
      const auto mode =
          t.readMode(_stacks.state(node), o.reading.indented.muted());
      const bool touches =
          taken.end == m.end &&
          (begin == held || (repaired && begin > held && begin < cut));
      if (!touches && !reads_on(taken, reached, mode, chain))
        return o.context.held;
      const auto from = static_cast<TextOffset>(o.reading.at - m.src);
      const auto end = static_cast<TextOffset>(taken.end - m.src);
      const auto indent = o.reading.indented;
      const auto [at, added] = readers.try_emplace(
          std::tuple{node, from, indent.level, indent.bracket, taken.terminal(),
                     end, o.context.held},
          _readers.size());
      if (added)
        _readers.push_back(
            {node, from, indent, taken.terminal(), begin, end, o.context.held});
      return at->second;
    };
    while (!later.empty()) {
      auto next = later.extract(later.begin());
      here = next.key().first;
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
        const std::uint16_t mode =
            t.readMode(state, o.reading.indented.muted());
        chain = o.context.tests;
        Explorer x(m, _stacks, o.reading, {.routes = &routes});
        x.invented = o.invented;
        const auto reads = m.endReads;
        const auto first = _stacks.size();
        _sharing = &routes;
        const Exit exit = step_down(x, o.again);
        _sharing = nullptr;
        // The first state that reads after unconditional reductions owns the
        // token.
        auto node = o.reading.node;
        if (mode == kNoToken) {
          node = x.taken.end ? _stacks.parent(x.node) : x.node;
          if (!o.reading.tok.end) {
            for (auto k = first; k < _stacks.size(); ++k) {
              const auto next = _stacks.base() + static_cast<std::uint32_t>(k);
              if (t.readMode(_stacks.state(next), o.reading.indented.muted()) ==
                  kNoToken)
                continue;
              node = next;
              break;
            }
          }
        }
        // Met before its shift, it reads on alone on probes, its tests left as
        // they were, to the token it acts on or shifts.
        Token taken = x.taken;
        if (exit == Exit::joined && taken.end == nullptr &&
            o.again.step == nullptr) {
          const std::size_t tests = _tests.size();
          const std::uint32_t kept = chain;
          _stacks.pinned(false);
          Explorer probe(m, _stacks, o.reading, {.keepShift = false});
          if (probe.step() == Exit::shifted)
            taken = probe.taken;
          else if (x.tok.end == nullptr)
            x.tok = probe.tok;
          _tests.erase(_tests.begin() + static_cast<std::ptrdiff_t>(tests),
                       _tests.end());
          chain = kept;
        }
        Token seen = taken.end != nullptr ? taken : x.tok;
        // A step with no token in hand reads the one it acts on.
        if (o.reading.tok.end == nullptr && seen.end != nullptr &&
            m.endReads != reads)
          reached.insert(span(m, seen));
        // Met where its token's shift made a node another reading went on
        // from, it takes its step again alone if it holds other tokens; met
        // before, if it holds the token it shifts.
        if (exit == Exit::joined && taken.end != nullptr && !o.alone &&
            _turns.empty()) {
          auto maker = shiftedBy.find(x.node);
          if (maker == shiftedBy.end())
            maker = shiftedBy.find(_stacks.first_of(x.node));
          if (x.taken.end != nullptr
                  ? maker == shiftedBy.end() ||
                        maker->second != holds_after(o, taken, node)
                  : mode != kNoToken &&
                        holds_after(o, taken, node) != o.context.held) {
            routes.entries.clear();
            o.alone = true;
            open.push_back(o);
            continue;
          }
        }
        // The ways down it parted into, each in the context it parted in.
        for (std::size_t k = 0, turn = 0; k < routes.entries.size(); ++k) {
          for (; turn < _turns.size() && _turns[turn].first <= k; ++turn) {
          }
          Root parted = o.context;
          if (turn != 0) parted.tests = _turns[turn - 1].second;
          const Routes::Entry& way = routes.entries[k];
          ways.push_back({way.reading, way.invented, way.again, parted});
        }
        routes.entries.clear();
        const bool turned = !_turns.empty();
        _turns.clear();
        const Root before = o.context;
        o.context.tests = chain;
        if (exit == Exit::split) {
          if (splits.emplace(x.site(x.arms), context(o.context), routes.tail)
                  .second) {
            const Followed arms =
                followed(m, _stacks, x, x.arms, x.armCount, x.rereads);
            Reading r = x.reading();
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
                                    _readers[o.context.held].begin >= held))) {
          // A guard may need the candidate to finish reading the gap.
          const auto at = x.tok.begin(m);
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
        const auto lexer = t.readMode(initial, o.reading.indented.muted());
        const bool reading =
            lexer != kNoToken && !o.again.step && o.reading.resume == 2 * state;
        if (reading && seen.begin(m) == cut && o.reading.at < m.end &&
            m.endReads != reads) {
          const auto prior = m.endReads;
          seen = m.walk(o.reading.at, lexer, 1, o.reading.at);
          if (m.endReads != prior) reached.insert(span(m, seen));
        }
        const auto begin = seen.begin(m);
        if (reading && seen.terminal() != t.indentTerminal &&
            seen.terminal() != t.dedentTerminal &&
            o.reading.at <= m.src + begin && begin < cut &&
            seen.end != nullptr &&
            (begin == held || reads_on(seen, reached, lexer, chain))) {
          auto end = m.end;
          if (begin < held) {
            const auto leaf = cst.leafAfter(begin);
            end = seen.end;
            if (begin < gap && leaf < cst.size() && cst[leaf].begin == begin)
              end = m.src + (cst[leaf].isRecovered() ? gap : cst[leaf].end);
            end = std::min(end, m.src + held);
            reached.insert(span(m, token(begin, end, 0)));
          }
          const auto reach = possible(begin, end);
          const auto follow = t.setOf(t.followOf[initial]);
          o.context = before;
          // The other terminals, the highest first.
          for (std::uint32_t w = t.followWords; w-- != 0;)
            for (auto bits = reach[w] & follow[w]; bits;) {
              const auto bit = static_cast<unsigned>(std::bit_width(bits) - 1);
              bits &= ~(std::uint64_t{1} << bit);
              const auto term = static_cast<std::uint16_t>(64 * w + bit);
              if (term == seen.terminal() && seen.end == end) continue;
              Reading other = o.reading;
              other.node = node;
              other.resume = 2 * initial + 1;
              other.tok = token(begin, end, term);
              Root pending = before;
              pending.held = holds_after(o, other.tok, node);
              other.tok.head |= kReplaced | kTold;
              made.push_back({other, o.invented, {}, pending});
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
  [[nodiscard]] bool stands() const { return !_roots.empty(); }

  // Adds to `out` each terminal a reading shifts at the caret, the text
  // resuming at `resume` of `text`: with the member it is read for, and only
  // where the lexer still reads it and what stands before it once it is
  // written.
  void offer(std::string_view text, TextOffset resume,
             std::vector<NextFeature>& out) {
    Machine& m = _m;
    const AstTables& ast = _language.ast;
    const auto replaced = text.substr(_cut, resume - _cut);
    _suffix = text.substr(resume);
    CutLexer suffix(t, _suffix, _stop);
    std::unordered_map<std::uint16_t, Mode> modes;
    std::vector<std::uint64_t> candidates(t.followWords);
    for (const Root& root : _roots) {
      const auto state = _stacks.state(root.node);
      const auto reader = t.readMode(state, root.indented.muted());
      auto [it, added] = modes.try_emplace(reader, reader);
      if (added && reader != kNoToken && (!replaced.empty() || _gap < _cut)) {
        Mode& mode = it->second;
        Machine source(t, text, _builder.stream(), _stop);
        source.ended = t.terminalCount;
        if (!replaced.empty()) {
          const auto begin = source.src + _cut;
          const auto tok = source.walk(begin, mode.mode, 1, begin);
          mode.replaced = {tok.terminal(),
                           static_cast<std::size_t>(tok.end - begin)};
        }
        if (_gap < _cut) {
          mode.trivia = trivia_at(source, _gap, _cut, mode.mode);
          const auto* cut = text.data() + _cut;
          if (mode.trivia.end && mode.trivia.end > cut) {
            const auto width = t.word_width(cut, text.data() + text.size());
            source.read_to(source.src + _cut + width, t.terminalCount);
            mode.inside =
                trivia_at(source, mode.trivia.begin, _cut, mode.mode).end !=
                cut;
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
    for (const NextFeature& f : out) offered.insert(key(f));
    for (std::uint32_t w = 0; w < t.followWords; ++w) {
      auto bits = candidates[w];
      if (w == 0) bits &= ~std::uint64_t{1};
      for (; bits != 0; bits &= bits - 1) {
        const auto terminal =
            static_cast<std::uint16_t>(64 * w + std::countr_zero(bits));
        // Indentation is made by the parse, never written.
        if (t.terminalTrivia[terminal] != Trivia::none ||
            terminal == t.indentTerminal || terminal == t.dedentTerminal)
          continue;
        throwIfCancelled(_stop);
        // The text ends at the caret in the token tried: a state that reads
        // the text again there reads it.
        m.read_to(m.end, terminal);
        const Token pinned = token(_cut, m.src + _cut, terminal);
        Explorer::Closure closure{&chain};
        for (const Root& root : _roots) {
          // A terminal the root's state has no action for is refused there.
          const std::uint32_t state = _stacks.state(root.node);
          if (!t.inSet(t.followOf[state], terminal)) continue;
          const Mode& mode = modes.at(t.readMode(state, root.indented.muted()));
          fits.clear();
          const auto fits_text = [&](std::uint32_t tests) {
            const auto [fit, fresh] = fits.try_emplace(tests);
            if (fresh)
              fit->second =
                  written(terminal, mode, root, tests, replaced, suffix);
            return fit->second;
          };
          // Validate a spelling only for a shift that can add a distinct
          // feature.
          const auto keep = [&](const NextFeature& f) {
            const auto item = key(f);
            if (offered.contains(item)) return;
            if (!fits_text(root.tests))
              open.clear();
            else if (chain == root.tests || fits_text(chain)) {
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
            chain = tests;
            open.pop_back();
            Explorer x(
                m, _stacks, r,
                {.routes = &routes, .closure = &closure, .keepShift = false});
            x.fresh = fresh;
            const Exit exit = step_down(x, way);
            for (const Routes::Entry& other : routes.entries)
              open.push_back({other.reading, {tests, fresh, other.again}});
            routes.entries.clear();
            if (exit == Exit::split) {
              if (paths.first(x, std::uint64_t{chain} << 32 | x.fresh)) {
                // The arms go on with the tests before `takes` probes them.
                const Continuation arms{chain, x.fresh, {.pin = routes.tail}};
                paths.branch(
                    x, followed(m, _stacks, x, x.arms, x.armCount, x.rereads),
                    arms);
              }
              continue;
            }
            if (exit != Exit::shifted || x.taken.terminal() != terminal)
              continue;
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
            // `write` told at `node`, `above` frames under the token: its node
            // begins with the token where a state its rule begins in is
            // reached through frames this reading made of no text and
            // repetitions.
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
  }

 private:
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
    const char* first = std::min(p, gap);
    if (chain) first = std::min(first, _tests[chain - 1].first);
    _tests.push_back({predicate, p, gap, tok, indent, chain, first});
    chain = static_cast<std::uint32_t>(_tests.size());
    // A reading on the shared stacks goes on in a context of its own: it
    // meets no node made before.
    if (_sharing != nullptr) {
      _turns.emplace_back(_sharing->entries.size(), chain);
      _stacks.round();
    }
    return true;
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

  // How a spelling fares, from worst to best: refused, undecided, refused by
  // the tests at the caret or the text before, left open by a scanner that
  // one of them ran past the caret, or read.
  enum class Fit : std::uint8_t { refused, opaque, elected, open, fits };

  // One check of a spelling: passed, refused, or open where a scanner it ran
  // read past the caret.
  template <class Check>
  Fit judged(Machine& m, Check&& check) {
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
      if (tok.begin(m) == _cut && tok.end == m.src + _cut) tok.end += length;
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
    struct Read {
      std::uint16_t terminal = kNoToken;
      std::size_t length = 0;
    } replaced;
    TriviaSpan trivia;
    bool inside = false;
  };

  // A token whose reading went on to the caret, from `begin` to `end`: the
  // stack and indentation that read it, and the one held before it.
  struct Holder {
    std::uint32_t node;
    TextOffset from;
    Indented indented;
    std::uint16_t terminal;
    TextOffset begin, end;
    std::uint32_t prior;
  };

  // Re-read a held token in the edited text, from the stack and indentation
  // that read it before the edit.
  [[nodiscard]] bool keeps_held(Machine& m, const Holder& held) {
    const std::uint32_t state = _stacks.state(held.node);
    const std::uint16_t mode = t.readMode(state, held.indented.muted());
    const bool indent =
        held.terminal == t.indentTerminal || held.terminal == t.dedentTerminal;
    if (indent) {
      Indented level = held.indented;
      const Token token = m.indentation(m.src + held.from, level);
      return token.end == m.src + held.end && token.terminal() == held.terminal;
    }
    const char* const start = m.src + held.begin;
    Token tok = m.walk(start, mode, 1, start);
    if (!t.retries[state]) {
      if (tok.end != m.src + held.end || tok.terminal() == t.terminalCount)
        return false;
      if (tok.terminal() == held.terminal) return true;
    }
    return takes(m, _stacks,
                 {held.node, 0, m.src + held.from, tok, held.indented},
                 2 * state + 1, 1, held.terminal, &tok) &&
           tok.end == m.src + held.end;
  }

  // The candidate's opening must leave the tokens read on to it, and the token
  // or trivia to its left, intact.
  Fit keeps_before(Machine& m, std::string_view word, const Mode& site,
                   const Root& root) {
    unsigned checked = 0;
    Fit kept = Fit::fits;
    for (auto k = root.held; k != kNoStack && kept != Fit::refused;
         k = _readers[k].prior) {
      if ((checked++ & 1023) == 0) throwIfCancelled(_stop);
      kept =
          std::min(kept, judged(m, [&] { return keeps_held(m, _readers[k]); }));
    }
    if (kept == Fit::refused) return kept;
    return std::min(
        kept, judged(m, [&] {
          if (site.trivia.end || root.pendingGap) {
            const auto from = root.pendingGap ? _gap : site.trivia.begin;
            return (!root.pendingGap &&
                    site.trivia.end != _before.text().data() + _cut &&
                    !t.word_width(word.data(), word.data() + word.size())) ||
                   trivia_at(m, from, _cut, site.mode).end == m.src + _cut;
          }
          const char* start = m.src + _held;
          return !_loose || _held == _cut ||
                 m.walk(start, t.modeFault[site.mode], 1, start).end <=
                     m.src + _cut;
        }));
  }

  // A pending test can read the token in any mode.
  std::uint16_t reader(TextOffset begin, std::uint16_t mode,
                       std::uint32_t tests) const {
    return tests && _tests[tests - 1].first <= _m.src + begin ? kNoToken : mode;
  }

  // Where a token begins and ends, as one key.
  static std::uint64_t span(Machine& m, Token tok) {
    return std::uint64_t{tok.begin(m)} << 32 |
           static_cast<TextOffset>(tok.end - m.src);
  }

  // Whether a token before the one touching the caret is read by a lexer that
  // goes on to the caret: reading it read the caret, its span then `reached`,
  // or it is read for every terminal and the automaton from it reaches the
  // caret.
  bool reads_on(Token tok, const std::unordered_set<std::uint64_t>& reached,
                std::uint16_t mode, std::uint32_t tests) {
    const TextOffset begin = tok.begin(_m);
    return begin < _held && tok.end > _m.src + begin &&
           (reached.contains(span(_m, tok)) ||
            (reader(begin, mode, tests) == kNoToken && _atCut(begin) != 0));
  }

  // Shared byte prefixes retain one validation result per spelling and policy.
  class Spellings {
   public:
    explicit Spellings(const CancellationToken& stop) : _stop(stop) {}

    std::size_t add(std::size_t prior, char byte) {
      const auto [at, fresh] =
          _known.try_emplace(std::pair{prior, byte}, _words.size());
      if (fresh) _words.push_back({prior, _words[prior].length + 1, byte, {}});
      return at->second;
    }

    std::size_t before(std::size_t word, std::size_t back) const {
      if (_words[word].length <= back) return 0;
      while (back--) word = _words[word].prior;
      return word;
    }

    // A byte completing the first character may decide a guard to the left.
    std::string_view opening(std::size_t word, char last,
                             std::array<char, 4>& bytes) const {
      const auto n = _words[word].length;
      if (n >= bytes.size()) return {};
      bytes[n] = last;
      for (auto k = n; k; word = _words[word].prior)
        bytes[--k] = _words[word].byte;
      if (utf8Width(bytes[0]) != n + 1) return {};
      return {bytes.data(), n + 1};
    }

    template <class Fits>
    Fit test(std::size_t word, bool matcher, Fits&& fits) {
      auto& known = _words[word].fits[matcher];
      if (!known) {
        const auto length = _words[word].length;
        _text.resize(length);
        _path.resize(length);
        for (auto n = length; n && _path[n - 1] != word; --n) {
          if ((n & 1023) == 0) throwIfCancelled(_stop);
          _path[n - 1] = word;
          _text[n - 1] = _words[word].byte;
          word = _words[word].prior;
        }
        known = fits(_text, matcher);
      }
      return *known;
    }

   private:
    struct Word {
      std::size_t prior, length;
      char byte;
      std::array<std::optional<Fit>, 2> fits;
    };
    const CancellationToken& _stop;
    std::vector<Word> _words{Word{}};
    std::string _text;
    std::vector<std::size_t> _path;
    std::map<std::pair<std::size_t, char>, std::size_t> _known;
  };

  // Whether a spelling can be written between the preceding text and the
  // suffix.
  [[nodiscard]] CURSIV_NOINLINE bool written(std::uint16_t terminal,
                                             const Mode& site, const Root& root,
                                             std::uint32_t tests,
                                             std::string_view replaced,
                                             CutLexer& suffix) {
    const auto mode = site.mode;
    if (site.inside) return false;
    bool retry = false;
    const auto fits = [&](std::string_view word, bool matcher = false,
                          bool current = false) {
      if (current && site.replaced.terminal >= t.terminalCount)
        return Fit::refused;
      Machine m(t, current ? _before.text() : splice(word), _builder.stream(),
                _stop);
      m.matchTies = _m.matchTies;
      m.levels.base = &_m.levels;
      const auto kept = [&] {
        const Fit result = keeps_before(m, word, site, root);
        retry |= result == Fit::refused;
        return result;
      };
      const Fit before = matcher ? kept() : Fit::fits;
      if (before == Fit::refused) return Fit::refused;
      const char* begin = m.src + _cut;
      Token tok;
      const Fit read = judged(m, [&] {
        tok = current && site.replaced.terminal == terminal
                  ? token(_cut, begin + site.replaced.length, terminal)
                  : m.walk(begin, mode, 1, begin);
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
      if (current && length != word.size()) return Fit::elected;
      Fit fit = std::min(before, holds(m, tests, length));
      if (fit != Fit::refused && !matcher) fit = std::min(fit, kept());
      return fit == Fit::refused ? Fit::elected : fit;
    };
    if (!replaced.empty() && fits(replaced, false, true) == Fit::fits)
      return true;
    // The terminal's own spellings first, then any text its lexer reads.
    if (std::ranges::any_of(
            _language.grammar.terminals[terminal].spellings,
            [&](std::string_view word) { return fits(word) == Fit::fits; }))
      return true;
    Spellings spelled(_stop);
    std::vector<std::uint32_t> room;
    bool opaque = false, elected = false;
    for (bool again : {false, true}) {
      if (spelling(terminal, site, root, again, spelled, suffix, room, opaque,
                   elected, fits))
        return true;
      if (!retry) break;
    }
    if (!opaque || elected) return false;
    Machine m(t, splice({}), _builder.stream(), _stop);
    m.matchTies = _m.matchTies;
    m.levels.base = &_m.levels;
    return holds(m, tests, 0) != Fit::refused;
  }

  // The trivia covering the last byte before the cut, when the whole gap is
  // trivia.
  [[nodiscard]] TriviaSpan trivia_at(Machine& m, TextOffset from,
                                     TextOffset cut, std::uint16_t mode) {
    for (const char* p = m.src + from; p < m.src + cut;) {
      const Token tok = m.walk(p, mode, 1, p);
      if (tok.end <= p || tok.terminal() >= t.terminalCount ||
          t.terminalTrivia[tok.terminal()] == Trivia::none)
        break;
      if (tok.end >= m.src + cut) return {tok.begin(m), tok.end};
      p = tok.end;
    }
    return {};
  }

  // Try DFA spellings against the lexer and the predicates pending at the
  // caret.
  template <class Fits>
  bool spelling(std::uint16_t terminal, const Mode& site, const Root& root,
                bool retry, Spellings& spelled, CutLexer& suffix,
                std::vector<std::uint32_t>& room, bool& opaque, bool& elected,
                Fits&& fits) {
    const auto mode = site.mode;
    if (_samples.empty()) _samples = samples(t);
    const auto solo = t.tied ? t.tied[terminal].solo : kNoToken;
    const LexBlocks win = t.modes[solo == kNoToken ? mode : solo].win;
    struct End {
      std::uint16_t terminal = kNoToken;
      std::uint8_t back = 0;
      LexTest test = LexTest::none;
      std::uint16_t accept = 0;
    };
    const auto ending = [&](std::uint16_t state, bool eof) {
      const auto accept = t.lexStates[state].accept;
      auto how = win.at(0, accept);
      if (how > kWinNone &&
          t.resolutions[how & ~kWinResolved].test == LexTest::match)
        how = t.modes[mode].win.at(0, accept);
      End out;
      if (how != kWinNone) out.accept = accept;
      for (; how != kWinNone;) {
        if (how < kWinNone) {
          out.terminal = eof ? kNoToken : how;
          out.back = 0;
          out.test = LexTest::none;
          return out;
        }
        const auto& r = t.resolutions[how & ~kWinResolved];
        out.back = r.back;
        out.test = r.test;
        if (r.token == terminal &&
            (!eof || (r.test == LexTest::eof && r.back <= _suffix.size()))) {
          out.terminal = terminal;
          return out;
        }
        how = r.otherwise;
      }
      return out;
    };
    const auto reachable = [&](std::uint16_t state) {
      return t.inSet(t.lexStates[state].reach, terminal);
    };
    const auto tried = [&](std::size_t word, bool matcher) {
      const auto result = spelled.test(word, matcher, fits);
      opaque |= result == Fit::opaque;
      elected |= result == Fit::elected;
      return result == Fit::fits ||
             (result == Fit::open &&
              _language.grammar.terminals[terminal].spellings.empty());
    };
    // A longer plain match rules out the adjacent token if no other mode can
    // read it, or if the same terminal extends within a single section.
    const TextOffset from = site.trivia.end ? site.trivia.begin
                            : _loose || _held == _cut
                                ? _held
                                : _readers[root.held].begin;
    std::uint16_t left = 0, leftMode = mode, adjacent = kNoToken;
    bool alone = false;
    if (from < _cut) {
      left = _atCut(from);
      if (!site.trivia.end && _loose) {
        leftMode = t.modeFault[mode];
        alone = true;
      } else if (!site.trivia.end) {
        const Holder& held = _readers[root.held];
        leftMode = t.readMode(_stacks.state(held.node), held.indented.muted());
        if (!t.sections) adjacent = held.terminal;
        alone = !t.retries[_stacks.state(held.node)] &&
                held.terminal != t.indentTerminal &&
                held.terminal != t.dedentTerminal;
      }
      if (leftMode == kNoToken) left = 0;
    }
    // Keep every distinct reading begun at a held token before the adjacent
    // one: its reader, the last end its reader takes, and its DFA state.
    using States = std::vector<std::uint64_t>;
    std::map<States, std::uint32_t> groups;
    std::vector<const States*> saved;
    const auto group = [&](const States& states) -> std::uint64_t {
      if (states.empty()) return 0;
      const auto [it, fresh] = groups.try_emplace(states, saved.size() + 1);
      if (fresh) saved.push_back(&it->first);
      return std::uint64_t{it->second} << 32;
    };
    States sides;
    for (auto k = root.held; k != kNoStack; k = _readers[k].prior)
      if (const Holder& h = _readers[k]; h.begin < _held) {
        const auto mode = t.readMode(_stacks.state(h.node), h.indented.muted());
        sides.push_back(std::uint64_t{reader(h.begin, mode, root.tests)} << 32 |
                        _atCut(h.begin));
      }
    std::ranges::sort(sides);
    sides.erase(std::unique(sides.begin(), sides.end()), sides.end());
    const auto opening = group(sides) | left;
    std::unordered_map<std::uint64_t, std::uint64_t> advanced;
    bool needsEnd = false;
    for (const auto& entry : _queue) _reached[entry.state] = 0;
    if (_reached.size() < 2) _reached.resize(2);
    // The empty seed is not a spelling; keep its first nonempty return.
    _reached[1] = 0;
    _queue.assign(1, {0, opening, 1});
    std::set<std::pair<std::uint16_t, std::uint64_t>> other;
    for (std::size_t next = 0; next < _queue.size(); ++next) {
      if ((next & 63) == 0) throwIfCancelled(_stop);
      const auto s = _queue[next].state;
      const auto context = _queue[next].context;
      const auto end = ending(s, false);
      const bool ends = end.terminal == terminal;
      const bool eof = ends && end.test == LexTest::eof && !_suffix.empty();
      const bool firstEnd = !needsEnd;
      needsEnd |= eof;
      const bool matcher = ends && end.test == LexTest::match;
      if (s == 1 && matcher) opaque = true;
      const auto tied = [&] {
        if (!end.accept) return false;
        const auto row = t.endings(end.accept);
        return row.front().term != row.back().term &&
               std::ranges::binary_search(row, terminal, {}, &LexAccept::term);
      };
      if (s != 1 && (ends || tied()) && (!eof || firstEnd))
        if (const auto word = spelled.before(_queue[next].word, end.back);
            word && tried(word, matcher))
          return true;
      // Only through the states past which the terminal can still end.
      for (unsigned c = 0; c < t.lexClassCount; ++c) {
        const std::uint16_t to = t.transition(s, c);
        if (to == 0 || _samples[c].empty() || !reachable(to)) continue;
        auto after = context;
        if (const auto side = static_cast<std::uint16_t>(context)) {
          const auto state = t.transition(side, c);
          const auto accept =
              t.modes[leftMode].win.at(0, t.lexStates[state].accept);
          if (accept < kWinNone && (alone || accept == adjacent)) continue;
          const auto last = accept == kWinNone ? context & 0xFFFF0000u
                                               : std::uint64_t{accept} << 16;
          after = (context & ~std::uint64_t{0xFFFFFFFF}) | last | state;
        }
        if (const auto prior = context >> 32) {
          const auto [at, fresh] = advanced.try_emplace(prior << 8 | c);
          if (fresh) {
            sides.clear();
            unsigned checked = 0;
            // A reading that its reader takes no further and that took no end
            // changes nothing.
            for (const auto word : *saved[prior - 1]) {
              if ((checked++ & 1023) == 0) throwIfCancelled(_stop);
              const auto by = static_cast<std::uint16_t>(word >> 32);
              auto state = t.transition(static_cast<std::uint16_t>(word), c);
              const auto accept = t.lexStates[state].accept;
              const bool ends = by == kNoToken
                                    ? accept != 0
                                    : t.modes[by].win.at(0, accept) != kWinNone;
              const std::uint64_t last =
                  ends ? std::uint64_t{accept} << 16 : word & 0xFFFF0000u;
              if (by != kNoToken && !ends &&
                  !lex_continues(t.modes[by].onward, state))
                state = 0;
              if (state || last)
                sides.push_back((word & ~std::uint64_t{0xFFFFFFFF}) | last |
                                state);
            }
            std::ranges::sort(sides);
            sides.erase(std::unique(sides.begin(), sides.end()), sides.end());
            at->second = group(sides);
          }
          after = at->second | static_cast<std::uint32_t>(after);
        }
        if (to >= _reached.size()) _reached.resize(to + 1);
        const auto first = _reached[to];
        if (first && (_queue[first - 1].context == after ||
                      !other.emplace(to, after).second))
          continue;
        const auto& sample = _samples[c];
        char b = sample.front();
        if (retry) {
          std::array<char, 4> bytes;
          if (auto prefix = spelled.opening(_queue[next].word, b, bytes);
              !prefix.empty()) {
            const auto possible = std::ranges::find_if(sample, [&](char last) {
              bytes[prefix.size() - 1] = last;
              Machine m(t, splice(prefix), _builder.stream(), _stop);
              m.levels.base = &_m.levels;
              return keeps_before(m, prefix, site, root) != Fit::refused;
            });
            if (possible == sample.end()) continue;
            b = *possible;
          }
        }
        if (!first) _reached[to] = _queue.size() + 1;
        const auto word = spelled.add(_queue[next].word, b);
        _queue.push_back({word, after, to});
      }
    }
    if (!needsEnd) return false;
    // A finite path must leave room for the retained suffix. Cycles have no
    // length bound; each DFA state and successor list is visited once.
    if (room.empty()) {
      constexpr std::uint32_t active = ~std::uint32_t{0},
                              unbounded = active - 1;
      struct Bound {
        std::uint16_t state;
        std::uint32_t next = 0, length = 0;
      };
      room.resize(t.lexStates.size());
      std::vector<Bound> work{{1}};
      room[1] = active;
      unsigned checked = 0;
      while (!work.empty()) {
        if ((checked++ & 1023) == 0) throwIfCancelled(_stop);
        auto& here = work.back();
        const auto* list = t.lexLeads + t.lexLeadAt[here.state];
        if (here.next != *list) {
          const auto to = list[1 + here.next++];
          if (!reachable(to)) continue;
          if (!room[to]) {
            --here.next;
            room[to] = active;
            work.push_back({to});
            continue;
          }
          here.length = room[to] == active || room[to] == unbounded
                            ? unbounded
                            : std::max(here.length, room[to]);
          continue;
        }
        room[here.state] =
            here.length == unbounded ? unbounded : here.length + 1;
        work.pop_back();
      }
    }
    if (room[1] <= _suffix.size() + 1) return false;
    // The fixed suffix is read, not generated. Its walks share CutLexer
    // results; no suffix position is added to the spelling search's state.
    for (std::size_t next = 1; next < _queue.size(); ++next) {
      if ((next & 63) == 0) throwIfCancelled(_stop);
      const auto& prefix = _queue[next];
      if (room[prefix.state] <= _suffix.size()) continue;
      const auto end = suffix(0, prefix.state);
      if (ending(end, true).terminal == terminal && tried(prefix.word, false))
        return true;
    }
    return false;
  }

  // Keep the printable representatives first, including the bytes a held guard
  // may distinguish.
  static std::vector<std::string> samples(const Tables& t) {
    std::vector<std::string> sample(t.lexClassCount);
    for (unsigned b = 0; b < 256; ++b)
      sample[t.byteClass[b]].push_back(static_cast<char>(b));
    for (auto& bytes : sample)
      std::ranges::sort(bytes, {}, [&](unsigned char b) {
        return std::tuple{t.wordBytes[b] != 1, b < 0x21 || b > 0x7e,
                          b < 'a' || b > 'z', b};
      });
    return sample;
  }

  const Language& _language;
  const Tables& t;
  const CancellationToken& _stop;
  TextOffset _held;
  TextOffset _gap;
  TextOffset _cut;
  bool _loose;
  CutLexer& _atCut;
  Cst _before;
  CstBuilder _builder;
  Machine _m;
  bool _capture = false;
  // The ways down of the step under way on the shared stacks, and per test it
  // left to the candidate, the ways noted before it and the tests from then on.
  Routes* _sharing = nullptr;
  std::vector<std::pair<std::size_t, std::uint32_t>> _turns;
  std::vector<PendingTest> _tests;
  std::string _spliced;
  std::size_t _wordAt = 0;
  std::string_view _suffix;
  Cactus _stacks;
  std::vector<Holder> _readers;
  std::vector<Root> _roots;
  struct Spelling {
    std::size_t word;
    std::uint64_t context;
    std::uint16_t state;
  };
  std::vector<std::string> _samples;
  std::vector<std::size_t> _reached;
  std::vector<Spelling> _queue;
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
  // A caret inside a token or a comment, or behind replaced text, stands
  // where that begins, and the text resumes past it.
  TextOffset cut = at;
  NodeId id = cst.leafAfter(at);
  if (id < cst.size() && cst[id].begin < at) {
    cut = cst[id].begin;
    resume = std::max(resume, cst[id].end);
    id = cst.leafAfter(cut);
  }
  // Walk back over contiguous replacements to the last written token.
  TextOffset held = cut, gap = 0;
  bool retreat = true;
  while (id > 0) {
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
    if (gap == cut) {
      held = leaf.begin;
      // At EOF the newline can include the indentation of the line being typed.
      if (language.tables.indentTerminal && cut == text.size()) {
        auto indent = cut;
        while (indent > held && indent_blank(text[indent - 1])) {
          if ((--indent & 0xFFFF) == 0) throwIfCancelled(cancelToken);
        }
        if (indent > held && indent < cut &&
            (text[indent - 1] == '\n' || text[indent - 1] == '\r'))
          held = indent;
      }
    }
    break;
  }
  // A guard on the last written token can read through trailing trivia.
  // Start earlier if a token or a split still depends on the caret.
  CutLexer atCut(language.tables, text.substr(0, cut), cancelToken);
  TextOffset open = gap ? cst[id].begin : held;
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
  for (;;) {
    Stand stand(language, cst, from, held, gap, cut, false, atCut, cancelToken);
    if (stand.forked() < from) {
      from = from == open ? stand.forked() : 0;
      continue;
    }
    if (stand.stands()) {
      stand.offer(text, resume, out);
      return;
    }
    if (from == cut) return;
    break;
  }
  if (Stand plain(language, cst, cut, held, gap, cut, true, atCut, cancelToken);
      plain.stands())
    plain.offer(text, resume, out);
}

}  // namespace cursiv::engine
