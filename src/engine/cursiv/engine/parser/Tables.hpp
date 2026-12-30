// What the generator writes beside a language's code and the runtime reads: its
// lexer and matcher, its steps and reductions, and what splits and repairs ask
// of its grammar.
#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "cursiv/text/TextOffset.hpp"
#include "cursiv/text/unicode/UnicodeRange.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

inline constexpr std::uint16_t kNoToken = 0xFFFF;
inline constexpr std::uint32_t kNoStack = 0xFFFFFFFFu;
inline constexpr std::uint32_t kNoProduction = 0xFFFFFFFFu;
// As the state a shift is written for: its token ends a turn of a list.
inline constexpr std::uint32_t kInPlace = kNoStack - 1;
// The terminal that stands for the end of input.
inline constexpr std::uint16_t kEndOfInput = 0;

// What must hold for a terminal to have read a token: `word`, no word goes on
// past it; `eof`, the input ends there; `match`, the matcher reads it from its
// first byte; `ahead`, the matcher reads on from the last byte the test read.
enum class LexTest : std::uint8_t { none, match, word, eof, ahead };

// One terminal ending in a state.
struct LexAccept {
  std::uint16_t term = 0;
  // Bytes the walk read past the token's end to know it ended.
  std::uint8_t back = 0;
  LexTest guard = LexTest::none;
  // The state the matcher reads from.
  std::uint16_t entry = 0;
  // Whether it ends a branch of its terminal that reads one literal, and for
  // the generator, whether that literal is a keyword.
  bool literal = false;
  bool keyword = false;
  friend auto operator<=>(const LexAccept&, const LexAccept&) = default;
};

// A `lexWin` word below `kWinNone` is the terminal read, with no test and
// nothing read past its end; one above it is `kWinResolved | index of a
// resolution`.
inline constexpr std::uint16_t kWinResolved = 0x8000;
inline constexpr std::uint16_t kWinNone = 0x7FFF;

// How the terminals ending in one lexer state read in one mode: `token`,
// with `back` bytes read past its end, where `test` holds; else what the
// `lexWin` word `otherwise` reads.
struct LexResolution {
  std::uint16_t token = kNoToken;
  std::uint16_t otherwise = kWinNone;
  std::uint8_t back = 0;
  LexTest test = LexTest::none;
  // `token` is a keyword: no trivia that begins with it and reads on
  // replaces it. Only tests name `token` in the mode: it replaces no
  // trivia, and gives way to any token that ends where it does.
  bool keyword : 1 = false;
  bool named : 1 = false;
  bool literal : 1 = false;  // The literal branch of a mixed terminal.
  // The state the matcher reads from.
  std::uint16_t entry = 0;
  friend auto operator<=>(const LexResolution&, const LexResolution&) = default;
};

// A small byte automaton a condition reads text with: state 0 is dead, state 1
// the start. `flags[state]` bit 0: a match ends in the text read; bit 1: one
// does if the input ends there; bit 2: the whole text is one if it ends there.
struct TextMonitor {
  const std::uint8_t* byteClass = nullptr;
  const std::uint16_t* next = nullptr;
  const std::uint8_t* flags = nullptr;
  std::uint16_t classes = 0;
};

// How a terminal stands among the tokens: read into the tree, kept beside it
// or dropped.
enum class Trivia : std::uint8_t { none, hidden, ignored };

constexpr std::uint8_t lexical_rank(Trivia trivia, bool literal) {
  return (trivia != Trivia::none ? 2 : 0) + !literal;
}

// The change a shifted terminal makes to indentation: a bracket that opens
// mutes line ends, unless it is a block.
enum class Nesting : std::uint8_t { none, indent, dedent, open, block, close };

constexpr bool indent_blank(char c) {
  return c == ' ' || c == '\t' || c == '\f';
}
constexpr bool is_line_end(char c) { return c == '\n' || c == '\r'; }

// What the text before a shifted token may read as: whatever the lexer
// passed, nothing, or the trivia of the mode the gap names.
inline constexpr std::uint16_t kAnyGap = 0xFFFF;
inline constexpr std::uint16_t kNoGap = 0xFFFE;
// In place of any gap, on the cell of a reduction of one frame that asks
// nothing: an exploration takes it with the reduction before it.
inline constexpr std::uint16_t kUnitGap = 0xFFFD;

