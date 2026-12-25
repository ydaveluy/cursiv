// The matcher's search: threads of its automaton, each an entry at a place
// with the marks it holds, inside a call, with the calls and the conditions
// they meet.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <map>
#include <type_traits>
#include <vector>

#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/StampedMap.hpp"

namespace cursiv::engine {

inline constexpr std::uint32_t kMatchEntry = kNoToken - 1;
inline constexpr std::uint32_t kMatchState = kNoToken - 2;
inline constexpr TextOffset kNoMark = ~TextOffset{0};

// A mark's bytes: not begun, begun and not ended, or both.
struct MatchMark {
  TextOffset begin = kNoMark;
  TextOffset end = kNoMark;
  friend bool operator==(const MatchMark&, const MatchMark&) = default;
};

struct MatchThread {
  std::uint32_t entry = 0;
  TextOffset at = 0;
  std::uint32_t call = 0;
  std::array<MatchMark, kMatchTags> marks{};
  friend bool operator==(const MatchThread&, const MatchThread&) = default;
};

// One search: from one thread, the furthest end of call 0 (`any`: its first
// end). A call is of an entry at a place; its callers go on from each of its
// ends. A condition a thread meets waits in `asked` for its own search.
class Matching {
 public:
  struct Place {
    std::uint32_t entry = 0;
    TextOffset at = 0;
    friend bool operator==(const Place&, const Place&) = default;
  };
  struct Asked {
    std::uint32_t entry = 0;
    bool unless = false;
    MatchThread then;
  };
  // The lowest search under way that this one or a condition it asked took
  // not to hold: a search keeps what it finds unless that lies below it.
  std::size_t assumed = 0;

  // An exact-span search needs one specified end of its root, even if a longer
  // one exists.
  static constexpr std::uint32_t kExactRoot = ~std::uint32_t{0};
  void start(Machine& machine, const MatchThread& first, bool any,
             TextOffset wanted = kNoMark) {
    _machine = &machine;
    _endReads = machine.endReads;
    _any = any;
    _wanted = wanted;
    _furthest = kNoMark;
    _jumped = false;
    _todo.clear();
    if (_made == kUnchecked) _seen.clear();
    _made = 1;
    _calls.front().called.at = first.at;
    _calls.front().assumes = false;
    if (_calls.size() > 1) {
      _calls.resize(1);
      _callOf.clear();
      _callers.clear();
      _pending.clear();
    }
    _passed.clear();
    asked.clear();
    assumed = std::numeric_limits<std::size_t>::max();
  }
  // Where one thread stopped reading an entry alone: the state a search
  // reads on from at `at`, its furthest end so far, and whether a scanner
  // found one.
  struct Alone {
    std::uint32_t state;
    TextOffset at;
    TextOffset furthest;
    bool jumped;
  };
  // Whether a thread waits, no condition waits for its answer, and more may
  // be found.
  [[nodiscard]] bool runs() const {
    return !_todo.empty() && asked.empty() && !(_any && found());
  }
  [[nodiscard]] bool done() const {
    return (_any && found()) ||
           (_todo.empty() && asked.empty() && _pending.empty());
  }
  [[nodiscard]] bool found() const { return _furthest != kNoMark; }
  [[nodiscard]] TextOffset furthest() const { return _furthest; }

