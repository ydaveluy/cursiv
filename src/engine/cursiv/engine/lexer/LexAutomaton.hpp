// One deterministic walk over bytes. Its accepting states name the terminals
// that end there or whose matcher must read on.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/lexer/ByteSet.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/Descent.hpp"

namespace cursiv::engine::gen {

// A DFA over byte classes with shared sets of endings. State 0 is dead
// and acceptance set 0 is empty.
struct LexAutomaton {
  std::array<std::uint8_t, 256> classOf{};
  unsigned nclasses = 0;
  std::vector<std::uint16_t> next;
  std::vector<std::uint16_t> acceptSet;
  std::vector<std::vector<LexAccept>> acceptSets;
  [[nodiscard]] unsigned nstates() const {
    return static_cast<unsigned>(acceptSet.size());
  }
  [[nodiscard]] const auto& endings(std::size_t state) const {
    return acceptSets[acceptSet[state]];
  }
};

// The matcher's automaton, with no state where no terminal needs it. Accepting
// branches name exits.
struct LexMatcher : LexAutomaton {
  std::vector<MatchExit> exits;
  std::vector<bool> matched;
};

// A condition's automaton as the runtime reads it: `flags[state]` has bit 0
// where a match ends in the text read, bit 1 where one does if the input ends
// there, and bit 2 where the whole text read is one if the input ends there.
struct LexMonitor {
  std::array<std::uint8_t, 256> classOf{};
  unsigned nclasses = 0;
  std::vector<std::uint16_t> next;
  std::vector<std::uint8_t> flags;
};

// Distinct successors in byte-class order, shared by states with the same list.
struct LexPaths {
  std::vector<std::uint32_t> offsets;
  std::vector<std::uint16_t> targets;
  std::span<const std::uint16_t> after(std::size_t state) const {
    const auto i = offsets[state];
    return std::span(targets).subspan(i + 1, targets[i]);
  }

  // Self-looping states and the bytes from which one can be reached.
  std::vector<std::uint8_t> bodies;
  std::array<std::uint8_t, 256> openers{};
};

struct LexDfa : LexAutomaton {
  // Per state, the terminals that end in it or past it.
  std::vector<Bits> reach;
  LexPaths paths;
  // Distinct predecessors in state order.
  std::vector<std::vector<std::uint16_t>> predecessors;
  // What reads the terminals the automaton reads the first bytes of only.
  LexMatcher matcher;
  // The monitors gap tests read.
  std::vector<LexMonitor> monitors;
};

struct Terminal;

class LexAutomatonBuilder {
 public:
  explicit LexAutomatonBuilder(GrammarImage& image) : _image(image) {}

  // Adds the terminal and its matcher entry when it needs one.
  void add(std::uint16_t term, const Terminal& terminal);
  // The monitor that reads the pattern `body` of a gap test, wherever it
  // begins with `anywhere`: a place among the automaton's monitors. Throws
  // `Refused` where it is not regular.
  std::uint32_t pattern(ImageId body, bool anywhere);

  // The automaton of the terminals added, `nterms` being how many the
  // grammar has, made from the builder's own tables, which it takes.
  [[nodiscard]] LexDfa build(std::size_t nterms) &&;

 private:
  struct Edge {
    ByteSet on;
    std::uint32_t to = 0;
    // Where the byte is read as a lead that starts no scalar: what the bytes
    // after it must not go on to spell, 0 otherwise.
    std::uint8_t claim = 0;
  };
  // A step that reads nothing and holds where the bytes that follow match
  // what `monitor` reads, or with `unless` where they do not.
  struct Test {
    std::uint32_t to = 0;
    std::uint32_t monitor = 0;
    bool unless = false;
  };
  struct State {
    std::vector<Edge> edges;
    std::vector<std::uint32_t> eps;
    std::vector<Test> tests;
    // At or past an end of a token: that end with the tests that wait, as
    // `_endedOf` numbers them, and the bytes read past it.
    std::uint32_t ended = 0;
    std::uint8_t past = 0;
  };
  // A test that waits for its monitor: the monitor, whether it must not
  // match, and the monitor's state.
  using Wait = std::array<std::uint32_t, 3>;
  using Waits = std::vector<Wait>;
  struct Frag {
    std::uint32_t in = 0;
    std::uint32_t out = 0;
  };
  // A place a lead does not reach, or where only the matcher reads on.
  static constexpr std::uint32_t kStopped = ~std::uint32_t{0};
  // What a lead reads from `in`: up to `unread` before the first byte of the
  // token, up to `out` past it.
  struct Led {
    std::uint32_t in = kStopped;
    std::uint32_t unread = kStopped;
    std::uint32_t out = kStopped;
  };
  struct NotRegular {
    const char* why = "";
  };