// What a production can find written when it closes its record: nothing, one
// record it takes over, or several it closes under a new one.
enum : unsigned { kRecordEmpty = 1, kRecordLone = 2, kRecordSeveral = 4 };

// The tags of marks a grammar may have: each thread of the matcher holds a
// mark of each.
inline constexpr std::uint32_t kMatchTags = 4;

struct Machine;

// What the tokens that come tell of a split: the only arm that reads them on.
struct Prediction {
  std::uint32_t arm = kNoStack;
  // The end of the text examined: the token in hand and those past it.
  TextOffset through = 0;
};

// What a plan does with its code: nothing, names the arm, follows that way or
// takes that look.
enum : std::uint32_t { kPlanNone, kPlanArm, kPlanWay, kPlanLook };

struct PrefixPlan {
  std::uint32_t code : 30 = 0, kind : 2 = kPlanNone;
  auto operator<=>(const PrefixPlan&) const = default;
};

// An arm of mode kSameMode takes the token of the arm before it.
// Its row of shifts refuses (0), defers (1), or admits the reader's outer arm.
// One of tied terminals is told by `terminal`.
inline constexpr std::uint16_t kSameMode = 0xFFFF;
struct PrefixArm {
  std::uint16_t shifts, mode, arm, terminal = kNoToken;
  auto operator<=>(const PrefixArm&) const = default;
};

// The look at the token after one several arms shift.
struct PrefixStep {
  std::uint16_t terminal, look;
};

// The readers of one token, and by ascending terminal the steps past it.
struct PrefixLook {
  std::uint32_t arms, steps;
  std::uint16_t count, stepCount;
};

// How cells are predicted by the state `depth` frames down: the plan of that
// state among the `count` contexts from `contexts` on, else `fallback`.
struct PrefixWay {
  std::uint32_t contexts;
  PrefixPlan fallback;
  std::uint16_t depth, count;
};

// A language's proved prefixes. Each way lists its context states in ascending
// order with their plans.
struct PrefixTable {
  const PrefixWay* ways;
  const std::uint32_t* states;
  const PrefixPlan* plans;
  // Rows of `shiftBytes`, two bits a terminal.
  const std::uint8_t* shifts;
  std::uint32_t shiftBytes;
  const PrefixArm* arms;
  const PrefixLook* looks;
  const PrefixStep* steps;
};

struct Explorer;
struct Repairer;
struct Token;

// An explorer also stops after a shift or when another reading already
// follows its continuation. A split supplies the actions to resume from.
enum class Exit : std::uint8_t { accepted, refused, shifted, split, joined };

// The resume points a split gives: `count` from `first` on, the last `rereads`
// of which are its fallbacks.
struct Arms {
  std::uint32_t first = 0, count = 0, rereads = 0;
  [[nodiscard]] constexpr std::uint32_t end() const { return first + count; }
  [[nodiscard]] constexpr std::uint32_t fallbacks() const {
    return end() - rereads;
  }
  [[nodiscard]] constexpr bool has(std::uint32_t arm) const {
    return arm - first < count;
  }
};

// The token a state of `mode` reads at `p` past the trivia; none gives
// `kLexStop` at a watched stop, or `kLexWalk` where the walk reads on over the
// dropped bytes the head's high half counts; a kept trivia, `kLexTrivia`.
using Reader = Token (*)(Machine&, const char* p, std::uint32_t mode);
inline constexpr std::uint16_t kLexTrivia = 0xFFFD;
inline constexpr std::uint16_t kLexStop = 0xFFFE;
inline constexpr std::uint16_t kLexWalk = 0xFFFF;

// A reader goes on in another by a tail call, which takes a Token handed back
// in registers. Windows hands it back through memory: there a word that drops
// its token hands back `kLexOn`, and `lex` reads on from its end.
#ifdef _WIN32
inline constexpr std::uint64_t kLexOn = ~std::uint64_t{0};
#define CURSIV_READ_ON(end) \
  return Token { end, kLexOn }
