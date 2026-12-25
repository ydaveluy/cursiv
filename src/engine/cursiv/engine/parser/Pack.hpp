// What the emitter writes of a language: the lexer's tables as the runtime
// reads them, and the facts its code is made of.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/lexer/ByteSet.hpp"
#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/engine/lexer/LexAutomaton.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/grammar/ElementId.hpp"

namespace cursiv::engine::gen {

// Per terminal `u`: in `reads`, those that read as far as `u` or further on
// some text of `u`; in `takes`, those whose token may stand in its place: they
// end there and rank first, or read on, past a keyword by no word character.
struct LexRivals {
  std::vector<RivalRow> reads;
  std::vector<RivalRow> takes;
  // Per terminal that can tie at a guarded end, the terminals it ties with.
  std::map<std::uint16_t, Bits> guarded;
  // The grammar's word class.
  cursiv::detail::ClassRanges word;
};
LexRivals lex_rivals(const GrammarImage& image, const Cfg& cfg,
                     const LexDfa& dfa);

// What a mode knows of a token from its first byte: `kFirstLiterals | index`
// for the longest of a list of literals; `kFirstWord | index` for that byte and
// the run of a `WordPath`; 0 where the lexer's automaton reads it.
inline constexpr std::uint32_t kFirstLiterals = 1u << 30;
inline constexpr std::uint32_t kFirstWord = 2u << 30;
inline constexpr std::uint32_t kFirstIndex = kFirstLiterals - 1;
inline constexpr std::uint16_t kNoMode = 0xFFFF;

// A suffix after the first byte or a shared prefix. kWinNone names a
// prefix only, kNoToken a spelling that the full lexer must decide.
struct Spelling {
  std::uint16_t length, terminal;
  std::uint16_t prefix = 0, shared = 0;
  std::vector<ByteSet> suffix;
  auto operator<=>(const Spelling&) const = default;
};

// The run after a first byte, with the spellings that change its terminal.
struct WordPath {
  std::uint16_t terminal = 0;
  std::uint32_t run = 0;
  // The bytes the run stops before where the walk reads the token.
  ByteSet walked;
  std::vector<Spelling> spelled;
  auto operator<=>(const WordPath&) const = default;
};

struct PackedAction {
  // `reread`: the text of the token in hand read again by the state in
  // another mode, where the stack takes none of the token's other actions.
  enum class Kind : std::uint8_t { shift, reduce, accept, reread };
  std::uint16_t terminal = 0;
  Kind kind = Kind::shift;
  // A shift's state, a reduce's production, a reread's mode.
  std::uint32_t value = 0;
  // The leaf's entry where the action shifts.
  std::uint32_t entry = kNone;
  // Where it shifts, the unit productions its step takes: a list of
  // `Packed::hops`.
  std::uint32_t hops = 0;
  // What the text before the token reads as, where it shifts, accepts, reduces
  // beside an implied token, or tests the end of the text: anything passed,
  // nothing, or only the trivia of mode `gap`, which reads the token too.
  std::uint16_t gap = kAnyGap;

  // Other doubtful terminals the fallback lexer removed along with this one.
  std::uint32_t rivals = 0;
  // The frames a reduction takes off: its production's symbols but those
  // passed.
  std::uint32_t frames = 0;
  // A reread's mode without the terminals its state's tests refused.
  std::uint16_t again = kNoMode;

