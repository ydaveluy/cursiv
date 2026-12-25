// The matcher: reads a terminal the lexer's automaton reads the first bytes
// of only, every way the text allows.
#include "cursiv/engine/parser/Match.hpp"

#include <algorithm>
#include <cstring>
#include <deque>
#include <iterator>
#include <limits>
#include <utility>

namespace cursiv::engine {

// The searches under way, the innermost condition's last; and by start of a
// mark of the token read, the Z-function of the first `bound` bytes of text
// there, as far as places were asked, with its furthest repeat, `from`-`to`.
struct Machine::Matchings {
  std::deque<Matching> searches{1};
  MatchCache answers;
  struct Scan {
    const char* begin;
    const char* end;
    std::uint32_t index;
    std::size_t length;
  } scan{};
  struct Echo {
    std::vector<TextOffset> z;
    TextOffset bound = 0;
    TextOffset from = 0;
    TextOffset to = 0;
  };
  std::map<TextOffset, Echo> echoes;
  // By entry and place, read with no mark: the ends a search of the token
  // found, and whether a search read it every way. What is known may rest on
  // the end of the text where the token read it since `reads`.
  struct Known {
    std::map<TextOffset, TextOffset> ends;
    bool whole = false;
  };
  std::map<std::uint64_t, Known> known;
  std::uint64_t reads = 0;
  // The steps the token's searches took, from `from`, and the furthest place
  // a thread of theirs read to.
  std::uint64_t spent = 0;
  TextOffset from = 0;
  TextOffset reach = 0;
};

Machine::MatchCache& Machine::matches() {
  if (!matchings) [[unlikely]]
    matchings = {new Matchings, [](Matchings* gone) { delete gone; }};
  return matchings->answers;
}

// A failure answers any search. Only a longest match can reuse a single end.
// What the known answer's reading saw past itself is seen again.
const Machine::Answer* Machine::matched(std::uint64_t key, bool longest) {
  if (!matchings) return nullptr;
  const auto& answers = matchings->answers;
  const auto known = answers.find(key);
  if (known == answers.end() || (!longest && known->second.end != kNoMark))
    return nullptr;
  observe_end(known->second.atCut);
  scanReach = std::max(scanReach, known->second.reach);
  return &known->second;
}

namespace {

// The work the matcher spends on one terminal at one place: steps per byte of
// the text its threads read, and steps for any text. A terminal that needs
// more, as one whose calls each end at many places can, is not read there.
constexpr std::uint64_t kStepsPerByte = 64;
constexpr std::uint64_t kSteps = std::uint64_t{1} << 20;
struct Overspent {};

}  // namespace

void Matching::charge() {
  throwIfCancelled(_machine->stop);
  const std::uint32_t steps = std::exchange(_steps, 0);
  if (Machine::Matchings* const all = _machine->matchings.get();
      all != nullptr &&
      (all->spent += steps) >
          kStepsPerByte * (all->reach - all->from + 1) + kSteps)
    throw Overspent{};
}

// Every mark from one start is a prefix of the text there: its Z-function, read
// left to right, tells each place, asked in any order, how much of it repeats.
// A mark ends by the place asked, so the text up to twice that place is enough.
bool Matching::echoes(Machine& m, MatchMark mark, TextOffset at) {
  if (mark.end == kNoMark) return false;
  const char* const start = m.src + mark.begin;
  const auto text = static_cast<TextOffset>(m.end - start);
  const TextOffset place = at - mark.begin;
  Machine::Matchings::Echo& known = m.matchings->echoes[mark.begin];
  if (const TextOffset needs = place + std::min(place, text - place);
      known.z.empty() || known.bound < needs) {
    const TextOffset bound = std::max(
        needs, known.bound + std::min(known.bound, text - known.bound));
    known = {{bound}, bound};
  }
  for (auto i = static_cast<TextOffset>(known.z.size()); i <= place;) {
    // Past the furthest repeat, a place that does not begin as the text does
    // repeats nothing.
    if (const char* const limit = start + std::min(place + 1, known.bound);
        i >= known.to && start + i < limit) {
      const char* const edge = m.watched(start + i, limit);
      const auto* hit = static_cast<const char*>(
          std::memchr(start + i, *start, edge - start - i));
      if (hit != start + i) {
        i = static_cast<TextOffset>((hit != nullptr ? hit : edge) - start);
        known.z.resize(i, 0);
        continue;
      }
    }
    watch();
    TextOffset k =
        i < known.to ? std::min(known.to - i, known.z[i - known.from]) : 0;
    while (i + k < known.bound) {
      const char* const next = m.watched(start + i + k, start + known.bound);
      const char* const differs =
          std::mismatch(start + i + k, next, start + k).first;
      k = static_cast<TextOffset>(differs - start - i);
      if (differs != next) break;
    }
    known.z.push_back(k);
    if (i + k > known.to) {
      known.from = i;
      known.to = i + k;
    }
    ++i;
  }
  const TextOffset length = mark.end - mark.begin, same = known.z[place];
  if (same >= length) return true;
  m.observe_end(place + same == text);
  return false;
}

namespace {

// Set zero imposes no condition on the next byte.
bool allows_byte(Machine& m, std::uint16_t set, const char* at) {
  if (!set) return true;
  if (m.observe_end(at == m.end)) return false;
  const unsigned byte = byte_at(at);
  const auto* words = m.t.match->sets + 4 * (set - 1u);
  return ((words[byte >> 6] >> (byte & 63)) & 1) != 0;
}

}  // namespace

CURSIV_ALWAYS_INLINE inline std::size_t Matching::scanned(Machine& m,
                                                          const MatchTables& a,
                                                          const MatchExit& e,
                                                          const char* at) {
  m.observe_end(true);
  auto* const matchings = m.matchings.get();
  std::size_t matched = 0;
  if (matchings && matchings->scan.begin == at &&
      matchings->scan.end == m.end && matchings->scan.index == e.arg) {
    matched = matchings->scan.length;
  } else {
    const std::string_view input(at, m.end);
    const std::size_t length = a.scans[e.arg](input);
    matched = length <= input.size() ? length : 0;
    if (matchings) matchings->scan = {at, m.end, e.arg, matched};
  }
  const auto reach =
      static_cast<TextOffset>((matched ? at + matched : m.end) - m.src);
  m.scanReach = std::max(m.scanReach, reach);
  return matched;
}

CURSIV_ALWAYS_INLINE inline void Matching::leave(Machine& m,
                                                 const MatchTables& a,
                                                 const MatchThread& th,
                                                 const MatchExit& e,
                                                 TextOffset at) {
  const auto to = [&](std::uint32_t entry, TextOffset place) {
    MatchThread next = th;
    next.entry = entry;
    next.at = place;
    return next;
  };
  switch (e.action) {
    case MatchAction::end:
      end(th.call, at, at);
      return;
    case MatchAction::jump:
      go({.entry = e.arg, .at = at, .call = th.call});
      return;
    case MatchAction::open: {
      MatchThread next = to(e.to, at);
      next.marks[e.arg] = {at, kNoMark};
      go(next);
      return;
    }
    case MatchAction::close: {
      if (th.marks[e.arg].end != kNoMark || th.marks[e.arg].begin == kNoMark)
        return;
      MatchThread next = to(e.to, at);
      next.marks[e.arg].end = at;
      go(next);
      return;
    }
    case MatchAction::scan: {
      const std::size_t length = scanned(m, a, e, m.src + at);
      if (length == 0) return;
      const auto past = at + static_cast<TextOffset>(length);
      if (e.ends) {
        // A scanner can end beyond a DFA checkpoint that cannot reach that end
        // itself.
        _jumped = true;
        end(th.call, past, past);
      } else {
        go(to(e.to, past));
      }
      return;
    }
    case MatchAction::echo:
      if (const MatchMark mark = th.marks[e.arg]; echoes(m, mark, at))
        go(to(e.to, at + (mark.end - mark.begin)));
      return;
    case MatchAction::call:
      call(m, e.arg, to(e.to, at), e.suffix);
      return;
    case MatchAction::ahead:
    case MatchAction::unless:
      ask(e.arg, e.action == MatchAction::unless, to(e.to, at));
      return;
  }
}

void Matching::step(Machine& m, const MatchThread& th, const Alone* stopped) {
  watch();
  const MatchTables& a = *m.t.match;
  const char* const src = m.src;
  const char* const end = m.end;
  const char* p = src + th.at;
  std::uint32_t state = a.entries[th.entry];
  if (stopped) {
    _endReads = m.matchings->reads;
    _furthest = stopped->furthest;
    _jumped = stopped->jumped;
    state = stopped->state;
    p = src + stopped->at;
  }
  const char* from = p;
  const char* limit = stride(m, p);
  while (state != 0) {
    const MatchState& here = a.states[state];
    if (here.run != 0) {
      const char* const first = p;
      const std::uint32_t run = here.run - 1u;
      if (p < limit)
        p = m.t.runScanners[run](m.t.runSets + run * 256u, p, limit);
      if (p >= limit) p = m.run_on(run, p);
      // Every position in an accepting run is an end, including its start.
      if (here.first != here.last)
        this->end(th.call, static_cast<TextOffset>(first - src),
                  static_cast<TextOffset>(p - src));
    } else {
      for (auto k = here.first; k != here.last; ++k) {
        const MatchEnd& x = a.ends[k];
        if (!m.allows(x.guard, x.back, 0, p)) continue;
        const MatchExit& e = a.exits[x.exit];
        if (allows_byte(m, e.first, p - x.back))
          leave(m, a, th, e, static_cast<TextOffset>(p - src - x.back));
      }
      if (!here.leads) break;
    }
    if (p >= limit) [[unlikely]] {
      m.matchings->reach =
          std::max(m.matchings->reach, static_cast<TextOffset>(p - src));
      if (m.observe_end(p == end) || !passes(m, th, state, p, from, limit))
        break;
    }
    state = a.next.at(state, a.byteClass[byte_at(p++)]);
  }
  m.matchings->reach =
      std::max(m.matchings->reach, static_cast<TextOffset>(p - src));
}

CURSIV_ALWAYS_INLINE inline bool Matching::alone(Machine& m,
                                                 std::uint32_t entry,
                                                 const char* begin,
                                                 const char*& found,
                                                 Alone& stopped) {
  const MatchTables& a = *m.t.match;
  const char* p = begin;
  const char* const limit = p + std::min(m.watchedTo - p, kQuietSpan);
  found = nullptr;
  stopped.jumped = false;
  const auto resume = [&](std::uint32_t state) {
    stopped.state = state;
    stopped.at = static_cast<TextOffset>(p - m.src);
    return false;
  };
  for (std::uint32_t state = a.entries[entry]; state != 0;) {
    const MatchState& here = a.states[state];
    if (here.first != here.last) {
      if (here.plain != kTestedEnds && p != m.end) {
        if (here.plain != kNoPlainEnd &&
            (found == nullptr || p - here.plain > found))
          found = p - here.plain;
      } else {
        for (auto k = here.first; k != here.last; ++k) {
          const MatchEnd& x = a.ends[k];
          const MatchExit& e = a.exits[x.exit];
          const bool scans = e.action == MatchAction::scan && e.ends;
          if (e.action != MatchAction::end && !scans) [[unlikely]] {
            if (!allows_byte(m, e.first, p - x.back)) continue;
            return resume(state);
          }
          if (!m.allows(x.guard, x.back, 0, p)) continue;
          const char* at = p - x.back;
          if (scans) [[unlikely]] {
            const std::size_t length = scanned(m, a, e, at);
            if (length == 0) continue;
            at += length;
            stopped.jumped = true;
          }
          if (found == nullptr || at > found) found = at;
        }
      }
    }
    if (!here.leads) break;
    if (p >= limit) [[unlikely]] {
      if (p < m.watchedTo && a.next.at(state, a.byteClass[byte_at(p)]) == 0)
        break;
      return resume(state);
    }
    const std::uint32_t next = a.next.at(state, a.byteClass[byte_at(p++)]);
    // A run that goes on is read by its set of bytes.
    if (next == state && here.run != 0)
      p = scan_run(m.t.runSets + (here.run - 1u) * 256u, p, limit);
    state = next;
  }
  return true;
}

void Matching::call(Machine& m, std::uint32_t callee, const MatchThread& then,
                    std::uint16_t suffix) {
  // A call starts with no mark, from the ends the token's searches found for
  // it; it reads nothing where a whole search found it read nothing, and is not
  // read again where a search read it every way.
  const auto key = stretch_place(kMatchEntry, callee, then.at);
  if (m.matched(key, false)) return;
  const auto [known, fresh] = _callOf.try_emplace(
      {callee, then.at}, static_cast<std::uint32_t>(_calls.size()));
  const std::uint32_t called = known;
  if (fresh) {
    const auto found = m.matchings->known.find(key);
    const bool seen = found != m.matchings->known.end();
    if (seen) m.observe_end(m.endReads != m.matchings->reads);
    _calls.push_back(
        {{callee, then.at}, kNoLink, seen ? found->second.ends : Ranges{}});
    if (!seen || !found->second.whole)
      go({.entry = callee, .at = then.at, .call = called});
  }
  Call& c = _calls[called];
  _callers.push_back({then, suffix, c.callers});
  c.callers = static_cast<std::uint32_t>(_callers.size() - 1);
  for (const auto& [first, last] : c.ends) resume(c.callers, first, last);
}

// Joins an inclusive range to the set, visiting only its new positions.
template <class Each>
void Matching::add(Ranges& ranges, TextOffset first, TextOffset last,
                   Each each) {
  watch();
  auto from = ranges.upper_bound(first);
  if (from != ranges.begin() && std::prev(from)->second + 1 >= first) --from;
  if (from != ranges.end() && from->first <= first && from->second >= last)
    return;
  auto next = first;
  auto it = from;
  for (; it != ranges.end() && it->first <= last + 1; ++it) {
    watch();
    if (next < it->first) each(next, std::min(last, it->first - 1));
    next = std::max(next, it->second + 1);
  }
  if (next <= last) each(next, last);
  if (it != from) last = std::max(last, std::prev(it)->second);
  if (from != it && from->first <= first) {
    from->second = last;
    ranges.erase(std::next(from), it);
  } else {
    ranges.emplace_hint(ranges.erase(from, it), first, last);
  }
}

void Matching::end(std::uint32_t call, TextOffset first, TextOffset last) {
  if (call == kExactRoot) {
    if (first > _wanted || _wanted > last) return;
    last = _wanted;
    call = 0;
  }
  if (call == 0) {
    if (_furthest == kNoMark || last > _furthest) _furthest = last;
    return;
  }
  Call& c = _calls[call];
  add(c.ends, first, last, [&](TextOffset lo, TextOffset hi) {
    for (auto k = c.callers; k != kNoLink; k = _callers[k].next)
      resume(k, lo, hi);
  });
}

void Matching::resume(std::uint32_t caller, TextOffset first, TextOffset last) {
  Caller& c = _callers[caller];
  if (c.suffix) {
    if (c.pending.empty()) _pending.push_back(caller);
    add(c.pending, first, last, [](TextOffset, TextOffset) {});
  } else {
    MatchThread next = c.then;
    for (next.at = first; next.at <= last; ++next.at) {
      watch();
      go(next);
    }
  }
}

// An optional byte keeps every returned position in [a,b]. Only the byte
// at b can extend that range.
void Matching::propagate(Machine& m) {
  const auto caller = _pending.back();
  _pending.pop_back();
  Caller& c = _callers[caller];
  Ranges pending;
  pending.swap(c.pending);
  for (const auto& [first, last] : pending) {
    watch();
    const char* p = m.src + last;
    const bool reads = allows_byte(m, c.suffix, p);
    end(c.then.call, first, last + reads);
  }
}

void Matching::remember(Machine& m) {
  if (_calls.size() == 1 && _passed.empty()) return;
  // Calls assume only in a search that took a condition not to hold.
  if (assumed != std::numeric_limits<std::size_t>::max()) {
    std::vector<std::uint32_t> assuming;
    for (std::uint32_t k = 0; k < _calls.size(); ++k)
      if (_calls[k].assumes) assuming.push_back(k);
    while (!assuming.empty()) {
      const std::uint32_t callee = assuming.back();
      assuming.pop_back();
      for (auto k = _calls[callee].callers; k != kNoLink;
           k = _callers[k].next) {
        watch();
        Call& caller = _calls[_callers[k].then.call];
        if (caller.assumes) continue;
        caller.assumes = true;
        assuming.push_back(_callers[k].then.call);
      }
    }
  }
  const bool atCut = m.endReads != _endReads;
  const bool whole = !_any || !found();
  auto& answers = m.matches();
  for (std::size_t k = 1; k < _calls.size(); ++k) {
    watch();
    if (_calls[k].assumes) continue;
    const Place p = _calls[k].called;
    const std::uint64_t key = stretch_place(kMatchEntry, p.entry, p.at);
    if (whole && _calls[k].ends.empty())
      answers.try_emplace(key, kNoMark, atCut, m.scanReach);
    if (!_any || (!whole && _calls[k].ends.empty())) continue;
    Machine::Matchings::Known& known = m.matchings->known[key];
    known.whole = known.whole || whole;
    for (const auto& [first, last] : _calls[k].ends)
      add(known.ends, first, last, [](TextOffset, TextOffset) {});
  }
  const bool lone = _made == 1 && !_jumped && asked.empty();
  if (!whole && !lone) return;
  for (const auto key : _passed) {
    watch();
    const auto at = static_cast<TextOffset>(key);
    if (_calls.front().assumes && at == _calls.front().called.at) continue;
    // A DFA checkpoint can still accept behind it after scanning a lexical
    // condition.
    constexpr auto rewind =
        std::numeric_limits<decltype(LexResolution::back)>::max();
    if (!found() || (at > _furthest && at - _furthest > rewind))
      answers.try_emplace(key, kNoMark, atCut, m.scanReach);
    else if (lone && _furthest > at)
      answers.try_emplace(key, _furthest, atCut, m.scanReach);
  }
}

const char* Machine::match(std::uint32_t entry, const char* begin,
                           const char* exact) try {
  const auto reads = endReads;
  Matching::Alone stopped{};
  if (!exact) {
    const char* found;
    if (Matching::alone(*this, entry, begin, found, stopped)) return found;
    stopped.furthest =
        found == nullptr ? kNoMark : static_cast<TextOffset>(found - src);
  }
  const auto from = static_cast<TextOffset>(begin - src);
  const auto place = stretch_place(kMatchEntry, entry, from);
  if (const auto* known = matched(place, exact == nullptr))
    return known->end == kNoMark ? nullptr : src + known->end;
  auto& answers = matches();
  matchings->echoes.clear();
  matchings->known.clear();
  matchings->reads = reads;
  matchings->spent = 0;
  matchings->from = matchings->reach = from;
  auto& searches = matchings->searches;
  Matching* s = &searches.front();
  const MatchThread first{
      .entry = entry, .at = from, .call = exact ? Matching::kExactRoot : 0};
  s->start(*this, first, exact != nullptr,
           exact ? static_cast<TextOffset>(exact - src) : kNoMark);
  s->step(*this, first, exact ? nullptr : &stopped);
  // A condition's search goes on top of the one that asked it and answers once
  // done. Asked with no mark, it answers from what the token's searches know;
  // asked again while its search is under way, it does not hold.
  std::size_t top = 0;
  // The level of the search under way that asks what `asked` asks, else 0. Each
  // search starts at or past the start of the one below, so those at one place
  // are on top. The searches compared count against the budget.
  const auto under_way = [&](const Matching::Asked& asked) {
    std::size_t found = 0, level = top;
    for (; level > 0; --level) {
      const Matching::Asked& below = searches[level - 1].asked.back();
      if (below.then.at != asked.then.at) break;
      if (below.entry == asked.entry && below.then.marks == asked.then.marks) {
        found = level;
        break;
      }
    }
    s->watch(static_cast<std::uint32_t>(top - level + 1));
    return found;
  };
  for (;;) {
    while (s->runs()) s->step(*this, s->take());
    bool holds = false;
    const Matching* answer = nullptr;
    if (!s->done()) {
      if (s->asked.empty()) {
        s->propagate(*this);
        continue;
      }
      const Matching::Asked& asked = s->asked.back();
      const std::uint64_t key =
          stretch_place(kMatchEntry, asked.entry, asked.then.at);
      const auto known =
          !matchings->known.empty() &&
                  asked.then.marks == decltype(asked.then.marks){}
              ? matchings->known.find(key)
              : matchings->known.end();
      if (known != matchings->known.end()) {
        holds = !known->second.ends.empty();
        observe_end(endReads != matchings->reads);
      } else if (const std::size_t level = under_way(asked); level != 0) {
        s->assume(level, asked.then.call);
      } else {
        if (searches.size() == ++top) searches.emplace_back();
        MatchThread read = asked.then;
        read.entry = asked.entry;
        read.call = 0;
        s = &searches[top];
        s->start(*this, read, true);
        s->step(*this, read);
        continue;
      }
    } else {
      if (top == 0) break;
      holds = s->found();
      const std::size_t assumed = s->assumed;
      if (assumed >= top) {
        s->remember(*this);
        answer = s;
      }
      s = &searches[--top];
      if (!answer) s->assume(assumed, s->asked.back().then.call);
    }
    const Matching::Asked asked = s->asked.back();
    s->asked.pop_back();
    if (holds != asked.unless) s->go(asked.then);
    if (top == 0 && s->done()) break;
    if (answer && asked.then.marks == decltype(asked.then.marks){}) {
      auto& known =
          matchings
              ->known[stretch_place(kMatchEntry, asked.entry, asked.then.at)];
      if (!holds)
        known.whole = true;
      else if (known.ends.empty())
        known.ends.emplace(answer->furthest(), answer->furthest());
    }
  }
  if (exact) return s->found() ? src + s->furthest() : nullptr;
  // A failed search counts its root among the failures it records.
  if (!s->found()) s->watch();
  s->remember(*this);
  answers.try_emplace(place, s->furthest(), endReads != reads, scanReach);
  return s->found() ? src + s->furthest() : nullptr;
} catch (const Overspent&) {
  if (exact) return nullptr;
  // Read no further, the terminal is not read at this place again.
  const auto from = static_cast<TextOffset>(begin - src);
  matches().try_emplace(stretch_place(kMatchEntry, entry, from), kNoMark,
                        endReads != matchings->reads, scanReach);
  return nullptr;
}

}  // namespace cursiv::engine