#define CURSIV_READ_WORD(word)                                      \
  if (const Token handed = word(m, p, mode); handed.head != kLexOn) \
    return handed;                                                  \
  else                                                              \
    p = handed.end;                                                 \
  continue
#else
#define CURSIV_READ_ON(end) CURSIV_MUSTTAIL return lex(m, end, mode)
#define CURSIV_READ_WORD(word) CURSIV_MUSTTAIL return word(m, p, mode)
#endif

// The first bytes of a word that its reader looks up; a keyword that fills
// them is the walk's.
inline constexpr std::size_t kKeywordBytes = 15;

// The bytes of a keyword, zero past its end, and its length in the last.
struct KeywordText {
  std::array<char, kKeywordBytes + 1> bytes{};

  constexpr KeywordText() = default;
  constexpr explicit(false) KeywordText(std::string_view text) {
    std::ranges::copy(text, bytes.begin());
    bytes.back() = static_cast<char>(text.size());
  }

  // The bytes of a half as a number, the first lowest.
  [[nodiscard]] constexpr std::uint64_t half(std::size_t at) const {
    std::uint64_t value = 0;
    for (std::size_t i = 8; i-- > 0;)
      value = value << 8 | static_cast<unsigned char>(bytes[at * 8 + i]);
    return value;
  }
};

// The keywords of a run, from 1 on, each alone in the slot its hash names; in
// an empty slot, zero. A letter read in either case is in lower case, its bit
// in `folds`, which is null where no keyword has one.
struct KeywordTable {
  const KeywordText* texts = nullptr;
  const KeywordText* folds = nullptr;
  const std::uint16_t* slots = nullptr;
  std::uint64_t multiplier = 1;
  unsigned shift = 0;

  // The slot of the two halves of a text.
  [[nodiscard]] constexpr std::size_t slot(std::uint64_t low,
                                           std::uint64_t high) const {
    constexpr std::uint64_t kCase = 0x2020202020202020ull;
    if (folds != nullptr) low |= kCase, high |= kCase;
    return ((low + high * 0x9E3779B97F4A7C15ull) * multiplier) >> shift;
  }
};

// Rows of an automaton in blocks, each written once: per row, the numbers of
// its blocks.
struct LexBlocks {
  static constexpr std::uint32_t kWidth = 16;
  const std::uint16_t* values = nullptr;
  const std::uint16_t* numbers = nullptr;
  // The blocks of a row, where there are several rows.
  std::uint32_t blocks = 0;

  static constexpr std::uint32_t count(std::uint32_t width) {
    return (width + kWidth - 1) / kWidth;
  }
  std::uint16_t at(std::uint32_t row, std::uint32_t i) const {
    return values[numbers[row * blocks + i / kWidth] * kWidth + i % kWidth];
  }
};

// The sets of terminals that end here or remain reachable.
struct LexState {
  std::uint16_t accept;
  std::uint16_t reach;
};

// A mode's reader and its shared rows: the winner for each accept set,
// and a bit per state where a terminal can end beyond it.
struct LexMode {
  Reader read;
  LexBlocks win;
  const std::uint8_t* onward;
};

inline bool lex_continues(const std::uint8_t* onward, std::uint32_t state) {
  return ((onward[state >> 3] >> (state & 7)) & 1) != 0;
}

// The end, at most `end`, of the bytes from `p` on that are flagged in `in`.
using RunScanner = const char* (*)(const std::uint8_t* in, const char* p,
                                   const char* end);

// How a thread of the matcher goes on from an exit: its operand is a state,
// a mark or a scanner.
enum class MatchAction : std::uint8_t {
  end,
  call,
  jump,
  open,
  close,
  echo,
  ahead,
  unless,
  scan
};

// An exit of the matcher's automaton: its thread goes on at state `to`, and
// only ends with `ends`. One more than a set of `MatchTables::sets`, 0 for
// none: `first`, the bytes it can begin with; `suffix`, a byte past a call.
struct MatchExit {
  MatchAction action = MatchAction::end;
  std::uint16_t to = 0;
  std::uint32_t arg = 0;
  std::uint16_t first = 0;
  std::uint16_t suffix = 0;
  bool ends = false;
};

