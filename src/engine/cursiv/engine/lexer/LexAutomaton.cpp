#include "cursiv/engine/lexer/LexAutomaton.hpp"

#include <algorithm>
#include <cassert>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/StatePartition.hpp"
#include "cursiv/engine/grammar/StrongComponents.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/text/ClassRanges.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/utils/CaseFold.hpp"

namespace cursiv::engine::gen {

namespace {

// The out of a lead's fragment where only the matcher reads on.
constexpr std::uint32_t kStopped = ~std::uint32_t{0};
// The arm of a node that ends no arm of a choice: no choice reads from state 0.
constexpr std::uint32_t kNoArm = 0;

// The copies of a counted repetition an automaton unrolls.
constexpr std::uint64_t kUnrolled = 64;

// One character, as `any` reads it.
constexpr ImageNode kAnyChar = [] {
  ImageNode any;
  any.kind = ImageKind::cpset;
  any.flags = kCpNot;
  return any;
}();

// More states than any automaton the lexer can hold is made of: a terminal
// that inlines itself many times over stops here.
constexpr std::size_t kStateLimit = std::size_t{1} << 20;

bool ascii_letter(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// The expression tested after a literal and whether it must fail.
std::pair<ImageId, bool> literal_guard(const GrammarImage& image,
                                       const ImageNode& lit) {
  const auto id = image.children[lit.first];
  const auto& guard = image.nodes[id];
  if (guard.kind == ImageKind::andOf || guard.kind == ImageKind::notOf)
    return {image.children[guard.first], guard.kind == ImageKind::notOf};
  return {id, false};
}

// A gap reads regular text. A literal may test regular text at its end.
bool gap_pattern(const GrammarImage& image, ImageId id) {
  std::vector<ImageId> open{id};
  std::unordered_set<ImageId> expanded;
  while (!open.empty()) {
    const auto at = open.back();
    open.pop_back();
    const ImageNode& n = image.nodes[at];
    if (n.count && !expanded.insert(at).second) continue;
    switch (n.kind) {
      case ImageKind::cpset:
      case ImageKind::byte:
        break;
      case ImageKind::lit:
        if (n.count != 0) open.push_back(literal_guard(image, n).first);
        break;
      case ImageKind::doc:
        open.push_back(image.children[n.first]);
        break;
      case ImageKind::seq:
      case ImageKind::choice:
      case ImageKind::repeat:
        for (std::uint32_t i = 0; i < n.count; ++i)
          open.push_back(image.children[n.first + i]);
        break;
      default:
        return false;
    }
  }
  return true;
}

// What a lead byte read as starting no scalar still awaits: one to three
// continuation bytes, or first one of the narrower range after E0, ED, F0 or
// F4. That reading holds only where those bytes do not complete the sequence.
enum Pending : std::uint8_t {
  kSettled = 0,
  kOneMore,
  kTwoMore,
  kThreeMore,
  kAfterE0,
  kAfterED,
  kAfterF0,
  kAfterF4,
  kPendingCount,
  // The bytes completed the sequence: the lead did start a scalar.
  kBroken = 0xFF,
};

// How a byte stands after a lead: no continuation, or one of 80-8F, 90-9F or
// A0-BF.
enum class Follower : std::uint8_t { other, low, middle, high };

constexpr Follower follower(unsigned byte) {
  return byte < 0x80   ? Follower::other
         : byte < 0x90 ? Follower::low
         : byte < 0xA0 ? Follower::middle
         : byte < 0xC0 ? Follower::high
                       : Follower::other;
}

constexpr std::uint8_t after(std::uint8_t pending, Follower f) {
  const bool continues = f != Follower::other;
  switch (pending) {
    case kOneMore:
      return continues ? kBroken : kSettled;
    case kTwoMore:
      return continues ? kOneMore : kSettled;
    case kThreeMore:
      return continues ? kTwoMore : kSettled;
    case kAfterE0:
      return f == Follower::high ? kOneMore : kSettled;
    case kAfterED:
      return f == Follower::low || f == Follower::middle ? kOneMore : kSettled;
    case kAfterF0:
      return f == Follower::middle || f == Follower::high ? kTwoMore : kSettled;
    case kAfterF4:
      return f == Follower::low ? kTwoMore : kSettled;
    default:
      return kSettled;
  }
}

}  // namespace

std::uint32_t LexAutomatonBuilder::state() {
  if (_states.size() >= kStateLimit)
    throw Refused("the terminals are too large for one lexer");
  _states.emplace_back();
  return static_cast<std::uint32_t>(_states.size() - 1);
}

void LexAutomatonBuilder::edge(std::uint32_t from, const ByteSet& on,
                               std::uint32_t to, std::uint8_t claim) {
  _states[from].edges.push_back({on, to, claim});
}

void LexAutomatonBuilder::eps(std::uint32_t from, std::uint32_t to) {
  _states[from].eps.push_back(to);
}

LexAccept LexAutomatonBuilder::ending(LexTest guard,
                                      std::uint16_t entry) const {
  return {_term,
          0,
          guard,
          entry,
          _reads != Reads::pattern,
          _reads == Reads::keyword};
}

void LexAutomatonBuilder::accept(std::uint32_t at, LexTest guard) {
  _accepts.emplace_back(at, ending(guard));
}

void LexAutomatonBuilder::test(std::uint32_t from, std::uint32_t to,
                               std::uint32_t monitor, bool unless) {
  _states[from].tests.push_back({to, monitor, unless});
  _tested = true;
}

std::uint32_t LexAutomatonBuilder::monitor(ImageId body, std::uint8_t how) {
  if (const auto known = _monitorOf.find({body, how});
      known != _monitorOf.end())
    return known->second;
  // A condition that tests itself through its own conditions never ends.
  if (_depth > 8) throw NotRegular{"conditions nested too deep"};
  LexAutomatonBuilder reads(_image);
  reads._depth = _depth + 1;
  // Read wherever a character begins, it lets any characters pass before it.
  if (how == kAnywhere) {
    const Frag f = reads.char_class(kAnyChar);
    reads.eps(0, f.in);
    reads.eps(f.out, 0);
  }
  // Read whole: branches rank only a terminal's readings.
  if (how == kLead)
    reads.add_lead(body, LexTest::none);
  else
    reads.add_body(0, body, false);
  const auto at = add_monitor(reads);
  _monitorOf.emplace(std::pair(body, how), at);
  return at;
}

std::uint32_t LexAutomatonBuilder::add_monitor(
    const LexAutomatonBuilder& reads) {
  std::vector<std::uint32_t> start{0};
  LexAutomaton dfa;
  reads.automaton(start, dfa);
  LexMonitor made{dfa.classOf, dfa.nclasses, std::move(dfa.next), {}};
  made.flags.reserve(dfa.nstates());
  for (const auto set : dfa.acceptSet) {
    std::uint8_t flags = 0;
    for (const LexAccept& a : dfa.acceptSets[set])
      flags |= (a.guard == LexTest::none ? 3 : 2) | (a.back == 0 ? 4 : 0);
    made.flags.push_back(flags);
  }
  const auto at = static_cast<std::uint32_t>(_monitors.size());
  _monitors.push_back(std::move(made));
  return at;
}

std::uint32_t LexAutomatonBuilder::pattern(ImageId body, bool anywhere) {
  if (!gap_pattern(_image, body))
    throw Refused(
        "the grammar uses an expression in `gap::has` or `gap::is` that they "
        "cannot test: "
        "they take classes, literals, `any`, sequences, choices and "
        "repetitions, never "
        "a `through` or the end of input");
  try {
    const auto [known, fresh] =
        _readOf.try_emplace(monitor(body, anywhere ? kAnywhere : kAt),
                            static_cast<std::uint32_t>(_readOf.size()));
    return known->second;
  } catch (const NotRegular& refused) {
    throw Refused(std::string("a gap test's pattern is not regular (") +
                  refused.why + ")");
  }
}

std::uint32_t LexAutomatonBuilder::end_monitor() {
  if (_endMonitor != ~std::uint32_t{0}) return _endMonitor;
  // Nothing read matches, and nothing more can be: only the end of input.
  LexMonitor made{{}, 1, {0, 0}, {0, 2}};
  _endMonitor = static_cast<std::uint32_t>(_monitors.size());
  _monitors.push_back(std::move(made));
  return _endMonitor;
}

std::uint32_t LexAutomatonBuilder::word_monitor() {
  if (_wordMonitor != ~std::uint32_t{0}) return _wordMonitor;
  // One character of the word class, read as a class of its own.
  LexAutomatonBuilder reads(_image);
  ImageNode word;
  word.kind = ImageKind::cpset;
  word.m = _image.bound.props;
  word.flags = _image.bound.complement ? kCpNot : std::uint8_t{0};
  word.text = _image.bound.scalars;
  const Frag f = reads.char_class(word);
  reads.accept(f.out, LexTest::none);
  reads.eps(0, f.in);
  _wordMonitor = add_monitor(reads);
  return _wordMonitor;
}

bool LexAutomatonBuilder::begun(Waits& waits, const Test& test) const {
  // A monitor that matches nothing read answers at once.
  if ((_monitors[test.monitor].flags[1] & 1) != 0) return !test.unless;
  const Wait wait{test.monitor, test.unless ? 1u : 0u, 1u};
  const auto at = std::ranges::lower_bound(waits, wait);
  if (at == waits.end() || *at != wait) waits.insert(at, wait);
  return true;
}

bool LexAutomatonBuilder::moved(const Waits& waits, unsigned byte,
                                Waits& left) const {
  left.clear();
  for (const Wait& wait : waits) {
    const LexMonitor& m = _monitors[wait[0]];
    const std::uint32_t to = m.next[wait[2] * m.nclasses + m.classOf[byte]];
    const bool unless = wait[1] != 0;
    // It cannot match any more, or it just did: the test is answered.
    if (to == 0 || (m.flags[to] & 1) != 0) {
      if ((to != 0) == unless) return false;
      continue;
    }
    left.push_back({wait[0], wait[1], to});
  }
  sort_unique(left);
  return true;
}

std::map<LexAutomatonBuilder::Waits, ByteSet> LexAutomatonBuilder::moves(
    const Waits& waits, const ByteSet& on) const {
  std::map<Waits, ByteSet> by;
  Waits left;
  for (unsigned b = 0; b < 256; ++b)
    if (on.has(b) && moved(waits, b, left)) by[left].add(b);
  return by;
}

bool LexAutomatonBuilder::ended(const Waits& waits) const {
  return std::ranges::all_of(waits, [&](const Wait& wait) {
    return ((_monitors[wait[0]].flags[wait[2]] & 2) != 0) == (wait[1] == 0);
  });
}

std::uint32_t LexAutomatonBuilder::waiting(const Waits& waits) {
  std::vector<std::pair<Waits, std::uint32_t>> todo;
  const auto place = [&](const Waits& at) {
    const auto [known, fresh] = _waitingAt.try_emplace(at, 0);
    if (fresh) {
      known->second = state();
      todo.emplace_back(at, known->second);
    }
    return known->second;
  };
  const std::uint32_t first = place(waits);
  while (!todo.empty()) {
    const auto [here, at] = std::move(todo.back());
    todo.pop_back();
    if (here.empty()) {
      _accepts.emplace_back(at, LexAccept{});
      continue;
    }
    if (ended(here))
      _accepts.emplace_back(at, LexAccept{.guard = LexTest::eof});
    for (const auto& [left, on] : moves(here, ~ByteSet{}))
      edge(at, on, place(left));
  }
  return first;
}

void LexAutomatonBuilder::expand(std::uint32_t first,
                                 const std::vector<End>& ends,
                                 std::size_t inner, std::size_t stops) {
  const auto last = _accepts.size();
  _accepts.insert(_accepts.end(), ends.begin(), ends.end());
  if (!_tested) return;
  // A thread of the body with tests that wait: at a state of the body, or
  // `past` bytes after end `end`.
  constexpr std::uint32_t kEnded = ~std::uint32_t{0};
  struct Thread {
    std::uint32_t at = 0;
    std::uint32_t past = 0;
    std::uint32_t end = 0;
    Waits waits;
    auto operator<=>(const Thread&) const = default;
  };
  std::map<Thread, std::uint32_t> made;
  std::vector<std::pair<Thread, std::uint32_t>> todo;
  // State `at` stands `past` bytes past end `end` of a token, where `waits`
  // wait. The matcher takes each of its exits: none stands for another.
  const auto stands = [&](std::uint32_t at, std::uint32_t end,
                          std::uint32_t past, const Waits& waits) {
    if (_matching) return;
    _states[at].ended =
        _endedOf
            .try_emplace({ends[end].second, waits},
                         static_cast<std::uint32_t>(_endedOf.size() + 1))
            .first->second;
    _states[at].past = static_cast<std::uint8_t>(past);
  };
  // A state of the body no test waits beside is that state itself.
  const auto place = [&](Thread thread) {
    if (thread.waits.empty() && thread.at != kEnded) return thread.at;
    const auto [known, fresh] = made.try_emplace(thread, 0);
    if (fresh) {
      known->second = state();
      if (thread.at == kEnded)
        stands(known->second, thread.end, thread.past, thread.waits);
      todo.emplace_back(std::move(thread), known->second);
    }
    return known->second;
  };
  // An end, as `ends` gives it, read `past` bytes past where it ends.
  const auto reached = [&](std::uint32_t end, std::uint32_t past,
                           LexTest guard) {
    LexAccept accept = ends[end].second;
    accept.back = static_cast<std::uint8_t>(past);
    accept.guard = guard;
    return accept;
  };
  // Each end, by the bytes read past it to know the tests' answer.
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> after;
  const auto end_after = [&](std::uint32_t end, std::uint32_t past) {
    const auto [known, fresh] = after.try_emplace({end, past}, 0);
    if (fresh) {
      known->second = state();
      _accepts.emplace_back(known->second, reached(end, past, LexTest::none));
      stands(known->second, end, past, {});
    }
    return known->second;
  };
  const std::uint32_t body = static_cast<std::uint32_t>(_states.size());
  // The states where the body ends of itself: reached with no test waiting,
  // they end the token as they stand.
  std::vector<std::uint32_t> endsAlone;
  for (std::size_t i = inner; i < last; ++i)
    endsAlone.push_back(_accepts[i].first);
  std::ranges::sort(endsAlone);
  // The ends by the state they stand at, each state's in the order given.
  std::vector<std::uint32_t> endsAt(ends.size());
  for (std::uint32_t end = 0; end < ends.size(); ++end) endsAt[end] = end;
  const auto standing = [&](std::uint32_t end) { return ends[end].first; };
  std::ranges::stable_sort(endsAt, {}, standing);
  for (std::uint32_t end = 0; end < stops; ++end)
    stands(ends[end].first, end, 0, {});
  for (std::uint32_t q = first; q < body; ++q)
    for (std::size_t i = 0; i < _states[q].tests.size(); ++i) {
      const Test passed = _states[q].tests[i];
      Waits waits;
      if (begun(waits, passed))
        eps(q, place({passed.to, 0, 0, std::move(waits)}));
    }
  while (!todo.empty()) {
    const auto [thread, at] = std::move(todo.back());
    todo.pop_back();
    if (thread.at == kEnded) {
      // The text past the end is read until the tests are answered: a few
      // bytes by the automaton, the rest by the matcher.
      if (_depth == 0 && thread.past == 4) {
        _accepts.emplace_back(at, reached(thread.end, 4, LexTest::ahead));
        _left.insert_or_assign(at, thread.waits);
        continue;
      }
      if (ended(thread.waits))
        _accepts.emplace_back(at,
                              reached(thread.end, thread.past, LexTest::eof));
      for (const auto& [waits, on] : moves(thread.waits, ~ByteSet{})) {
        if (thread.past == 0xFF)
          throw NotRegular{"a condition that reads too far past the token"};
        edge(at, on,
             waits.empty()
                 ? end_after(thread.end, thread.past + 1)
                 : place({kEnded, thread.past + 1, thread.end, waits}));
      }
      continue;
    }
    if (std::ranges::binary_search(endsAlone, thread.at))
      throw NotRegular{"an end reached while a condition waits"};
    // Its own steps: those to a state the tests made lead from a test, which
    // the thread takes below with what it waits for.
    for (std::size_t i = 0; i < _states[thread.at].eps.size(); ++i)
      if (const std::uint32_t to = _states[thread.at].eps[i]; to < body)
        eps(at, place({to, 0, 0, thread.waits}));
    for (std::size_t i = 0; i < _states[thread.at].tests.size(); ++i) {
      const Test passed = _states[thread.at].tests[i];
      Waits waits = thread.waits;
      if (begun(waits, passed))
        eps(at, place({passed.to, 0, 0, std::move(waits)}));
    }
    for (std::size_t i = 0; i < _states[thread.at].edges.size(); ++i) {
      const Edge taken = _states[thread.at].edges[i];
      for (const auto& [waits, on] : moves(thread.waits, taken.on))
        edge(at, on, place({taken.to, 0, 0, waits}), taken.claim);
    }
    for (const std::uint32_t end :
         std::ranges::equal_range(endsAt, thread.at, {}, standing)) {
      if (end >= stops)
        _accepts.emplace_back(at, ends[end].second);
      else
        eps(at, place({kEnded, 0, end, thread.waits}));
    }
  }
}

void LexAutomatonBuilder::add(std::uint16_t term, const Terminal& terminal) {
  const auto body = terminal.body;
  if (body == kNoImage) return;
  const std::size_t states = _states.size();
  const std::size_t accepts = _accepts.size();
  const std::size_t entries = _states[0].eps.size();
  try {
    // Each side of the paths of `body` is a branch, ranked as what it reads:
    // a keyword, another literal, then a pattern.
    const auto sides = _image.paths(body);
    if (std::ranges::count(sides, kNoImage) == std::ssize(sides))
      throw NotRegular{"a terminal that only reads itself"};
    for (std::size_t k = 0; k < sides.size(); ++k) {
      if (sides[k] == kNoImage) continue;
      _reads = static_cast<Reads>(k);
      try {
        add_body(term, sides[k], true);
        continue;
      } catch (const NotRegular&) {
        // The matcher reads the whole terminal instead.
      }
      _states.resize(states);
      _accepts.resize(accepts);
      _states[0].eps.resize(entries);
      for (std::size_t j = 0; j < sides.size(); ++j) {
        if (sides[j] == kNoImage) continue;
        _reads = static_cast<Reads>(j);
        add_lead(sides[j], LexTest::match);
      }
      _reads = Reads::pattern;
      programs(terminal.name);
      return;
    }
    const auto root = _image.nodes[_image.bare(body)];
    const bool openRun =
        root.kind == ImageKind::repeat && root.n == detail::kUnbounded &&
        (_image.nodes[_image.children[root.first]].kind == ImageKind::seq ||
         _image.nodes[_image.children[root.first]].kind == ImageKind::choice);
    if ((openRun || _looks) && sides[0] == kNoImage && sides[1] == kNoImage &&
        terminal.trivia != Trivia::ignored && _accepts.size() != accepts)
      _runs.push_back({entries, accepts, _accepts.size(), openRun});
  } catch (const NotRegular& refused) {
    throw Refused(terminal.name + " cannot be read (" + refused.why + ")");
  }
}

// The automaton reads the run's first byte and the matcher the whole body, as
// one automaton: it weighs every end of a state, whatever its guard.
void LexAutomatonBuilder::factor(const Run& run) {
  const auto term = _accepts[run.ends].second.term;
  for (std::size_t i = run.ends; i < run.limit; ++i)
    _accepts[i].second.term = 0;
  ask_ahead(run.ends, run.limit);
  const auto endings =
      std::span(_accepts).subspan(run.ends, run.limit - run.ends);
  const auto body = entry(_states[0].eps[run.root]);
  const LexAccept match{term, 0, LexTest::match, body};
  // The bytes it begins with, and whether it may read none.
  ByteSet bytes;
  std::vector<bool> seen(_states.size());
  std::vector<std::uint32_t> open{_states[0].eps[run.root]};
  while (!open.empty()) {
    const auto q = open.back();
    open.pop_back();
    if (seen[q]) continue;
    seen[q] = true;
    for (const Edge& e : _states[q].edges) bytes |= e.on;
    open.insert(open.end(), _states[q].eps.begin(), _states[q].eps.end());
  }
  const bool nullable =
      std::ranges::any_of(endings, [&](const End& e) { return seen[e.first]; });
  const auto lead = state();
  const auto start = state();
  _states[0].eps[run.root] = start;
  edge(start, bytes, lead);
  _accepts.emplace_back(lead, match);
  if (nullable) _accepts.emplace_back(0, match);
}

void LexAutomatonBuilder::begin_body() {
  _tested = _looks = false;
  for (const ImageId id : _inlining) _inlined[id] = false;
  _inlining.clear();
}

bool LexAutomatonBuilder::enter(ImageId id) {
  if (id >= _inlined.size()) _inlined.resize(_image.nodes.size(), false);
  if (_inlined[id]) return false;
  _inlined[id] = true;
  _inlining.push_back(id);
  return true;
}

void LexAutomatonBuilder::leave() {
  _inlined[_inlining.back()] = false;
  _inlining.pop_back();
}

void LexAutomatonBuilder::add_body(std::uint16_t term, ImageId body,
                                   bool tail) {
  const std::size_t states = _states.size();
  const std::size_t accepts = _accepts.size();
  _term = term;
  for (;;) {
    begin_body();
    try {
      const Frag f = detail::descend(compile(body, tail));
      expand(static_cast<std::uint32_t>(states),
             {{f.out, ending(LexTest::none)}}, accepts, 1);
      eps(0, f.in);
      return;
    } catch (const NotRegular&) {
      _states.resize(states);
      _accepts.resize(accepts);
      // A keyword that ends the body is told from a word by a test of the
      // lexer's, which waits for no condition: it is read as a condition too.
      if (!tail || !_tested) throw;
      tail = false;
    }
  }
}

void LexAutomatonBuilder::add_lead(ImageId body, LexTest guard) {
  const std::size_t states = _states.size();
  const std::size_t accepts = _accepts.size();
  begin_body();
  _leads.clear();
  _empty.clear();
  _led.clear();
  _passed = false;
  // A scanner's prefilter stops at the first iteration of an unbounded
  // prefix.
  const std::uint8_t stops =
      kCalls | kEchoes | kScanner | ((needs(body) & kScanner) ? kLoop : 0);
  const Frag f = detail::descend(lead(body, stops, kNoArm, true));
  // A terminal's lead ends past its first byte: a stop where it begins is
  // dropped, unless it is the only one. A condition's lead keeps it.
  const auto begins = [&](std::uint32_t at) { return _empty.contains(at); };
  if (guard == LexTest::match && (!std::ranges::all_of(_leads, begins) ||
                                  (f.out != kStopped && !begins(f.out))))
    std::erase_if(_leads, begins);
  // Where a terminal's lead read the whole body and passed no condition,
  // the token ends there as the automaton read it.
  std::vector<End> ends;
  if (guard == LexTest::match && !_passed && f.out != kStopped)
    ends.emplace_back(f.out, ending(LexTest::none));
  else
    stop(f.out);
  const std::size_t whole = ends.size();
  const auto entry = guard == LexTest::match && !_leads.empty()
                         ? static_cast<std::uint16_t>(program(body))
                         : std::uint16_t{0};
  for (const auto at : _leads) ends.emplace_back(at, ending(guard, entry));
  expand(static_cast<std::uint32_t>(states), ends, accepts, whole);
  eps(0, f.in);
}

std::uint16_t LexAutomatonBuilder::entry(std::uint32_t state) {
  const auto [it, fresh] =
      _entryOf.try_emplace(state, static_cast<std::uint16_t>(_entries.size()));
  if (fresh) {
    if (_entries.size() >= 0xFFFF)
      throw Refused("the terminals are too large for one lexer");
    _entries.push_back(state);
  }
  return it->second;
}

std::uint32_t LexAutomatonBuilder::program(ImageId body, std::uint32_t family,
                                           std::uint64_t least,
                                           std::uint64_t most) {
  const auto [known, fresh] =
      _programOf.try_emplace({body, family, least, most}, 0);
  if (!fresh) return known->second;
  const std::uint32_t in = state();
  known->second = entry(in);
  _toRead.push_back(
      {body, in, family == kOwnFamily ? known->second : family, least, most});
  return known->second;
}

std::uint32_t LexAutomatonBuilder::tag(std::string_view name) {
  const auto [it, fresh] =
      _tags.try_emplace(std::pair(_family, name), _tagCount[_family]);
  if (fresh && ++_tagCount[_family] > kMatchTags)
    throw NotRegular{"more than four tags of marks in one terminal"};
  return it->second;
}

LexAccept LexAutomatonBuilder::leaves(MatchAction action, std::uint32_t arg,
                                      std::uint32_t to) {
  // Exit 0 ends a reading.
  if (action == MatchAction::end) return {};
  if (_exits.size() >= 0xFFFF)
    throw Refused("the terminals are too large for one lexer");
  _exits.push_back({action, entry(to), arg});
  return {.term = static_cast<std::uint16_t>(_exits.size() - 1)};
}

void LexAutomatonBuilder::exit(std::uint32_t at, MatchAction action,
                               std::uint32_t arg, std::uint32_t to) {
  _exitAt.emplace_back(at, leaves(action, arg, to));
}

void LexAutomatonBuilder::ask_ahead(std::size_t first, std::size_t last) {
  for (std::size_t i = first; i < last; ++i) {
    const auto [at, end] = _accepts[i];
    if (end.guard != LexTest::ahead) continue;
    const std::uint32_t then = state();
    _accepts.emplace_back(then, LexAccept{.term = end.term, .back = end.back});
    _accepts[i].second =
        leaves(MatchAction::ahead, entry(waiting(_left.at(at))), then);
  }
}

void LexAutomatonBuilder::programs(std::string_view name) {
  struct Marks {
    std::uint64_t required = 0;
    bool own = false;
    std::vector<std::pair<std::uint32_t, std::uint64_t>> callers;
  };
  std::map<std::uint32_t, Marks> marks;
  std::vector<std::uint32_t> pending;
  _matching = true;
  while (!_toRead.empty()) {
    const ToRead read = _toRead.back();
    const std::uint32_t in = read.in;
    _toRead.pop_back();
    _family = read.family;
    const std::size_t states = _states.size();
    const std::size_t accepts = _accepts.size();
    begin_body();
    _exitAt.clear();
    // A program reads its own body, a choice by its arms: where the arms meet
    // it again, it is a call.
    const ImageNode root = _image.nodes[read.body];
    const Frag f = detail::descend(
        read.most != 0 ? copies(read.body, read.least, read.most)
        : root.kind == ImageKind::choice ? choice(root, false)
                                         : compile(read.body, false));
    eps(in, f.in);
    const std::uint32_t ends = state();
    eps(f.out, ends);
    exit(ends, MatchAction::end, 0, 0);
    if (needs(read.body) & kEchoes) {
      const auto entry = _entryOf.at(in);
      Marks& local = marks[entry];
      local.own = read.family == entry;
      std::map<std::uint32_t, std::uint32_t> exitOf;
      for (const End& e : _exitAt) exitOf.emplace(e.first, e.second.term);
      // Marks set on every local path cover echoes here and in conditions.
      std::map<std::uint32_t, std::uint64_t> held{{in, 0}};
      std::vector<std::uint32_t> work{in};
      const auto reach = [&](std::uint32_t q, std::uint64_t tags) {
        const auto [it, fresh] = held.try_emplace(q, tags);
        if (fresh || (it->second & tags) != it->second) {
          it->second &= tags;
          work.push_back(q);
        }
      };
      while (!work.empty()) {
        const std::uint32_t q = work.back();
        work.pop_back();
        const std::uint64_t tags = held[q];
        for (const Edge& e : _states[q].edges) reach(e.to, tags);
        for (const std::uint32_t to : _states[q].eps) reach(to, tags);
        for (const Test& t : _states[q].tests) reach(t.to, tags);
        const auto exited = exitOf.find(q);
        if (exited == exitOf.end() || exited->second == 0) continue;
        const MatchExit& e = _exits[exited->second];
        std::uint64_t after = tags;
        if (e.action == MatchAction::echo)
          local.required |= (std::uint64_t{1} << e.arg) & ~tags;
        if (e.action == MatchAction::close) after |= std::uint64_t{1} << e.arg;
        if (e.action == MatchAction::ahead || e.action == MatchAction::unless)
          marks[e.arg].callers.emplace_back(entry, tags);
        reach(_entries[e.to], after);
      }
      if (local.required) pending.push_back(entry);
    }
    expand(static_cast<std::uint32_t>(states), _exitAt, accepts,
           _exitAt.size());
    ask_ahead(accepts, _accepts.size());
  }
  _matching = false;
  // A condition inherits a missing mark from every caller. A terminal starts
  // empty.
  while (!pending.empty()) {
    const Marks& body = marks.at(pending.back());
    pending.pop_back();
    if (body.own)
      throw Refused("terminal `" + std::string(name) +
                    "` uses `same<>` where a `mark<>` with its tag is not set "
                    "on every path "
                    "before it");
    for (const auto& [caller, held] : body.callers) {
      auto& required = marks.at(caller).required;
      if (const auto missing = body.required & ~held & ~required) {
        required |= missing;
        pending.push_back(caller);
      }
    }
  }
}

std::uint8_t LexAutomatonBuilder::needs(ImageId root) {
  const auto visit = [&](ImageId id, auto child) {
    const ImageNode n = _image.nodes[id];
    std::uint8_t flags = 0;
    if (n.kind == ImageKind::mark) flags = kMarks;
    if (n.kind == ImageKind::same) flags = kEchoes;
    if (n.kind == ImageKind::scan) flags = kScanner;
    if (n.kind == ImageKind::through ||
        (n.kind == ImageKind::repeat && n.n == detail::kUnbounded))
      flags = kLoop;
    if (n.kind == ImageKind::ref) {
      const auto& stage = _image.stage(n.a);
      if (stage.kind == ImageRuleKind::terminal)
        child(_image.node(*stage.body));
    } else {
      for (std::uint32_t k = 0; k < n.count; ++k)
        child(_image.children[n.first + k]);
    }
    return flags;
  };
  return reached_flags(_needs, root, kCalls, visit);
}

detail::Descent<std::optional<LexAutomatonBuilder::Frag>>
LexAutomatonBuilder::attempt(ImageId id) {
  const std::size_t states = _states.size();
  const std::size_t accepts = _accepts.size();
  const std::size_t inlining = _inlining.size();
  try {
    co_return co_await compile(id, false);
  } catch (const NotRegular&) {
    _states.resize(states);
    _accepts.resize(accepts);
    while (_inlining.size() > inlining) leave();
  }
  co_return std::nullopt;
}

void LexAutomatonBuilder::stop(std::uint32_t at) {
  if (at != kStopped) _leads.push_back(at);
}

detail::Descent<LexAutomatonBuilder::Frag> LexAutomatonBuilder::lead(
    ImageId id, std::uint8_t stops, std::uint32_t arm, bool fresh) {
  // A node that ends arms of one choice, as freshly, reads alike in each.
  const auto key = std::tuple(id, arm, fresh);
  if (arm != kNoArm)
    if (const auto known = _led.find(key); known != _led.end())
      co_return known->second;
  const ImageNode n = _image.nodes[id];
  // Each cycle of side nodes goes through a choice: one met again on its own
  // path ends the lead there, as a terminal does.
  const bool cycle = n.kind == ImageKind::choice && (n.flags & kSideCycle) != 0;
  Frag f;
  // What the automaton reads alone is read as it stands.
  std::optional<Frag> alone;
  if ((needs(id) & stops) == 0) alone = co_await attempt(id);
  if (alone) {
    f = *alone;
    // Where no byte is read before it, none is before the states it reaches
    // by steps and tests.
    if (fresh)
      for (std::vector<std::uint32_t> open{f.in}; !open.empty();) {
        const std::uint32_t q = open.back();
        open.pop_back();
        if (!_empty.insert(q).second) continue;
        open.insert(open.end(), _states[q].eps.begin(), _states[q].eps.end());
        for (const Test& passed : _states[q].tests) open.push_back(passed.to);
      }
  } else if (cycle && !enter(id)) {
    f = {state(), kStopped};
    stop(f.in);
  } else {
    switch (n.kind) {
      case ImageKind::scan:
        // A successful scan needs one byte. The matcher restarts at the token
        // head.
        f = {state(), state()};
        edge(f.in, ~ByteSet{}, f.out);
        stop(f.out);
        f.out = kStopped;
        break;
      case ImageKind::doc:
      case ImageKind::mark:
        f = co_await lead(_image.children[n.first], stops, arm, fresh);
        break;
      case ImageKind::notOf:
      case ImageKind::andOf:
        // The matcher reads the condition: the lead passes it.
        _passed = true;
        f.in = f.out = state();
        break;
      case ImageKind::lit:
        // Its guard is the matcher's.
        _passed = true;
        f = literal(n, false);
        break;
      case ImageKind::seq:
        f.in = f.out = state();
        if (fresh) _empty.insert(f.in);
        for (std::uint32_t i = 0; i < n.count && f.out != kStopped; ++i) {
          const Frag part = co_await lead(_image.children[n.first + i], stops,
                                          i + 1 == n.count ? arm : kNoArm,
                                          _empty.contains(f.out));
          eps(f.out, part.in);
          f.out = part.out;
        }
        break;
      case ImageKind::choice:
        f = {state(), kStopped};
        for (std::uint32_t i = 0; i < n.count; ++i) {
          const Frag part =
              co_await lead(_image.children[n.first + i], stops, f.in, fresh);
          eps(f.in, part.in);
          if (part.out == kStopped) continue;
          if (f.out == kStopped) f.out = state();
          eps(part.out, f.out);
          if (_empty.contains(part.out)) _empty.insert(f.out);
        }
        if (cycle) leave();
        break;
      case ImageKind::repeat: {
        // A first copy leads; the matcher reads the others. One read at most
        // leads on past it.
        const bool once = n.n == 1 && n.m == 1;
        const Frag item = co_await lead(_image.children[n.first], stops,
                                        once ? arm : kNoArm, fresh);
        if (once) {
          f = item;
          break;
        }
        f = {state(), state()};
        eps(f.in, item.in);
        if (n.n != 1) {
          // A loop is the matcher's from where it begins.
          stop(item.out);
          stop(f.in);
        } else if (item.out != kStopped) {
          eps(item.out, f.out);
          if (_empty.contains(item.out)) _empty.insert(f.out);
        }
        if (n.m != 0) {
          f.out = kStopped;
        } else {
          eps(f.in, f.out);
          if (fresh) _empty.insert(f.out);
        }
        break;
      }
      case ImageKind::through: {
        const Frag open =
            co_await lead(_image.children[n.first], stops, kNoArm, fresh);
        stop(open.out);
        f = {open.in, kStopped};
        break;
      }
      case ImageKind::ref: {
        const ImageStageDesc& stage = _image.stage(n.a);
        if (stage.kind != ImageRuleKind::terminal)
          throw NotRegular{"a call to a rule"};
        // A terminal's body is read inside it: its nodes end no arm of a choice
        // outside it.
        if (const ImageId body = _image.bare(id); enter(body)) {
          f = co_await lead(body, stops, kNoArm, fresh);
          leave();
          break;
        }
        // A terminal met again on the way to itself ends the lead there.
        [[fallthrough]];
      }
      default:
        f = {state(), kStopped};
        stop(f.in);
        break;
    }
  }
  if (fresh) _empty.insert(f.in);
  if (arm != kNoArm) _led.emplace(key, f);
  co_return f;
}

void LexAutomatonBuilder::exit_ahead(const Frag& f, ImageId body,
                                     MatchAction action, std::uint32_t arg,
                                     bool unless) {
  // Where no monitor reads those bytes, the exit is taken wherever it stands.
  std::uint32_t at;
  try {
    const std::uint32_t led = monitor(body, kLead);
    at = state();
    test(f.in, at, led, false);
    if (unless) test(f.in, f.out, led, true);
  } catch (const NotRegular&) {
    at = f.in;
  }
  exit(at, action, arg, f.out);
}

detail::Descent<LexAutomatonBuilder::Frag> LexAutomatonBuilder::condition(
    ImageId body, bool unless) {
  const Frag f{state(), state()};
  const std::uint8_t needed = needs(body);
  if (!_matching && (needed & kScanner) != 0)
    throw NotRegular{"a condition with unbounded lookahead"};
  _looks = _looks || (needed & kLoop) != 0;
  if (!_matching || (needed & (kCalls | kEchoes | kScanner)) == 0) {
    try {
      test(f.in, f.out, monitor(body), unless);
      co_return f;
    } catch (const NotRegular&) {
      if (!_matching) throw;
    }
  }
  exit_ahead(f, body, unless ? MatchAction::unless : MatchAction::ahead,
             program(body, _family), unless);
  co_return f;
}

detail::Descent<LexAutomatonBuilder::Frag> LexAutomatonBuilder::compile(
    ImageId id, bool tail) {
  // A copy: reading a rule's body may grow the image under the reference.
  const ImageNode n = _image.nodes[id];
  switch (n.kind) {
    case ImageKind::epsilon: {
      const std::uint32_t s = state();
      co_return Frag{s, s};
    }
    case ImageKind::lit: {
      Frag f = literal(n, tail);
      if (n.count != 0) {
        const auto [body, unless] = literal_guard(_image, n);
        const Frag guard = co_await condition(body, unless);
        eps(f.out, guard.in);
        f.out = guard.out;
      }
      co_return f;
    }
    case ImageKind::andOf:
    case ImageKind::notOf:
      co_return co_await condition(_image.children[n.first],
                                   n.kind == ImageKind::notOf);
    case ImageKind::mark: {
      // Read alone, a mark is what it reads; the matcher notes where it began
      // and ended.
      if (!_matching)
        co_return co_await compile(_image.children[n.first], tail);
      const std::uint32_t marked = tag(n.text2);
      const Frag body = co_await compile(_image.children[n.first], false);
      const Frag f{state(), state()};
      exit(f.in, MatchAction::open, marked, body.in);
      const std::uint32_t closed = state();
      eps(body.out, closed);
      exit(closed, MatchAction::close, marked, f.out);
      co_return f;
    }
    case ImageKind::scan: {
      if (!_matching) throw NotRegular{"a scanner callback"};
      const Frag f{state(), state()};
      exit(f.in, MatchAction::scan, static_cast<std::uint32_t>(n.m), f.out);
      co_return f;
    }
    case ImageKind::same: {
      if (!_matching) throw NotRegular{"an echo of a mark"};
      const Frag f{state(), state()};
      exit(f.in, MatchAction::echo, tag(n.text2), f.out);
      co_return f;
    }
    case ImageKind::eof: {
      const Frag f{state(), state()};
      test(f.in, f.out, end_monitor(), false);
      co_return f;
    }
    case ImageKind::cpset:
      co_return char_class(n);
    case ImageKind::byte: {
      const Frag f{state(), state()};
      edge(f.in, ~ByteSet{}, f.out);
      co_return f;
    }
    case ImageKind::seq:
    case ImageKind::choice: {
      // Each cycle of side nodes goes through a choice, where its paths part:
      // the matcher calls such a choice, and the automaton refuses it met
      // again inside itself.
      const bool cycle =
          n.kind == ImageKind::choice && (n.flags & kSideCycle) != 0;
      if (cycle && _matching) {
        const Frag f{state(), state()};
        exit_ahead(f, id, MatchAction::call, program(id), false);
        co_return f;
      }
      if (cycle && !enter(id)) throw NotRegular{"a terminal that reads itself"};
      Frag f;
      if (n.kind == ImageKind::seq)
        f = co_await parts(n, tail);
      else
        f = co_await choice(n, tail);
      if (cycle) leave();
      co_return f;
    }
    case ImageKind::repeat:
      co_return co_await copies(_image.children[n.first], n.m, n.n);
    case ImageKind::doc:
      co_return co_await compile(_image.children[n.first], tail);
    case ImageKind::through:
      co_return co_await through(n, tail);
    case ImageKind::ref: {
      const ImageStageDesc& stage = _image.stage(n.a);
      if (stage.kind != ImageRuleKind::terminal)
        throw NotRegular{"a call to a rule"};
      const ImageId body = _image.node(*stage.body);
      // The matcher calls a terminal that reaches itself, echoes or marks,
      // where its first bytes stand: it starts with no mark, and its own are
      // gone once it ends.
      if (_matching) {
        const std::uint8_t needed = needs(id);
        if ((needed & (kCalls | kEchoes | kMarks)) != 0) {
          const Frag f{state(), state()};
          exit_ahead(f, body, MatchAction::call, program(body), false);
          co_return f;
        }
      }
      const ImageId inlined = _image.bare(id);
      if (!enter(inlined)) throw NotRegular{"a terminal that reads itself"};
      const Frag f = co_await compile(inlined, tail);
      leave();
      co_return f;
    }
    default:
      throw NotRegular{"a construct only a rule reads"};
  }
}

LexAutomatonBuilder::Frag LexAutomatonBuilder::literal(const ImageNode& n,
                                                       bool tail) {
  const bool word = _image.wordGuarded(n);
  const bool folded = (n.flags & kLitFolded) != 0;
  Frag f{state(), 0};
  std::uint32_t at = f.in;
  for (std::size_t i = 0; i < n.text.size();) {
    const auto c = static_cast<unsigned char>(n.text[i]);
    std::size_t length = 0;
    const char32_t cp =
        folded && c >= 0x80
            ? scalarAt(n.text.data() + i, n.text.size() - i, length)
            : kNoScalar;
    const std::uint32_t next = state();
    if (cp == kNoScalar) {
      ByteSet on = ByteSet::of(c);
      if (folded && ascii_letter(c)) on.add(c ^ 0x20u);
      edge(at, on, next);
      length = 1;
    } else {
      // A letter past ASCII is read in each of its cases.
      const auto spell = [&](const ByteRange* seq, unsigned count) {
        std::uint32_t from = at;
        for (unsigned k = 0; k < count; ++k) {
          const std::uint32_t to = k + 1 == count ? next : state();
          edge(from, ByteSet::range(seq[k].lo, seq[k].hi), to);
          from = to;
        }
      };
      utf8_sequences(cp, cp, spell);
      cursiv::detail::for_each_other_case(
          cp, [&](char32_t other) { utf8_sequences(other, other, spell); });
    }
    at = next;
    i += length;
  }
  if (!word) {
    f.out = at;
    return f;
  }
  if (!tail) {
    // A keyword inside a body is read where no word goes on past it.
    f.out = state();
    test(at, f.out, word_monitor(), true);
    return f;
  }
  accept(at, LexTest::word);
  f.out = state();
  return f;
}

LexAutomatonBuilder::Frag LexAutomatonBuilder::char_class(const ImageNode& n) {
  const auto cls = class_of(n.m, (n.flags & kCpNot) != 0, n.text);
  if (cls.r.empty() && !cls.holdsInvalid)
    throw Refused("a character class matches no character");
  const Frag f{state(), state()};
  // Sequences of one length share their continuation states where the ranges
  // after the lead byte agree.
  std::map<std::vector<std::pair<std::uint8_t, std::uint8_t>>, std::uint32_t>
      tails;
  // The lead bytes by what follows them: one edge per continuation.
  std::map<std::uint32_t, ByteSet> leads;
  auto emit = [&](const ByteRange* seq, unsigned length) {
    // The state reading `seq[k..]`, made once per distinct suffix.
    std::uint32_t to = f.out;
    for (unsigned k = length; k-- > 1;) {
      std::vector<std::pair<std::uint8_t, std::uint8_t>> key;
      for (unsigned j = k; j < length; ++j)
        key.emplace_back(seq[j].lo, seq[j].hi);
      const auto [it, fresh] = tails.try_emplace(std::move(key), 0u);
      if (fresh) {
        it->second = state();
        edge(it->second, ByteSet::range(seq[k].lo, seq[k].hi), to);
      }
      to = it->second;
    }
    leads[to] |= ByteSet::range(seq[0].lo, seq[0].hi);
  };
  for (const unicode::Range r : cls.r) utf8_sequences(r.lo, r.hi, emit);
  if (cls.holdsInvalid) {
    // A byte that can start no scalar is read as it stands; a lead, where
    // what follows does not complete its sequence.
    leads[f.out] |= ByteSet::range(0x80, 0xC1);
    leads[f.out] |= ByteSet::range(0xF5, 0xFF);
    ByteSet three = ByteSet::range(0xE1, 0xEC);
    three |= ByteSet::range(0xEE, 0xEF);
    edge(f.in, ByteSet::range(0xC2, 0xDF), f.out, kOneMore);
    edge(f.in, ByteSet::of(0xE0), f.out, kAfterE0);
    edge(f.in, three, f.out, kTwoMore);
    edge(f.in, ByteSet::of(0xED), f.out, kAfterED);
    edge(f.in, ByteSet::of(0xF0), f.out, kAfterF0);
    edge(f.in, ByteSet::range(0xF1, 0xF3), f.out, kThreeMore);
    edge(f.in, ByteSet::of(0xF4), f.out, kAfterF4);
  }
  for (const auto& [to, on] : leads) edge(f.in, on, to);
  return f;
}

detail::Descent<LexAutomatonBuilder::Frag> LexAutomatonBuilder::parts(
    ImageNode n, bool tail) {
  if (!n.count) {
    const std::uint32_t s = state();
    co_return Frag{s, s};
  }
  Frag all = co_await compile(_image.children[n.first], tail && n.count == 1);
  for (std::uint32_t i = 1; i < n.count; ++i) {
    const Frag part = co_await compile(_image.children[n.first + i],
                                       tail && i + 1 == n.count);
    eps(all.out, part.in);
    all.out = part.out;
  }
  co_return all;
}

detail::Descent<LexAutomatonBuilder::Frag> LexAutomatonBuilder::choice(
    ImageNode n, bool tail) {
  const Frag all{state(), state()};
  for (std::uint32_t i = 0; i < n.count; ++i) {
    const Frag part = co_await compile(_image.children[n.first + i], tail);
    eps(all.in, part.in);
    eps(part.out, all.out);
  }
  co_return all;
}

detail::Descent<LexAutomatonBuilder::Frag> LexAutomatonBuilder::copies(
    ImageId item, std::uint64_t least, std::uint64_t most) {
  // Past the copies an automaton unrolls, the matcher reads them: those asked
  // for, then the others; all asked for or none, by two calls of half as
  // many, then the odd one. A call starts with no mark.
  if ((most == detail::kUnbounded ? least + 1 : most) > kUnrolled) {
    if (!_matching)
      throw NotRegular{"a repetition counted past what the lexer unrolls"};
    if ((needs(item) & (kEchoes | kMarks)) != 0)
      throw NotRegular{
          "a mark in a repetition counted past what the lexer unrolls"};
    const std::uint32_t in = state();
    std::uint32_t at = in;
    const auto join = [&](const Frag& part) {
      eps(at, part.in);
      at = part.out;
    };
    if (most == detail::kUnbounded || (least != 0 && least != most)) {
      join(co_await copies(item, least, least));
      join(co_await copies(item, 0,
                           most == detail::kUnbounded ? most : most - least));
      co_return Frag{in, at};
    }
    for (int i = 0; i < 2; ++i) {
      const Frag half{at, state()};
      exit_ahead(half, item, MatchAction::call,
                 program(item, kOwnFamily, least / 2, most / 2), false);
      if (least == 0) eps(half.in, half.out);
      at = half.out;
    }
    if (most % 2 != 0) join(co_await copies(item, least % 2, 1));
    co_return Frag{in, at};
  }
  const std::uint32_t in = state();
  std::uint32_t at = in;
  Frag last{};
  for (std::uint64_t i = 0; i < least; ++i) {
    last = co_await compile(item, false);
    eps(at, last.in);
    at = last.out;
  }
  if (most == detail::kUnbounded) {
    // The last copy is read again; with none asked for, one goes back to
    // where the loop stands.
    if (least == 0) {
      last = co_await compile(item, false);
      eps(last.out, at);
    }
    eps(at, last.in);
    co_return Frag{in, at};
  }
  const std::uint32_t out = state();
  for (std::uint64_t i = least; i < most; ++i) {
    const Frag part = co_await compile(item, false);
    eps(at, out);
    eps(at, part.in);
    at = part.out;
  }
  eps(at, out);
  co_return Frag{in, out};
}

// Reads `open + many(!close + any) + close`.
detail::Descent<LexAutomatonBuilder::Frag> LexAutomatonBuilder::through(
    ImageNode n, bool tail) {
  const Frag open = co_await compile(_image.children[n.first], false);
  const ImageId close = _image.children[n.first + 1];
  const std::uint32_t loop = state();
  eps(open.out, loop);
  const Frag other = co_await condition(close, true);
  eps(loop, other.in);
  const Frag one = char_class(kAnyChar);
  eps(other.out, one.in);
  eps(one.out, loop);
  const Frag closed = co_await compile(close, tail);
  eps(loop, closed.in);
  co_return Frag{open.in, closed.out};
}

namespace {

// A token ended while `pending` was awaited of the bytes after its last
// lead: `accept` says how far past its end the automaton stands.
struct Post {
  LexAccept accept;
  std::uint8_t pending = kSettled;
  auto operator<=>(const Post&) const = default;
};

void set_paths(LexDfa& dfa, std::size_t nterms) {
  dfa.matcher.matched.resize(nterms + 1);
  for (const auto& set : dfa.acceptSets)
    for (const auto& a : set)
      if (a.guard == LexTest::match) dfa.matcher.matched[a.term] = true;
  const auto n = dfa.nstates();
  auto& paths = dfa.paths;
  dfa.reach.assign(n, Bits(nterms));
  paths.bodies.resize(n);
  auto& into = dfa.predecessors;
  into.resize(n);
  Interned<std::vector<std::uint16_t>> lists(paths.targets);
  std::vector<std::uint16_t> next;
  for (std::uint32_t s = 0; s < n; ++s) {
    next.assign(1, 0);
    for (const LexAccept& a : dfa.endings(s)) dfa.reach[s].set(a.term);
    for (unsigned c = 0; c < dfa.nclasses; ++c) {
      const auto to = dfa.next[s * dfa.nclasses + c];
      if (!to || (!into[to].empty() && into[to].back() == s)) continue;
      into[to].push_back(static_cast<std::uint16_t>(s));
      next.push_back(to);
      if (to == s) paths.bodies[s] = 1;
    }
    next[0] = static_cast<std::uint16_t>(next.size() - 1);
    paths.offsets.push_back(lists.at(next));
  }
  // What ends here or beyond, and whether a token body can be reached.
  auto body = paths.bodies;
  Worklist todo(n);
  for (std::uint32_t s = 1; s < n; ++s) todo.add(s);
  while (!todo.empty()) {
    const auto s = todo.take();
    for (const auto from : into[s]) {
      if (from == s) continue;
      const bool grew = dfa.reach[from].merge(dfa.reach[s]);
      if (!grew && body[from] >= body[s]) continue;
      body[from] |= body[s];
      todo.add(from);
    }
  }
  for (unsigned b = 0; b < 256; ++b)
    paths.openers[b] = body[dfa.next[dfa.nclasses + dfa.classOf[b]]];
}

}  // namespace

LexDfa LexAutomatonBuilder::build(std::size_t nterms) && {
  std::vector<std::uint32_t> start{0};
  LexDfa dfa;
  // Until the automaton stands, an end tests wait at names by its number the
  // state they read on from.
  std::vector<std::uint32_t> onward;
  std::map<std::uint32_t, std::uint16_t> onwardOf;
  for (std::size_t i = 0; i < _accepts.size(); ++i) {
    if (_accepts[i].second.guard != LexTest::ahead) continue;
    const auto [known, fresh] =
        onwardOf.try_emplace(waiting(_left.at(_accepts[i].first)),
                             static_cast<std::uint16_t>(onward.size()));
    if (fresh) onward.push_back(known->first);
    _accepts[i].second.entry = known->second;
  }
  // Repetitions and conditions read side by side may take a state for each way
  // their texts meet. Past one per state of the terminals, the matcher reads
  // the open repetitions, and then the others where that is not enough.
  std::size_t limit = _runs.empty() ? kNoLimit : _states.size();
  for (bool open = true; !automaton(start, dfa, true, limit); open = false) {
    for (const Run& run : _runs)
      if (run.open == open) factor(run);
    if (!open) limit = kNoLimit;
  }
  set_paths(dfa, nterms);
  dfa.monitors.resize(_readOf.size());
  for (const auto& [made, read] : _readOf)
    dfa.monitors[read] = std::move(_monitors[made]);
  const auto each_read = [&](LexTest guard, auto&& visit) {
    for (auto& set : dfa.acceptSets)
      for (LexAccept& a : set)
        if (a.guard == guard) a.entry = visit(a.entry);
  };
  each_read(LexTest::ahead,
            [&](std::uint16_t number) { return entry(onward[number]); });
  if (_entries.empty()) return dfa;
  // The matcher's automaton, read from each of its entries: once it stands, an
  // entry is the state it starts in.
  std::vector<std::uint32_t> starts = std::move(_entries);
  LexMatcher& out = dfa.matcher;
  automaton(starts, out, false);
  const auto started = [&](std::uint32_t entry) {
    return static_cast<std::uint16_t>(starts[entry]);
  };
  each_read(LexTest::ahead, started);
  each_read(LexTest::match, started);
  out.exits = std::move(_exits);
  for (MatchExit& e : out.exits) {
    if (e.action == MatchAction::end) continue;
    e.to = started(e.to);
    if (e.action == MatchAction::call || e.action == MatchAction::ahead ||
        e.action == MatchAction::unless)
      e.arg = started(e.arg);
    // A call with nothing left to read past it goes on as the terminal it
    // calls: that terminal's ends are its caller's.
    if (e.action != MatchAction::call) continue;
    const std::size_t s = e.to;
    const auto row =
        out.next.begin() + static_cast<std::ptrdiff_t>(s * out.nclasses);
    const auto& ends = out.endings(s);
    if (ends.size() == 1 && ends.front() == LexAccept{} &&
        std::all_of(row, row + out.nclasses,
                    [](std::uint16_t to) { return to == 0; }))
      e.action = MatchAction::jump;
  }
  return dfa;
}

bool LexAutomatonBuilder::automaton(std::vector<std::uint32_t>& starts,
                                    LexAutomaton& dfa, bool furthest,
                                    std::size_t limit) const {
  std::vector<ByteSet> edgeSets;
  bool claims = false;
  std::vector<bool> reached(_states.size()), live(_states.size());
  {
    std::vector<std::vector<std::uint32_t>> into(_states.size());
    std::vector<std::uint32_t> open(starts);
    while (!open.empty()) {
      const auto q = open.back();
      open.pop_back();
      if (reached[q]) continue;
      reached[q] = true;
      for (const Edge& e : _states[q].edges) {
        open.push_back(e.to);
        into[e.to].push_back(q);
        edgeSets.push_back(e.on);
        claims = claims || e.claim != 0;
      }
      for (const auto to : _states[q].eps) {
        open.push_back(to);
        into[to].push_back(q);
      }
      for (const Test& t : _states[q].tests) open.push_back(t.to);
    }
    // Only paths to an accepting state can contribute a token.
    for (const auto& end : _accepts)
      if (reached[end.first] && !live[end.first]) {
        live[end.first] = true;
        open.push_back(end.first);
      }
    while (!open.empty()) {
      const auto q = open.back();
      open.pop_back();
      for (const auto from : into[q])
        if (!live[from]) {
          live[from] = true;
          open.push_back(from);
        }
    }
  }
  // Bytes no edge tells apart are one class; where a lead is read as one
  // that starts no scalar, neither are the bytes that follow leads alike.
  if (claims) {
    edgeSets.push_back(ByteSet::range(0x80, 0x8F));
    edgeSets.push_back(ByteSet::range(0x90, 0x9F));
    edgeSets.push_back(ByteSet::range(0xA0, 0xBF));
  }
  sort_unique(edgeSets);
  // Split classes by membership in each set, numbering them by their first
  // byte.
  dfa.classOf.fill(0);
  dfa.nclasses = 1;
  for (const ByteSet& set : edgeSets) {
    std::array<std::uint16_t, 512> ids{};
    unsigned count = 0;
    for (unsigned b = 0; b < 256; ++b) {
      auto& id = ids[2u * dfa.classOf[b] + set.has(b)];
      if (id == 0) id = static_cast<std::uint16_t>(++count);
      dfa.classOf[b] = static_cast<std::uint8_t>(id - 1);
    }
    dfa.nclasses = count;
    if (count == 256) break;
  }
  // Per distinct edge set, the classes it holds; per edge, in the order the
  // states hold them, its set; per class, how its bytes follow a lead.
  std::vector<std::vector<unsigned>> held(edgeSets.size());
  std::vector<Follower> followerOf(dfa.nclasses, Follower::other);
  {
    std::array<unsigned, 256> sample{};
    for (unsigned b = 256; b-- > 0;) sample[dfa.classOf[b]] = b;
    for (std::size_t i = 0; i < edgeSets.size(); ++i)
      for (unsigned c = 0; c < dfa.nclasses; ++c)
        if (edgeSets[i].has(sample[c])) held[i].push_back(c);
    if (claims)
      for (unsigned c = 0; c < dfa.nclasses; ++c)
        followerOf[c] = follower(sample[c]);
  }
  std::vector<std::uint32_t> edgesAt(_states.size(), 0);
  std::vector<std::uint32_t> setOf;
  for (std::size_t s = 0; s < _states.size(); ++s) {
    if (!reached[s]) continue;
    edgesAt[s] = static_cast<std::uint32_t>(setOf.size());
    for (const Edge& e : _states[s].edges)
      setOf.push_back(static_cast<std::uint32_t>(
          std::ranges::lower_bound(edgeSets, e.on) - edgeSets.begin()));
  }

  std::vector<std::vector<LexAccept>> acceptsAt(_states.size());
  for (const auto& [at, what] : _accepts) acceptsAt[at].push_back(what);

  // A thread is a state and what it awaits after a lead read as starting no
  // scalar. A token that ends while bytes are awaited runs on as its own
  // thread, one of `posts` numbered after the states', until they settle it.
  const auto postBase =
      static_cast<std::uint32_t>(_states.size() * kPendingCount);
  std::vector<Post> posts;
  std::map<Post, std::uint32_t> postIds;
  // A closure visits each thread once.
  using Set = std::vector<std::uint32_t>;
  VisitMarks seen;
  std::vector<std::uint32_t> work;
  // Per end of `_endedOf` and what is awaited after a lead: the fewest bytes
  // a thread of the closure being made stands past it.
  constexpr std::uint8_t kNoThread = 0xFF;
  std::vector<std::uint8_t> nearest((_endedOf.size() + 1) * kPendingCount,
                                    kNoThread);
  const auto slot = [&](std::uint32_t thread) -> std::size_t {
    const auto end =
        thread < postBase ? _states[thread / kPendingCount].ended : 0;
    return end == 0 ? 0
                    : std::size_t{end} * kPendingCount + thread % kPendingCount;
  };
  // The thread of `accept` one byte further past its end.
  const auto post = [&](LexAccept accept, std::uint8_t pending) {
    assert(accept.back != 0xFF && "a lead is settled within three bytes");
    ++accept.back;
    const auto [it, fresh] = postIds.try_emplace(
        Post{accept, pending},
        postBase + static_cast<std::uint32_t>(posts.size()));
    if (fresh) posts.push_back(it->first);
    return it->second;
  };
  const auto close = [&](Set& set) {
    seen.next();
    work.swap(set);
    set.clear();
    while (!work.empty()) {
      const auto thread = work.back();
      work.pop_back();
      if (!seen.first(thread)) continue;
      if (thread >= postBase) {
        set.push_back(thread);
        continue;
      }
      const auto q = thread / kPendingCount;
      if (q == starts.front() ||
          (live[q] && (!_states[q].edges.empty() || !acceptsAt[q].empty())))
        set.push_back(thread);
      if (live[q])
        for (const auto to : _states[q].eps)
          if (live[to])
            work.push_back(to * kPendingCount + thread % kPendingCount);
    }
    // Of the ends of one token that wait for the same tests, the nearest
    // stands: the token that ends furthest is the one read.
    const auto past = [&](std::uint32_t thread) {
      return _states[thread / kPendingCount].past;
    };
    for (const auto thread : set)
      if (const auto end = slot(thread))
        nearest[end] = std::min(nearest[end], past(thread));
    std::erase_if(set, [&](std::uint32_t thread) {
      const auto end = slot(thread);
      return end != 0 && past(thread) > nearest[end];
    });
    for (const auto thread : set)
      if (const auto end = slot(thread)) nearest[end] = kNoThread;
    std::ranges::sort(set);
  };

  // Where the threads of `set` that stand on a state go on each class.
  const auto step = [&](const Set& set, auto&& to) {
    for (const std::uint32_t thread : set) {
      if (thread >= postBase) continue;
      const std::uint32_t s = thread / kPendingCount;
      const auto pending = static_cast<std::uint8_t>(thread % kPendingCount);
      const std::vector<Edge>& edges = _states[s].edges;
      for (std::size_t k = 0; k < edges.size(); ++k) {
        if (!live[edges[k].to]) continue;
        for (const unsigned c : held[setOf[edgesAt[s] + k]]) {
          const std::uint8_t then = edges[k].claim != 0
                                        ? edges[k].claim
                                        : after(pending, followerOf[c]);
          if (then != kBroken) to(c, edges[k].to * kPendingCount + then);
        }
      }
    }
  };
  // Whether the tokens of `waits`, which end in `set` inside a character, all
  // end again wherever the next bytes complete it.
  const auto end_again = [&](auto& self, const Set& set,
                             const std::vector<Post>& waits) -> bool {
    std::vector<Set> moves(dfa.nclasses);
    step(set, [&](unsigned c, std::uint32_t thread) {
      if (followerOf[c] != Follower::other) moves[c].push_back(thread);
    });
    for (unsigned c = 0; c < dfa.nclasses; ++c) {
      if (followerOf[c] == Follower::other ||
          (c != 0 && followerOf[c] == followerOf[c - 1] &&
           moves[c] == moves[c - 1]))
        continue;
      Set to = moves[c];
      close(to);
      std::vector<LexAccept> ends;
      for (const std::uint32_t thread : to)
        if (thread < postBase && thread % kPendingCount == kSettled)
          ends.insert(ends.end(), acceptsAt[thread / kPendingCount].begin(),
                      acceptsAt[thread / kPendingCount].end());
      sort_unique(ends);
      std::vector<Post> left;
      for (const auto& [accept, pending] : waits) {
        const std::uint8_t then = after(pending, followerOf[c]);
        if (then == kBroken && !std::ranges::binary_search(ends, accept))
          return false;
        if (then != kBroken && then != kSettled) left.push_back({accept, then});
      }
      if (!left.empty() && !self(self, to, left)) return false;
    }
    return true;
  };

  // The sets met, each kept once as the key that numbers it, the set of
  // terminals that end in each, and the ends in it that wait for bytes. The
  // empty set is the dead state.
  std::unordered_map<Set, std::uint32_t, WordsHash> ids;
  std::vector<const Set*> sets{nullptr};
  std::vector<std::uint32_t> acceptOf{0};
  std::vector<std::vector<Post>> waiting{{}};
  std::map<std::vector<LexAccept>, std::uint32_t> acceptIds{{{}, 0}};
  std::vector<LexAccept> accepts;
  const auto intern = [&](const Set& set) -> std::uint32_t {
    if (set.empty()) return 0;
    const auto [it, fresh] =
        ids.try_emplace(set, static_cast<std::uint32_t>(sets.size()));
    if (!fresh) return it->second;
    // Where the last lead is not settled yet, a token ends only with the
    // input, unless all end again: the further end is the one read. A matcher
    // candidate ends where the matcher reads it to.
    std::vector<Post> ends, waits;
    for (const std::uint32_t thread : set)
      if (thread >= postBase)
        ends.push_back(posts[thread - postBase]);
      else
        for (const LexAccept& accept : acceptsAt[thread / kPendingCount])
          ends.push_back(
              {accept, static_cast<std::uint8_t>(thread % kPendingCount)});
    std::ranges::copy_if(ends, std::back_inserter(waits), [](const Post& end) {
      return end.pending != kSettled && end.accept.guard == LexTest::none;
    });
    if (furthest && !waits.empty() && end_again(end_again, set, waits))
      waits.clear();
    accepts.clear();
    for (auto& [accept, pending] : ends) {
      if (pending != kSettled && accept.guard != LexTest::match &&
          (accept.guard != LexTest::none || !waits.empty())) {
        if (accept.guard == LexTest::word) continue;
        accept.guard = LexTest::eof;
      }
      accepts.push_back(accept);
    }
    waiting.push_back(std::move(waits));
    sort_unique(accepts);
    sets.push_back(&it->first);
    acceptOf.push_back(
        acceptIds.try_emplace(accepts, acceptIds.size()).first->second);
    return it->second;
  };
  std::vector<std::uint32_t> begun;
  for (const std::uint32_t q : starts) {
    Set start{static_cast<std::uint32_t>(q * kPendingCount)};
    close(start);
    begun.push_back(intern(start));
  }
  std::vector<std::uint32_t> next(dfa.nclasses, 0);
  std::vector<Set> byClass(dfa.nclasses);
  Set target;
  std::unordered_map<Set, std::uint32_t, WordsHash> transitions;
  for (std::size_t at = 1; at < sets.size(); ++at) {
    if (sets.size() > limit) return false;
    next.resize((at + 1) * dfa.nclasses, 0);
    for (Set& to : byClass) to.clear();
    step(*sets[at], [&](unsigned c, std::uint32_t thread) {
      byClass[c].push_back(thread);
    });
    // An end that waits stands one byte further on each class that does not
    // complete the character.
    for (const auto& [accept, pending] : waiting[at])
      for (unsigned c = 0; c < dfa.nclasses; ++c)
        if (const std::uint8_t then = after(pending, followerOf[c]);
            then != kBroken)
          byClass[c].push_back(post(accept, then));
    // Classes with identical moves share the closure of their first class.
    auto row = std::span(next).last(dfa.nclasses);
    for (unsigned c = 0; c < dfa.nclasses;) {
      const Set& moves = byClass[c];
      unsigned end = c + 1;
      while (end < dfa.nclasses && byClass[end] == moves) ++end;
      if (!moves.empty()) {
        auto [to, fresh] = transitions.try_emplace(moves, 0);
        if (fresh) {
          target = moves;
          close(target);
          to->second = intern(target);
        }
        std::fill(row.begin() + c, row.begin() + end, to->second);
      }
      c = end;
    }
  }
  const std::size_t n = sets.size();
  ids.clear();
  transitions.clear();
  dfa.acceptSets.resize(acceptIds.size());
  while (!acceptIds.empty()) {
    auto node = acceptIds.extract(acceptIds.begin());
    dfa.acceptSets[node.mapped()] = std::move(node.key());
  }
  // States no input tells apart are one: those where the same terminals end
  // and that lead, class by class, to states that are one.
  auto part = acceptOf;
  const auto blocks =
      refine_partition(part, static_cast<std::uint32_t>(dfa.acceptSets.size()),
                       dfa.nclasses, [&](auto add) {
                         for (std::uint32_t s = 0; s < n; ++s)
                           for (unsigned c = 0; c < dfa.nclasses; ++c)
                             add(s, next[std::size_t{s} * dfa.nclasses + c], c);
                       });
  // The dead state keeps number 0 and the start number 1, a state of its own
  // even where it reads nothing; the others follow in the order first met.
  std::vector<std::size_t> representative{0, 1};
  constexpr std::uint32_t kUnnumbered = ~std::uint32_t{0};
  std::vector<std::uint32_t> numbered(blocks, kUnnumbered);
  numbered[part[0]] = 0;
  if (numbered[part[1]] == kUnnumbered) numbered[part[1]] = 1;
  for (std::size_t s = 2; s < n; ++s) {
    std::uint32_t& at = numbered[part[s]];
    if (at == kUnnumbered) {
      at = static_cast<std::uint32_t>(representative.size());
      representative.push_back(s);
    }
  }
  const std::size_t kept = representative.size();
  if (kept >= 0xFFFF)
    throw Refused("the terminals need more than 65534 lexer states");
  dfa.next.assign(kept * dfa.nclasses, 0);
  dfa.acceptSet.assign(kept, 0);
  for (std::size_t k = 1; k < kept; ++k) {
    const std::size_t s = representative[k];
    for (unsigned c = 0; c < dfa.nclasses; ++c)
      dfa.next[k * dfa.nclasses + c] = static_cast<std::uint16_t>(
          numbered[part[next[s * dfa.nclasses + c]]]);
    dfa.acceptSet[k] = static_cast<std::uint16_t>(acceptOf[s]);
  }

  for (std::size_t k = 0; k < starts.size(); ++k)
    starts[k] = begun[k] == 1 ? 1 : numbered[part[begun[k]]];
  return true;
}

}  // namespace cursiv::engine::gen