  // Actions share code when they treat the stack, tree, gap and indentation
  // alike.
  using Key = std::tuple<Kind, std::uint32_t, std::uint32_t, std::uint32_t,
                         std::uint16_t, Nesting, std::uint32_t>;
  Key key(const Cfg& cfg) const {
    return {kind, value, entry, hops, gap, cfg.nesting(terminal), frames};
  }
};

struct PackedState {
  // The symbol read into it: a terminal for the start.
  Symbol symbol = 0;
  // Its row among the modes.
  std::uint16_t mode = 0;
  bool indents = false;
  // The production it reduces without reading a token, if any, and the
  // frames that takes off.
  std::uint32_t reduce = kNone;
  std::uint32_t height = 0;
  // It accepts a condition whatever token follows, without reading one.
  bool whole = false;
  // Ascending terminals.
  std::vector<PackedAction> actions;
  // Its kernel as the fewest tokens that complete a stack read it.
  std::vector<std::uint64_t> kernel;
  // Those a repair tries first, in order, where that is not their numbers'.
  std::vector<std::uint16_t> inserts;
  // The terminals its tests name, and those it reads as its own whatever
  // acts on them: its lexer reads them too.
  std::vector<std::uint16_t> named;
  std::vector<std::uint16_t> follow;
  // The actions on `terminal`, a rereading one last.
  [[nodiscard]] std::span<const PackedAction> on(std::uint16_t terminal) const {
    const auto found = std::ranges::equal_range(actions, terminal, {},
                                                &PackedAction::terminal);
    return {found.begin(), found.end()};
  }
  // Whether a token in hand that another state's lexer read is read again
  // here: this lexer may cut the text otherwise. The end of input is not.
  [[nodiscard]] bool rereads() const {
    return !named.empty() || !follow.empty();
  }
  // The terminals that may read a trivia's text and that it neither reads
  // nor acts on: a token of one in hand, it reads that text again.
  std::vector<std::uint16_t> passes;
  // The terminals it reads only for a reduction whose tests may refuse the
  // token in hand, and the mode it reads that text again in where they do:
  // its own without them. `kNoMode` where it has none.
  std::vector<std::uint16_t> tested;
  std::uint16_t again = kNoMode;
  // Whether its cell on `terminal` reads the text again after its actions.
  [[nodiscard]] bool retries(std::uint16_t terminal) const {
    const auto found = on(terminal);
    return !found.empty() && found.back().kind == PackedAction::Kind::reread;
  }
  // Whether the text of a token of `terminal` is read again where its action is
  // refused.
  [[nodiscard]] bool doubts(std::uint16_t terminal) const {
    return retries(terminal) ||
           (again != kNoMode && std::ranges::binary_search(tested, terminal));
  }
  // The lexical modes that can dispatch a token in this state.
  template <class Each>
  void eachMode(Each each) const {
    each(mode);
    if (again != kNoMode) each(again);
    for (const auto& a : actions) {
      if (a.kind != PackedAction::Kind::reread) continue;
      each(static_cast<std::uint16_t>(a.value));
      if (again != kNoMode && a.again != kNoMode) each(a.again);
    }
  }
  // The state once its tests refused the token in hand: without the terminals
  // it reads only for them, whatever it reads again.
  [[nodiscard]] PackedState untested() const {
    PackedState rest = *this;
    std::erase_if(rest.actions, [&](const PackedAction& a) {
      return std::ranges::binary_search(tested, a.terminal);
    });
    for (PackedAction& a : rest.actions)
      if (a.kind == PackedAction::Kind::reread) a.value = a.again;
    rest.mode = std::exchange(rest.again, kNoMode);
    return rest;
  }
  // As `LrState::doubted`, `LrState::settled` and `LrState::through`.
  std::vector<std::uint16_t> doubted;
  std::vector<std::uint16_t> settled;
  std::vector<std::uint16_t> through;
  // The set of trivia scopes its tokens are read under.
  Bits scopes;
};

// Where a nonterminal reduced over state `from` leads, and what the call site
// adds to the record just closed.
struct PackedGoto {
  std::uint32_t from = 0;
  std::uint32_t target = 0;
  std::uint32_t entry = kNone;
  // The unit productions its step takes: a list of `Packed::hops`.
  std::uint32_t hops = 0;
};

struct Packed {
  // The lexer's tables, as `Tables` names them.
  std::array<std::uint8_t, 256> byteClass{};
  std::vector<std::uint16_t> lexNext;
  std::vector<std::uint16_t> nextBlocks;
  std::uint16_t transition(std::uint32_t state, unsigned byte) const {
    return LexBlocks{lexNext.data(), nextBlocks.data(),
                     LexBlocks::count(lexClassCount)}
        .at(state, byteClass[byte]);
  }
  std::vector<std::uint16_t> lexAccept;
  std::vector<std::vector<LexAccept>> acceptSets;
  std::vector<std::uint8_t> lexRun;
  std::vector<ByteSet> runBytes;
  std::vector<std::uint16_t> lexWin;
  std::vector<std::uint16_t> winBlocks;
  std::vector<std::uint32_t> winOf, onwardOf;
  std::uint16_t win(std::uint16_t mode, std::uint16_t set) const {
    return LexBlocks{lexWin.data(), winBlocks.data() + winOf[mode]}.at(0, set);
  }
  std::vector<LexResolution> resolutions;
  std::array<std::uint8_t, 256> wordBytes{};
  std::vector<unicode::Range> wordRanges;
  bool wordInvalid = false;
  std::uint16_t lexClassCount = 0;
  std::vector<std::uint8_t> lexOnward;
  std::uint32_t onwardRow = 0;
  LexPaths paths;
  // Sets of terminals, each written once, a row of a word per 64 terminals.
  // Per lexer state, the terminals that end in it or past it; per state, those
  // it has an action for.
  std::vector<std::uint64_t> terminalSets;
  std::vector<std::uint16_t> lexReachOf;
  std::vector<std::uint16_t> followOf;
  // The byte classes that can start each terminal of a grammar with matcher
  // ties.
  std::vector<Bits> firstClasses;
  // The sets of the line's terminal and its copies, and of the trivia whose
  // line ends end a line.
  std::uint16_t lines = 0, newlineIn = 0;
  // Shifts that can leave the reader at line start, including a zero-width
  // dedent.
  Bits endsLine;
  // Per byte, 1 where trivia or the line's terminal may read it first past a
  // line's blanks; empty where the language reads no indentation.
  std::vector<std::uint8_t> lineLeads;
  std::vector<bool> lexTrivia;  // A trivia can end at or beyond this DFA state.
  // What reads the terminals the automaton reads the first bytes of only,
  // and per state of its automaton, one more than its index in `runBytes`.
  LexMatcher matcher;
  std::vector<std::uint8_t> matchRun;
  // The matcher's transitions in shared blocks, as `lexNext`.
  std::vector<std::uint16_t> matchNext;
  std::vector<std::uint16_t> matchBlocks;
  // The monitors gap tests read, as the automaton has them.
  std::vector<LexMonitor> monitors;
  std::vector<std::uint8_t> terminalRank;
  std::vector<ElementId> terminalElement;