// An exit a matcher state takes where `guard` holds, `back` bytes before the
// place read.
struct MatchEnd {
  std::uint16_t exit;
  std::uint8_t back;
  LexTest guard;
};

inline constexpr std::uint8_t kTestedEnds = 0xFF;
inline constexpr std::uint8_t kNoPlainEnd = 0xFE;

// [first, last) selects the state's endings; `run` is one past its set of
// `runSets`.
struct MatchState {
  std::uint32_t first, last;
  std::uint8_t run;
  // Whether some byte leads on from it.
  bool leads;
  // Before the end of the text, the furthest ending is
  // `plain` bytes back, or none for kNoPlainEnd; kTestedEnds tests each one.
  std::uint8_t plain = kTestedEnds;
};

// The length a scanner reads at the head of a text, 0 for none.
using MatchScan = std::size_t (*)(std::string_view);

// The matcher's automaton: state 0 is dead. A set of bytes is four words.
struct MatchTables {
  const std::uint8_t* byteClass = nullptr;
  LexBlocks next;
  const MatchState* states = nullptr;
  const MatchEnd* ends = nullptr;
  const MatchExit* exits = nullptr;
  const std::uint64_t* sets = nullptr;
  const MatchScan* scans = nullptr;
};

// The terminals a block of a row's cells stands for.
inline constexpr std::uint32_t kRowBlock = 8;

// The operands of a cell's step: a value, then an element or a terminal and a
// gap, a count and what is read again, or a place in a list.
struct ActionCell {
  std::uint32_t value = 0;
  std::uint32_t operands = 0;
  [[nodiscard]] constexpr std::uint16_t element() const {
    return static_cast<std::uint16_t>(operands);
  }
  [[nodiscard]] constexpr std::uint16_t extra() const {
    return static_cast<std::uint16_t>(operands >> 16);
  }
};

// Where a nonterminal reduced over a state leads: the state, the step that
// enters it with no token, which of the nonterminal's call sites it is, and
// the base of the state's row; `kRereads` where it reads a held token again.
struct GotoCell {
  std::uint32_t target;
  std::uint16_t enter;
  std::uint16_t site;
  std::uint32_t row;
  // For a list, `tail` is the state that would reduce the current turn.
  // Push the list if `back` is zero, else return that many frames down.
  // A kNoStack target takes its state from the stack.
  std::uint32_t tail = 0;
  std::uint32_t back = 0;
  static constexpr std::uint16_t kRereads = 0x8000;
};

// The gotos of a language, two words each: `target`, then `enter`, then
// `site` from the low bits up; then `row`, `back` on a byte, and `tail`.
struct GotoCells {
  const std::uint64_t* words;
  CURSIV_ALWAYS_INLINE constexpr GotoCell operator[](std::size_t at) const {
    const std::uint64_t word = words[2 * at];
    const std::uint64_t more = words[2 * at + 1];
    return {
        static_cast<std::uint32_t>(word),
        static_cast<std::uint16_t>(word >> 32),
        static_cast<std::uint16_t>(word >> 48),
        static_cast<std::uint32_t>(more),
        static_cast<std::uint32_t>(more >> 40),
        static_cast<std::uint32_t>(more >> 32) & 0xFF,
    };
  }
};

// The record of symbol `at` takes an entry through fuse row `row`.
struct Take {
  std::uint32_t at;
  std::uint32_t row;
};

// A reduction pops `size` stack frames and uses goto column `column`. With
// `bySite`, `records` indexes the records and fuse rows by call site.
struct Reduction {
  std::uint32_t column;
  std::uint32_t size;
  std::uint32_t records;
  std::uint32_t fuse;
  // With one site: its goto `to`, and where that state only reduces, the
  // cell `next` a held token takes there.
  std::uint32_t next;
  GotoCell to;
  bool bySite;
  // The range of symbols that take an entry.
  std::uint32_t first = 0, last = 0;
};