  // Counts `steps` against the token's budget.
  void watch(std::uint32_t steps = 1) {
    if ((_steps += steps) >= 0x400) charge();
  }
  MatchThread take() {
    const MatchThread th = _todo.back();
    _todo.pop_back();
    return th;
  }
  void go(const MatchThread& next) {
    if (_made < kUnchecked) {
      ++_made;
    } else {
      if (!_seen.try_emplace(next, {}).second) return;
      if (next.call == 0 && next.marks == decltype(next.marks){}) {
        const auto key = stretch_place(kMatchEntry, next.entry, next.at);
        if (_machine->matched(key, false)) return;
        _passed.push_back(key);
      }
    }
    _todo.push_back(next);
  }
  // `call` ends at each place of `[first, last]`: the root keeps the furthest.
  void end(std::uint32_t call, TextOffset first, TextOffset last);
  // Whether the text at `at` reads mark `mark` again, as it was written.
  [[nodiscard]] bool echoes(Machine& m, MatchMark mark, TextOffset at);
  void ask(std::uint32_t entry, bool unless, const MatchThread& then) {
    asked.push_back({entry, unless, then});
  }
  // Takes the search at `level` not to hold where a thread of `call` asked it.
  void assume(std::size_t level, std::uint32_t call) {
    assumed = std::min(assumed, level);
    _calls[call].assumes = true;
  }
  // `then` calls `callee` where it stands, and goes on past each end, and
  // past one byte of `suffix` after it where given.
  void call(Machine& m, std::uint32_t callee, const MatchThread& then,
            std::uint16_t suffix);
  void propagate(Machine& m);
  void step(Machine& m, const MatchThread& th, const Alone* stopped = nullptr);
  // The furthest end of `entry` at `begin`, null for none, where one thread
  // reads it within its first stride and only ends: false where a search
  // must read on from where it `stopped`.
  [[nodiscard]] static bool alone(Machine& m, std::uint32_t entry,
                                  const char* begin, const char*& found,
                                  Alone& stopped);
  // The place past `p` where a thread stops to be watched and weighed: a
  // stride of the text on.
  [[nodiscard]] static const char* stride(const Machine& m, const char* p) {
    return p + std::min(m.watchedTo - p,
                        kQuietSpan - ((p - m.src) & (kQuietSpan - 1)));
  }
  // At a stride, charges the bytes from `from` to the stride's end and reuses
  // a known suffix for a markless thread. Called rules need every end. The
  // root needs only the furthest one.
  bool passes(Machine& m, const MatchThread& th, std::uint32_t state,
              const char* p, const char*& from, const char*& limit) {
    if (p >= m.watchedTo) m.watch(p);
    if (limit > from) watch(static_cast<std::uint32_t>(limit - from));
    from = p;
    limit = stride(m, p);
    if (th.marks != decltype(th.marks){}) return true;
    const auto at = static_cast<TextOffset>(p - m.src);
    const auto key = stretch_place(kMatchState, state, at);
    if (const auto* known = m.matched(key, th.call == 0)) {
      if (known->end != kNoMark) end(0, known->end, known->end);
      return false;
    }
    if (th.call == 0) _passed.push_back(key);
    return true;
  }
  // Leaves the ends of a condition's calls to the token's later searches. A
  // failed search marks its visited suffixes empty and its calls fully read; on
  // a lone thread with no scanner end, an end past a visited place is its own.
  void remember(Machine& m);

  std::vector<Asked> asked;

 private:
  static constexpr std::uint32_t kNoLink = ~std::uint32_t{0};
  // The first threads run without consulting the set of visited threads.
  static constexpr std::uint32_t kUnchecked = 32;
  using Ranges = std::map<TextOffset, TextOffset>;
  struct Call {
    Place called;
    std::uint32_t callers = kNoLink;
    Ranges ends{};
    // Whether what it finds reads a search taken not to hold: one of its
    // threads asked one, or it goes on from a call that did. It is not kept.
    bool assumes = false;
  };
  struct Caller {
    MatchThread then;
    std::uint16_t suffix;
    std::uint32_t next;
    Ranges pending{};
  };
  // Reads the stop, and charges the token read the steps counted since the
  // last charge.
  void charge();
  template <class Each>
  void add(Ranges& ranges, TextOffset first, TextOffset last, Each each);
  // The bytes the scanner of exit `e` reads from `at`: none where it refuses.
  [[nodiscard]] static std::size_t scanned(Machine& m, const MatchTables& a,
                                           const MatchExit& e, const char* at);
  // Thread `th` takes exit `e` at `at`.
  void leave(Machine& m, const MatchTables& a, const MatchThread& th,
             const MatchExit& e, TextOffset at);
  void resume(std::uint32_t caller, TextOffset first, TextOffset last);

  struct Seen {};
  struct ThreadHash {
    template <class Key>
    std::uint64_t operator()(const Key& key) const {
      static_assert(std::has_unique_object_representations_v<Key>);
      using Words = std::array<std::uint32_t, sizeof(Key) / 4>;
      std::uint64_t h = 0;
      for (const auto word : std::bit_cast<Words>(key)) {
        h = (h ^ word) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 33;
      }
      return h;
    }
  };

  Machine* _machine = nullptr;
  std::uint64_t _endReads = 0;
  bool _any = false;
  TextOffset _wanted = kNoMark;
  TextOffset _furthest = kNoMark;
  // The threads made, counted up to the first unchecked one.
  std::uint32_t _made = 0;
  // Whether a scanner's end was found.
  bool _jumped = false;
  std::uint32_t _steps = 0;
  std::vector<MatchThread> _todo;
  StampedMap<MatchThread, Seen, ThreadHash> _seen;
  std::vector<Call> _calls{1};
  StampedMap<Place, std::uint32_t, ThreadHash> _callOf;
  std::vector<Caller> _callers;
  std::vector<std::uint32_t> _pending;
  // Markless root entries and DFA checkpoints visited during this search.
  std::vector<std::uint64_t> _passed;
};

}  // namespace cursiv::engine