  // The automaton, unit steps taken out: states numbered from the start, and
  // per nonterminal its targets.
  std::vector<PackedState> states;
  std::vector<std::vector<PackedGoto>> gotos;
  // The distinct record entries added at call sites of each nonterminal, in
  // ascending order.
  std::vector<std::vector<std::uint32_t>> siteEntries;
  // Per condition of the grammar, the state what it reads is read from.
  std::vector<std::uint32_t> conditions;
  // Each unit extends its outer chain with one production; chain 0 is empty.
  struct Unit {
    std::uint32_t outer, production;
  };
  std::vector<Unit> hops{{0, 0}};
  // The runtime unit table and the offsets of the chains used by a transition.
  std::vector<std::uint32_t> unitWords(
      std::vector<std::uint32_t>& number) const;
  // Per production, how it stands among those that read one text, as
  // `Tables::productionOrder` tells it.
  std::vector<std::uint32_t> order;

  // The number of lexer modes.
  std::uint16_t modeCount = 0;
  // Per state its kernel, each written once, and per nonterminal its left
  // corners and the fewest tokens it reads: what the fewest tokens that
  // complete a stack are read from (see `Tables::kernels`).
  std::vector<std::uint16_t> kernelOf;
  std::vector<std::uint32_t> kernelAt;
  std::vector<std::uint64_t> kernels;
  std::vector<std::uint32_t> cornerAt;
  std::vector<std::uint32_t> corners;
  std::vector<std::uint16_t> yields;
  // Per nonterminal, whether it can read nothing.
  std::vector<bool> nullable;
  // Per mode a state reads in, the mode its faults are read in: the
  // terminals shifted where they stand, and what any scope passes.
  std::vector<std::uint16_t> modeFault;
  // Each mode's alphabet, and the terminals read only for its tests.
  std::vector<Bits> modeTerminals, modeNamed;
  // Terminals that can read the same token in a mode, the lexer's choice first.
  struct Tie {
    std::vector<std::uint16_t> terminals;
    // Its row of tieSets, or kNone to check the terminals in their own modes.
    std::uint32_t row = kNone;
  };
  std::vector<Tie> ties;
  std::vector<Bits> tieSets;
  std::vector<std::vector<std::uint16_t>> retryTerminals{{}};
  std::vector<std::uint16_t>
      solo;                 // By terminal, its mode for checking a delayed tie.
  std::vector<bool> mixed;  // Terminals with both literal and pattern branches.
  std::vector<std::vector<std::uint32_t>> modeTies;
  // Opening per mode and byte.
  std::vector<std::uint32_t> lexFirst;
  std::vector<WordPath> wordPaths;
  // Lists of literals, the longest first.
  std::vector<std::vector<std::uint16_t>> literalPaths;
  // Per mode the bytes dropped before a token without being read as one; and
  // those that may go on what a mode dropped: the lexer's walk reads from the
  // first byte dropped where one of them follows.
  std::vector<ByteSet> skipped;
  ByteSet resumed;

  // The entries a record can carry, in the order the tape numbers them, and
  // each one's number: what the drive stamps.
  std::vector<std::uint32_t> elements;
  std::size_t deferred = 0;
  std::unordered_map<std::uint32_t, ElementId> elementOf;
  [[nodiscard]] ElementId element(std::uint32_t entry) const {
    return entry == kNone ? kNoElement : elementOf.at(entry);
  }

  // Per production, what it can find written when it closes its record:
  // `kRecordEmpty`, `kRecordLone`, `kRecordSeveral`.
  std::vector<std::uint8_t> shapes;
  // Both tables map (outer, inner) to their combined entry.
  using Fusions =
      std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>;
  Fusions composed;  // A call site around a production's own record.
  Fusions fused;     // A record around its lone child.