// The forms a reduction's step is written for.
enum : unsigned {
  // The production reads nothing.
  kReadsNothing = 1,
  // Every call site leads to one state; that state only reduces.
  kOneSite = 2,
  kThenReduces = 4,
  // The token read for the production's tests goes back to the text.
  kGivesBack = 8,
  // Its goto ends a turn of a list: at every site, at some.
  kStays = 16,
  kMayStay = 32,
  // Records of its symbols take an entry over.
  kTakes = 64,
  // A positive end test settles the trailing trivia for subsequent end tests.
  kSettlesEnd = 128,
  // Some call site leads to a state that reads a held token again.
  kMayReread = 256
};

// A kernel item completes lhs, whose production holds `frames` frames. Its
// tail counts the tokens left past symbol, or from the dot when no
// nonterminal follows it. kNever marks a cost outside the stored range.
struct KernelCost {
  static constexpr std::uint16_t kAccept = 0xFFFF;
  static constexpr std::uint16_t kNone = 0xFFFF;
  static constexpr std::uint16_t kNever = 0xFFFF;
  std::uint16_t lhs;
  std::uint16_t symbol;
  std::uint16_t frames;
  std::uint16_t tail;
  [[nodiscard]] static constexpr KernelCost of(std::uint64_t v) {
    return {static_cast<std::uint16_t>(v), static_cast<std::uint16_t>(v >> 16),
            static_cast<std::uint16_t>(v >> 32),
            static_cast<std::uint16_t>(v >> 48)};
  }
  [[nodiscard]] constexpr std::uint64_t packed() const {
    return std::uint64_t{lhs} | std::uint64_t{symbol} << 16 |
           std::uint64_t{frames} << 32 | std::uint64_t{tail} << 48;
  }
};

// Where the text of the token in hand reads as another terminal too, the run
// stops on the `count` arms from `first` on. At word `others` of the tie sets
// stand the bytes that begin the texts it shares with those terminals, the
// bytes they have second, the set of those terminals the automaton reads, then
// of those the matcher does.
struct TieCheck {
  std::uint32_t first;
  std::uint16_t count;
  std::uint16_t rereads;
  std::uint32_t others;
  static constexpr std::size_t kByteWords = 256 / 64;
  auto operator<=>(const TieCheck&) const = default;
};

// How a terminal is read: `matched`, the matcher entries that read its pattern
// and its literals, 0 for none; `walked`, whether the automaton alone reads one
// of them, told `late` bytes at most past its end.
struct TerminalForm {
  std::array<std::uint16_t, 3> matched{};
  std::uint8_t late = 0;
  bool walked = false;
};

struct Tables {
  // The language's code: its states, which read a text, and the scanner of
  // each set of `runSets`.
  Exit (*drive)(Machine&) = nullptr;
  // The same states over a machine that writes no tree, and over one that
  // writes a token the text does not hold as written.
  Exit (*explore)(Explorer&) = nullptr;
  Exit (*repair)(Repairer&) = nullptr;
  const RunScanner* runScanners = nullptr;
  // The arm proved ahead at the split the machine stopped at, null where the
  // language has none.
  Prediction (*predict)(Machine&) = nullptr;

