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
  // Terminals that rank alike on some texts, each of `one` with each of
  // `other`: the bytes these texts begin with, and those they have second.
  struct Shared {
    Bits one, other;
    std::array<ByteSet, 2> bytes{};
  };
  std::vector<Shared> shared;
  // Per terminal, the others it shares a text with; of these, those that may
  // read a text a lexer of both told as it, not as the first of them.
  std::vector<Bits> alike, behind;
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

// A text a run may spell and what it reads as: kNoToken where the full lexer
// must decide. A letter read in either case is in lower case, its bit in
// `fold`.
struct Spelling {
  std::string text, fold;
  std::uint16_t terminal;
  auto operator<=>(const Spelling&) const = default;
};

// The run after a first byte, with the texts that change its terminal.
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
  using Key = std::tuple<Kind, std::uint32_t, std::uint32_t, std::uint16_t,
                         Nesting, std::uint32_t>;
  Key key(const Cfg& cfg) const {
    return {kind, value, entry, gap, cfg.nesting(terminal), frames};
  }
  // Whether it reduces an implied token.
  [[nodiscard]] bool implies(const Cfg& cfg) const {
    return kind == Kind::reduce && cfg.productions[value].implied;
  }
};

struct PackedState {
  // Its row among the modes.
  std::uint16_t mode = 0;
  bool indents = false;
  // The production it reduces without reading a token, if any, and the
  // frames that takes off.
  std::uint32_t reduce = kNone;
  std::uint32_t height = 0;
  // It accepts a condition whatever token follows, without reading one.
  bool whole = false;
  // Ascending terminals; those of one stand in the order they are tried.
  std::vector<PackedAction> actions;
  // Whether it has several actions for one terminal.
  [[nodiscard]] bool splits() const {
    return std::ranges::adjacent_find(actions, {}, &PackedAction::terminal) !=
           actions.end();
  }
  // Its kernel as the fewest tokens that complete a stack read it.
  std::vector<std::uint64_t> kernel;
  // The terminals a repair may insert, in the order it tries them.
  std::vector<std::uint16_t> inserts;
  // The state of the LR automaton it stands for.
  const LrState* lr = nullptr;
  // The actions on `terminal`, a rereading one last.
  [[nodiscard]] std::span<const PackedAction> on(std::uint16_t terminal) const {
    const auto found = std::ranges::equal_range(actions, terminal, {},
                                                &PackedAction::terminal);
    return {found.begin(), found.end()};
  }
  // Those but a rereading one.
  [[nodiscard]] std::span<const PackedAction> acts(
      std::uint16_t terminal) const {
    const auto found = on(terminal);
    return found.first(found.size() - retries(terminal));
  }
  // Whether it reads `terminal` as its own: it acts on it, or refuses it.
  [[nodiscard]] bool reads(std::uint16_t terminal) const {
    return !acts(terminal).empty() ||
           std::ranges::binary_search(lr->follow, terminal);
  }
  // Whether a token in hand that another state's lexer read is read again
  // here: this lexer may cut the text otherwise. The end of input is not.
  [[nodiscard]] bool rereads() const {
    return !lr->named.empty() || !lr->follow.empty();
  }
  // The tokens it may be entered with in hand: those reductions leave before
  // its gotos, or before the condition it reads.
  Bits handed;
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
  // Whether a word reaches past ASCII.
  [[nodiscard]] bool wideWords() const { return wordBytes[0xC2] != 0; }
  std::uint16_t lexClassCount = 0;
  std::vector<std::uint8_t> lexOnward;
  LexPaths paths;
  // Sets of terminals, each written once, a row of a word per 64 terminals.
  // Per lexer state, the terminals that end in it or past it; per state, those
  // it has an action for.
  std::vector<std::uint64_t> terminalSets;
  std::vector<std::uint16_t> lexReachOf;
  std::vector<std::uint16_t> followOf;
  // The sets of the line's terminal and its copies, and of the trivia whose
  // line ends end a line.
  std::uint16_t lines = 0, newlineIn = 0;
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
  // The LR automaton its states stand for.
  LrAutomaton automaton;
  [[nodiscard]] std::uint32_t lr(std::uint32_t state) const {
    return static_cast<std::uint32_t>(states[state].lr -
                                      automaton.states.data());
  }
  std::vector<RivalRow> takes;

  [[nodiscard]] std::uint16_t modeCount() const {
    return static_cast<std::uint16_t>(modeTerminals.size());
  }
  // Per state its kernel, each written once, and per nonterminal its left
  // corners and the fewest tokens it reads: what the fewest tokens that
  // complete a stack are read from (see `Tables::kernels`).
  std::vector<std::uint16_t> kernelOf;
  std::vector<std::uint32_t> kernelAt;
  std::vector<std::uint64_t> kernels;
  std::vector<std::uint32_t> cornerAt;
  std::vector<std::uint32_t> corners;
  std::vector<std::uint16_t> yields;
  // Per mode a state reads in, the mode its faults are read in: the
  // terminals shifted where they stand, and what any scope passes.
  std::vector<std::uint16_t> modeFault;
  // Each mode's alphabet, and the terminals read only for its tests.
  std::vector<Bits> modeTerminals, modeNamed;
  // Terminals that a mode may read on one text.
  std::vector<std::vector<std::uint16_t>> ties;
  // As in `LexRivals`.
  std::vector<LexRivals::Shared> shared;
  std::vector<Bits> alike, behind;
  std::vector<std::vector<std::uint16_t>> retryTerminals{{}};
  std::vector<std::uint16_t>
      solo;  // By terminal, the mode it is read alone in.
  // Per mode and token its states may have in hand, the tie that token is of.
  std::vector<std::vector<std::pair<std::uint16_t, std::uint32_t>>> modeTies;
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
  // By outer and inner entry, the entry of a record around its lone child.
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> fused;
  // Per production reduced, the record it closes at each of its call sites, as
  // `siteEntries` lists them; `kNone` for none.
  std::vector<std::vector<std::uint32_t>> records;
};

// A tie of a mode that a state distinguishes: the terminal held, and the
// others it may act on otherwise.
struct Tied {
  std::uint16_t held;
  std::uint32_t id;
  Bits others;
  bool operator==(const Tied&) const = default;
};
std::vector<Tied> ties_of(const Cfg& cfg, const Packed& packed,
                          const PackedState& state, std::uint16_t mode);

// `cfg` gains the entries the transitions compose; `rivals` as `lex_rivals`
// gives it. Throws `Refused` for what the engine does not read.
Packed pack(Cfg& cfg, LexDfa dfa, LexRivals rivals, bool lalr = false);

}  // namespace cursiv::engine::gen