  std::uint32_t state();
  void edge(std::uint32_t from, const ByteSet& on, std::uint32_t to,
            std::uint8_t claim = 0);
  void eps(std::uint32_t from, std::uint32_t to);
  // `_term` ending as the branch being added reads.
  [[nodiscard]] LexAccept ending(LexTest guard, std::uint16_t entry = 0) const;
  void test(std::uint32_t from, std::uint32_t to, std::uint32_t monitor,
            bool unless);
  // The monitor of what condition body `body` reads, read `how`; of one
  // character of the word class.
  std::uint32_t monitor(ImageId body, std::uint8_t how = kAt);
  std::uint32_t add_monitor(const LexAutomatonBuilder& reads);
  std::uint32_t word_monitor();
  std::uint32_t end_monitor();
  // `waits` with a test begun, or moved on by a byte, or at the end of
  // input: false where a test fails.
  [[nodiscard]] bool begun(Waits& waits, const Test& test) const;
  [[nodiscard]] bool moved(const Waits& waits, unsigned byte,
                           Waits& left) const;
  // The bytes of `on` that fail no test of `waits`, by the tests they leave.
  [[nodiscard]] std::map<Waits, ByteSet> moves(const Waits& waits,
                                               const ByteSet& on) const;
  [[nodiscard]] bool ended(const Waits& waits) const;
  // The state the matcher reads on from where `waits` wait: an end wherever
  // they hold.
  std::uint32_t waiting(const Waits& waits);
  // A state where what is read ends as `accept` once no test waits.
  using End = std::pair<std::uint32_t, LexAccept>;
  // Turns the states from `first` on, whose tests are no steps, into states
  // with the tests that wait beside them. Ends from `stops` on are a lead's,
  // where the matcher reads on.
  void expand(std::uint32_t first, const std::vector<End>& ends,
              std::size_t stops);
  static constexpr std::size_t kNoLimit = ~std::size_t{0};
  // The automaton read from each NFA state of `starts`, made its own start:
  // dead state 0, the first start 1. With `furthest`, only the furthest end of
  // a token counts. False past `limit` states, `starts` then left as it was.
  bool automaton(std::vector<std::uint32_t>& starts, LexAutomaton& dfa,
                 bool furthest = true, std::size_t limit = kNoLimit) const;

  // Adds the first bytes of `body` as `_term`, each end of them accepted
  // with `guard`.
  void add_lead(ImageId body, LexTest guard);
  // Starts a body: no test met, no rule being inlined.
  void begin_body();
  // Opens `id` for reading inside itself; false where it is open already.
  bool enter(ImageId id);
  void leave();
  // Adds one regular terminal body to the automaton.
  void add_body(std::uint16_t term, ImageId body);
  // A terminal the matcher may read whole, an open repetition or one with a
  // condition that reads one: its place among the start's steps and its ends,
  // from `ends` to `limit`.
  struct Run {
    std::size_t root, ends, limit;
    bool open;
  };
  void factor(const Run& run);
  // What a branch of a terminal reads: one keyword or other literal with
  // tests around it, or a pattern.
  enum class Reads : std::uint8_t { keyword, literal, pattern };
  // Features of a body that affect its matcher program or its DFA prefix.
  enum : std::uint8_t {
    kCalls = 1,
    kEchoes = 2,
    kMarks = 4,
    kScanner = 8,
    kLoop = 16
  };
  std::uint8_t needs(ImageId id);
  // The walk of a body keeps its calls on the heap: a grammar's depth costs no
  // native stack. The matcher's own constructs are exits where `_matching`.
  detail::Descent<Frag> compile(ImageId id);
  // The bytes of `id` before the constructs only the matcher reads, none where
  // only it does; `fresh` before the first byte of a token, `arm` the choice
  // state `id` ends an arm of. A stop's state goes to `_leads`.
  detail::Descent<Led> lead(ImageId id, std::uint8_t stops, std::uint32_t arm,
                            bool fresh);
  // `read` before the first byte of a token.
  Led begins(const Frag& read);
  void stop(std::uint32_t at);
  // Stops past the byte that follows `at`.
  void stop_past(std::uint32_t at);
  // `id` as the automaton reads it; none where it cannot, and nothing added.
  detail::Descent<std::optional<Frag>> attempt(ImageId id);
  // A condition on the text that comes, which `body` reads or, with
  // `unless`, does not.
  detail::Descent<Frag> condition(ImageId body, bool unless);
  // Exit `action` from `f.in` to `f.out`, taken where the first bytes of
  // `body` stand; with `unless`, where they do not, `f.out` is reached.
  void exit_ahead(const Frag& f, ImageId body, MatchAction action,
                  std::uint32_t arg, bool unless);
  // The exit `action`, the matcher going on from `to`.
  LexAccept leaves(MatchAction action, std::uint32_t arg, std::uint32_t to);
  void exit(std::uint32_t at, MatchAction action, std::uint32_t arg,
            std::uint32_t to);
  // Turns the ends from `first` to `last` that tests wait at into exits that
  // ask them.
  void ask_ahead(std::size_t first, std::size_t last);
  // The entry the matcher reads from at NFA state `state`.
  std::uint16_t entry(std::uint32_t state);
  // The entry of the matcher's reading of `body`, which `programs` reads;
  // with `most`, of `least` to `most` copies of it.
  std::uint32_t program(ImageId body, std::uint32_t family = kOwnFamily,
                        std::uint64_t least = 0, std::uint64_t most = 0);
  // The tag of a mark or an echo.
  std::uint32_t tag(std::string_view name);
  // Reads the bodies `program` asked for, terminal `name` being added.
  void programs(std::string_view name);
  Frag literal(const ImageNode& n);
  Frag char_class(const ImageNode& n);
  detail::Descent<Frag> parts(ImageNode n);
  detail::Descent<Frag> choice(ImageNode n);
  // `item` read `least` times, then up to `most` in all, `kUnbounded` for
  // no bound.
  detail::Descent<Frag> copies(ImageId item, std::uint64_t least,
                               std::uint64_t most);
  detail::Descent<Frag> through(ImageNode n);