  // The lexer's automaton. State 0 is dead and state 1 the start.
  const std::uint8_t* byteClass = nullptr;
  LexBlocks lexNext;
  std::span<const LexState> lexStates;
  std::uint16_t transition(std::uint32_t state, unsigned cls) const {
    return lexNext.at(state, cls);
  }
  // Per state, one past its set of `runSets`: the bytes that keep it in that
  // state. A set is 256 flags.
  const std::uint8_t* lexRun = nullptr;
  const std::uint8_t* runSets = nullptr;
  const LexResolution* resolutions = nullptr;
  // All accepting branches in each DFA accept set, ordered by terminal.
  const std::uint32_t* lexEndAt = nullptr;
  const LexAccept* lexEnds = nullptr;
  [[nodiscard]] std::span<const LexAccept> endings(std::uint16_t accept) const {
    return {lexEnds + lexEndAt[accept],
            lexEndAt[accept + 1] - lexEndAt[accept]};
  }
  // Per state, the offset of its counted list of successors in byte-class
  // order.
  const std::uint32_t* lexLeadAt = nullptr;
  const std::uint16_t* lexLeads = nullptr;
  // Per state, whether it reads on in a loop: the body of a token that waits
  // for its closer, where the mode in hand ends no token there; and the bytes
  // a token with such a body can begin with, 256 flags.
  const std::uint8_t* lexBodies = nullptr;
  const std::uint8_t* lexOpeners = nullptr;
  // The grammar's word class. Per byte: 0 where no word goes on with it, 1
  // where one does, 2 where the scalar it leads is to be read; then the
  // class's scalars past ASCII.
  const std::uint8_t* wordBytes = nullptr;
  const unicode::Range* wordRanges = nullptr;
  std::uint32_t wordRangeCount = 0;
  // The width of the next word character, zero outside the word class.
  CURSIV_ALWAYS_INLINE std::size_t word_width(const char* p,
                                              const char* limit) const {
    if (p == limit) return 0;
    const auto width = wordBytes[static_cast<unsigned char>(*p)];
    return width > 1 ? wide_word_width(p, limit) : width;
  }
  [[nodiscard]] std::size_t wide_word_width(const char* p,
                                            const char* limit) const;
  std::uint16_t lexClassCount = 0;