  // The entry a production closing `own` leaves at a call site that adds
  // `site`; either may be none.
  [[nodiscard]] std::uint32_t closed(std::uint32_t own,
                                     std::uint32_t site) const {
    if (own == kNone) return site;
    if (site == kNone) return own;
    return composed.at({site, own});
  }
};

// Interned prefix proofs and their decisions by cell, frame depth and state,
// with the walks they are made of, each read once.
struct PrefixPredictions {
  PrefixPredictions(const Cfg& cfg, const Packed& packed);
  // The states that may lie `depth` frames below `state`, none past `limit`.
  std::span<const std::uint32_t> ancestors(std::uint32_t state,
                                           std::uint32_t depth,
                                           std::size_t limit);
  std::vector<std::vector<std::uint32_t>> predecessors;
  // Per nonterminal, whether its gotos have exactly one target and tree entry.
  std::vector<bool> singleGoto;
  // Per production, whether the token read for its tests goes back to the text.
  std::vector<bool> givesBack;
  // Token choices for a reader stack, a byte per terminal: the number of the
  // row once emitted, the terminals it reads on and those that end a look.
  struct Shifts {
    std::uint32_t row = kNone;
    Bits taken, ends;
  };
  using ShiftRows = std::map<std::string, Shifts>;
  // A tentative row includes reductions or guarded shifts that the lookahead
  // alone cannot prove.
  struct Row {
    ShiftRows::value_type* shifts = nullptr;
    bool tentative = false, direct = false;
  };
  // The top state of a stack over the frame below, made once, and the stack's
  // row after reductions. The first frame is the empty stack.
  struct Frame {
    std::uint32_t state, parent, size;
    ShiftRows::value_type* next = nullptr;
  };
  // A reading of an arm still in play: the top frame of its stack, 0 where
  // unknown, and the terminal it takes a tied token as. An open one may read
  // otherwise too.
  struct Rival {
    std::uint32_t stack;
    std::uint32_t arm;
    std::uint16_t held;
    bool open;
    auto operator<=>(const Rival&) const = default;
  };
  // Per terminal, the place of the one action a state takes on it, and the
  // terminals whose text it may read again.
  struct Actions {
    std::vector<std::uint32_t> one;
    Bits doubted;
  };
  // The walks every cell's prediction shares, dropped once the cells are
  // predicted.
  struct Cache {
    std::unordered_map<std::uint64_t, std::uint32_t> sites;
    std::vector<Bits> tied;
    std::vector<bool> reads;  // Per state, whether a prediction may read there.
    VisitMarks walked;
    std::vector<Actions> actions;
    std::vector<Row> rows;
    std::vector<Frame> frames{{}};
    std::unordered_map<std::uint64_t, std::uint32_t> frameOf;
    ShiftRows shifts;
    // The row of a stack by the states it depends on, from the top.
    std::unordered_map<std::vector<std::uint32_t>, ShiftRows::value_type*,
                       WordsHash>
        tops;
    std::map<std::vector<Rival>, PrefixPlan> plans;
    // The states below each state by depth.
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> ancestors;
  };
  Cache cache;
  std::vector<std::uint8_t> shifts;
  // The arms that read one token, and the look past each terminal that leaves
  // several.
  using Steps = std::vector<std::pair<std::uint16_t, std::uint32_t>>;
  struct Look {
    std::vector<PrefixArm> arms;
    Steps steps{};
  };
  std::vector<Look> looks;
  // The state `depth` frames down selects a plan or takes the fallback. An
  // empty plan defers.
  struct Decision {
    std::uint32_t depth = 0;
    PrefixPlan fallback{};
    // State and plan pairs in strictly increasing state order.
    std::vector<std::pair<std::uint32_t, PrefixPlan>> contexts{};
    auto operator<=>(const Decision&) const = default;
  };
  // The distinct decisions, numbered, and the one each cell starts from.
  std::map<Decision, std::uint32_t> ways;
  std::map<std::uint32_t, std::uint32_t> cells;
  // Keeps one of the looks, and of the decisions, that tell arms alike.
  void share();
};

// The plan of the cell whose arms are `actions`; with `tied`, each arm takes
// the token in hand as its own action's terminal.
void prefix_predictions(PrefixPredictions& out, const Cfg& cfg,
                        const Packed& packed, std::uint32_t state,
                        std::uint32_t cell,
                        std::span<const PackedAction> actions, bool tied);

// `cfg` gains the entries the transitions compose; `rivals` as `lex_rivals`
// gives it. Throws `Refused` for what the engine does not read.
Packed pack(Cfg& cfg, LexDfa dfa, const LexRivals& rivals, bool lalr = false);

}  // namespace cursiv::engine::gen