  GrammarImage& _image;
  std::vector<State> _states{State{}};
  // Per accepting state, what ends there.
  std::vector<std::pair<std::uint32_t, LexAccept>> _accepts;
  // The nodes being read inside themselves, the bodies of the terminals
  // inlined and the side nodes on a cycle, and a flag per node: one met again
  // is a recursion.
  std::vector<ImageId> _inlining;
  std::vector<bool> _inlined;
  std::uint16_t _term = 0;
  Reads _reads = Reads::pattern;
  // The monitors made, by the condition body each reads; the word class's.
  std::vector<LexMonitor> _monitors;
  // By the body read and how: from where it stands, wherever it begins, or
  // its first bytes up to what only the matcher reads.
  enum : std::uint8_t { kAt, kAnywhere, kLead };
  std::map<std::pair<ImageId, std::uint8_t>, std::uint32_t> _monitorOf;
  std::uint32_t _wordMonitor = ~std::uint32_t{0};
  std::uint32_t _endMonitor = ~std::uint32_t{0};
  // Matcher exits, entries and bodies waiting to be compiled. Exit 0 ends a
  // reading.
  bool _matching = false;
  std::vector<MatchExit> _exits{MatchExit{}};
  std::vector<End> _exitAt;
  std::vector<std::uint32_t> _entries;
  std::map<std::uint32_t, std::uint32_t> _entryOf;
  // A body read is of a family: a terminal or a call, which holds no mark of
  // its caller, with the conditions it asks, which hold its marks; the tags
  // are numbered in each family.
  static constexpr std::uint32_t kOwnFamily = ~std::uint32_t{0};
  struct ToRead {
    ImageId body = 0;
    std::uint32_t in = 0;
    std::uint32_t family = 0;
    std::uint64_t least = 0;
    std::uint64_t most = 0;
  };
  std::map<std::tuple<ImageId, std::uint32_t, std::uint64_t, std::uint64_t>,
           std::uint32_t>
      _programOf;
  std::vector<ToRead> _toRead;
  std::uint32_t _family = 0;
  std::map<std::pair<std::uint32_t, std::string_view>, std::uint32_t> _tags;
  std::map<std::uint32_t, std::uint32_t> _tagCount;
  // Whether the lead being added passed a condition only the matcher reads.
  bool _passed = false;
  std::vector<std::uint32_t> _leads;
  // The lead's fragments by node, choice and freshness: a node that ends arms
  // of one choice is read once.
  std::map<std::tuple<ImageId, std::uint32_t, bool>, Led> _led;
  // Features per expression, or its local graph index while computing them.
  std::unordered_map<ImageId, std::uint32_t> _needs;
  // The monitors gap tests read, each with its number among them.
  std::map<std::uint32_t, std::uint32_t> _readOf;
  // The tests that wait at each end left to the matcher, by the end's state,
  // and the state it reads on from for each list of them.
  std::map<std::uint32_t, Waits> _left;
  std::map<Waits, std::uint32_t> _waitingAt;
  // Each end of a token with the tests that wait at it, numbered from 1.
  std::map<std::pair<LexAccept, Waits>, std::uint32_t> _endedOf;
  std::vector<Run> _runs;
  // Whether the current body has a test, and a condition with an open
  // repetition; monitor nesting.
  bool _tested = false;
  bool _looks = false;
  unsigned _depth = 0;
};

}  // namespace cursiv::engine::gen