  // Per terminal, and one more for text no terminal reads: its standing among
  // the tokens and its rank, the lowest winning where several end together.
  // `terminalEntry`: its leaf's entry, `kNoElement` under a directive.
  const Trivia* terminalTrivia = nullptr;
  const std::uint8_t* terminalRank = nullptr;
  const std::uint16_t* terminalEntry = nullptr;
  std::uint16_t terminalCount = 0;
  // The terminals indentation makes, 0 where the language reads none, and
  // the set of `terminalSets` of the one that ends a line and its copies.
  std::uint16_t indentTerminal = 0;
  std::uint16_t dedentTerminal = 0;
  std::uint16_t lines = kNoToken;
  // Whether the stack alone tells how the text reads on: neither indentation
  // nor brackets that mute line ends count.
  bool stackTellsAll = false;
  // Per byte, nonzero where trivia or the line's terminal may read it first
  // past a line's blanks; null where the language reads no indentation.
  const std::uint8_t* lineLeads = nullptr;
  // For elections, null where no text has several readings. Per reduction, its
  // production.
  const std::uint32_t* productions = nullptr;
  // Production `p` reads the symbols from `symbolAt[p]` on: a terminal, or a
  // nonterminal numbered past them over the production it takes where nothing
  // is read, else `kNoProduction`. Per state, the symbol read, where some
  // production may leave one out.
  const std::uint32_t* symbolAt = nullptr;
  const std::uint64_t* symbolWord = nullptr;
  const std::uint32_t* enteredBy = nullptr;
  [[nodiscard]] std::uint32_t productionSize(std::uint32_t p) const {
    return symbolAt[p + 1] - symbolAt[p];
  }
  // Each production's rank << `kOrderShift`, with marks: a turn over a
  // left-recursive or folded prefix, a member of a left recursion, the turn
  // that reads that prefix, the base of its fold, and a symbol a turn may read
  // another nonterminal after.
  static constexpr std::uint32_t kTurn = 1, kLeftRecursive = 2,
                                 kReadsPrefix = 4, kBeforeRule = 8;
  static constexpr unsigned kOrderShift = 4;
  const std::uint32_t* productionOrder = nullptr;
  // Lists begin with their length. Each block holds up to 16 productions
  // or child block offsets; word 0 gives the shift for the outermost block.
  static constexpr unsigned unitBits = 4;
  const std::uint32_t* unitWord = nullptr;
  std::uint32_t unitProduction(std::uint32_t list, std::uint32_t level) const {
    constexpr auto mask = (1u << unitBits) - 1;
    auto block = list + 1;
    for (auto shift = unitWord[0]; shift; shift -= unitBits)
      block = unitWord[block + ((level >> shift) & mask)];
    return unitWord[block + (level & mask)];
  }
  // Per production, the symbol it reduces to.
  const std::uint32_t* productionSymbol = nullptr;
  // Per state, its sorted (symbol, unit production list) pairs, those of number
  // zero being none. Cache a row and symbol together, including searches that
  // found no list.
  const std::uint32_t* derivationOf = nullptr;
  const std::uint32_t* derivationAt = nullptr;
  const std::uint64_t* derivationWord = nullptr;
  struct Hop {
    std::uint32_t row, symbol, list;
  };
  using HopCache = std::array<Hop, 64>;
  std::uint32_t derivation(HopCache& hops, std::uint32_t from,
                           std::uint32_t production,
                           std::uint16_t terminal) const {
    if (!derivationOf || !derivationOf[from]) return 0;
    const auto row = derivationOf[from];
    const auto symbol =
        production == kNoProduction ? terminal : productionSymbol[production];
    auto& hit = hops[(row + symbol) % hops.size()];
    if (hit.row == row && hit.symbol == symbol) return hit.list;
    const auto* end = derivationWord + derivationAt[row + 1];
    const auto* begin = derivationWord + derivationAt[row];
    const auto* at = std::lower_bound(begin, end, std::uint64_t{symbol} << 32);
    hit = {row, symbol,
           at != end && (*at >> 32) == symbol ? static_cast<std::uint32_t>(*at)
                                              : 0};
    return hit.list;
  }
  // Per state, the one production that reduces the symbol read into it;
  // `kNoProduction` where several may.
  const std::uint32_t* soleOf = nullptr;
  // The set of `terminalSets` of the trivia whose line ends end a line.
  std::uint16_t newlineIn = 0;
  // Per terminal, its place where terminals are listed for a reader: the
  // named ones, then the tokens written in the rules.
  const std::uint16_t* terminalOrder = nullptr;
  // Whether some terminal is kept beside the tree: the states then write
  // what waits before each token they shift.
  bool hides = false;
  // Sets of terminals, a set being `followWords` words; per state, the set of
  // those it has an action for.
  const std::uint64_t* terminalSets = nullptr;
  const std::uint16_t* followOf = nullptr;
  std::uint32_t followWords = 0;
  // Per state, its list of `insertWord`: list `k` runs from `insertAt[k]` to
  // `insertAt[k + 1]`. A repair inserts the terminals of `followOf` but the end
  // of input in that order.
  const std::uint32_t* insertOf = nullptr;
  const std::uint32_t* insertAt = nullptr;
  const std::uint16_t* insertWord = nullptr;
  // What the fewest tokens that complete a stack are read from: per state, its
  // kernel's `KernelCost` items; per nonterminal a kernel item reads, those it
  // begins with that complete it (`nonterminal | tokens << 16`); its `yields`.
  const std::uint16_t* kernelOf = nullptr;
  const std::uint32_t* kernelAt = nullptr;
  const std::uint64_t* kernels = nullptr;
  const std::uint32_t* cornerAt = nullptr;
  const std::uint32_t* corners = nullptr;
  const std::uint16_t* yields = nullptr;
  // Per state, the mode it reads in, `kNoToken` where it reads no token; per
  // mode, how its states read a token, null where none reads in it.
  const std::uint16_t* stateMode = nullptr;
  std::span<const LexMode> modes;
  // The bytes some mode drops before a token: 256 flags.
  const std::uint8_t* skipBytes = nullptr;
  // Per mode a state reads in, the mode the text of a fault there is read in.
  std::span<const std::uint16_t> modeFault;
  // The monitors gap tests read.
  const TextMonitor* monitors = nullptr;
  // The matcher's automaton: null where no terminal needs it.
  const MatchTables* match = nullptr;
  const TerminalForm* forms = nullptr;

  // The words of set `set` of `terminalSets`, and whether it holds `terminal`.
  [[nodiscard]] const std::uint64_t* setOf(std::uint32_t set) const {
    return terminalSets + std::size_t{set} * followWords;
  }
  [[nodiscard]] bool inSet(std::uint32_t set, std::uint16_t terminal) const {
    return ((setOf(set)[terminal / 64] >> (terminal % 64)) & 1) != 0;
  }
};

}  // namespace cursiv::engine
