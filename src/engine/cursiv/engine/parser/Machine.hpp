// One parse under way: the text, the stack and the tape, as the generated
// code of a language drives them. Everything a token costs is inline here.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/text/ByteLanes.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

// A step over machine `M`: what a run does at `p` with the token in hand,
// going on by a tail call. `at` is the cell an action takes or the record a
// reduction left; a step that enters the state on top reads none.
template <class M>
using State = CURSIV_PRESERVE_NONE Exit(M&, const char* p, NodeCount at, const char* tokenEnd,
                                        std::uint64_t tokenHead);

// One symbol on the stack: the state reached, and where its records begin.
struct Frame {
  std::uint32_t state;
  NodeCount open;
};

// A token as a function hands it back, in two registers: where its text
// ends, which the next token is read from, then the rest.
struct Token {
  const char* end;
  // The low bits carry the terminal and flags. A compact tie leaves the start in the high half.
  std::uint64_t head;

  [[nodiscard]] std::uint16_t terminal() const {
    return static_cast<std::uint16_t>(head);
  }
  [[nodiscard]] TextOffset begin(const Machine& m, bool matching = true) const;
  static constexpr std::uint64_t kWide = std::uint64_t{1} << 16;
  static constexpr unsigned kGroupShift = 21;
  static constexpr unsigned kGroupMask = (1u << (32 - kGroupShift)) - 1;
  [[nodiscard]] bool hasGroup() const {
    return (head & (kWide | std::uint64_t{kGroupMask} << kGroupShift)) != 0;
  }
};

// A mixed terminal matched its literal branch.
inline constexpr std::uint64_t kLiteralBranch = std::uint64_t{1} << 17;
// This reading has settled the token's spelling, including an explicit end.
inline constexpr std::uint64_t kTold = std::uint64_t{1} << 18;
// The line's indentation uses a different blank at an open level.
inline constexpr std::uint64_t kMixedIndent = std::uint64_t{1} << 19;

// A repair read this source token as a terminal its bytes may not spell.
inline constexpr std::uint64_t kReplaced = std::uint64_t{1} << 20;

CURSIV_ALWAYS_INLINE inline Token token(TextOffset begin, const char* end,
                                        std::uint16_t terminal) {
  return {end, terminal | std::uint64_t{begin} << 32};
}
// A trivia a reader read, which `Machine::read_slow` keeps if it is hidden.
CURSIV_ALWAYS_INLINE inline Token trivia_token(TextOffset begin, const char* end,
                                               std::uint16_t terminal) {
  return {end, kLexTrivia | std::uint64_t{terminal} << 16 | std::uint64_t{begin} << 32};
}

// Where a reading stands in the indentation: its innermost level, and the
// brackets it stands in, 0 for none (`Machine::Levels::brackets`).
struct Indented {
  std::uint32_t level = 0;
  std::uint32_t bracket = 0;
  // Whether a line end is a blank here: the innermost bracket mutes it.
  bool muted() const { return (bracket & 1) != 0; }
  friend bool operator==(const Indented&, const Indented&) = default;
};

CURSIV_ALWAYS_INLINE inline unsigned byte_at(const char* p) {
  return static_cast<unsigned char>(*p);
}

// Whether the `N` bytes at `p`, with the bits of `bits` set, are `lower`.
template <std::size_t N>
CURSIV_ALWAYS_INLINE inline bool folded_equal(const char* p, const char* lower, const char* bits) {
  using Word = std::conditional_t<N == 8, std::uint64_t,
                                  std::conditional_t<N == 4, std::uint32_t, std::uint16_t>>;
  static_assert(N == sizeof(Word));
  Word text, want, set;
  std::memcpy(&text, p, N);
  std::memcpy(&want, lower, N);
  std::memcpy(&set, bits, N);
  return (text | set) == want;
}

#if defined(__SSE2__) || defined(__wasm_simd128__)
using detail::LaneWord;
using detail::lane_bits;
using detail::load_lanes;
using SignedLanes = std::int8_t __attribute__((vector_size(16)));

// The low byte of `b` in every lane; under GCC, a load from a table through
// a pointer the compiler cannot follow.
CURSIV_ALWAYS_INLINE inline LaneWord splat(unsigned b) {
#if defined(__GNUC__) && !defined(__clang__) && defined(__SSE2__)
  alignas(16) static constexpr auto kSplats = [] {
    std::array<LaneWord, 256> splats{};
    for (unsigned c = 0; c < splats.size(); ++c)
      splats[c] = LaneWord{} + static_cast<std::uint8_t>(c);
    return splats;
  }();
  const LaneWord* splats = kSplats.data();
  asm("" : "+r"(splats));
  return splats[b & 0xff];
#else
  return LaneWord{} + static_cast<std::uint8_t>(b);
#endif
}

// The lanes in [lo, hi] once masked, for ASCII bounds: the interval is
// biased to end at the greatest signed byte.
CURSIV_ALWAYS_INLINE inline LaneWord lanes_in(LaneWord w, unsigned lo, unsigned hi,
                                               unsigned mask = 0x7f) {
  if (mask != 0x7f) w &= splat(mask | 0x80);
  if (lo == hi) return w == splat(lo);
  w += splat(127 - hi);
  return std::bit_cast<SignedLanes>(w) > std::bit_cast<SignedLanes>(splat(126 - (hi - lo)));
}

// Index of the first flagged lane, or the full width.
CURSIV_ALWAYS_INLINE inline unsigned first_lane(LaneWord marked) {
  return std::countr_zero(lane_bits(marked) | (1u << sizeof(LaneWord)));
}

#if defined(__SSSE3__)
// For each ASCII byte, the low nibble selects a mask and the high nibble its bit.
CURSIV_ALWAYS_INLINE inline unsigned leading_ascii(LaneWord w, LaneWord masks) {
  using Chars = char __attribute__((vector_size(16)));
  using Words = std::uint16_t __attribute__((vector_size(16)));
  constexpr LaneWord bits{1, 2, 4, 8, 16, 32, 64, 128};
  const LaneWord high = std::bit_cast<LaneWord>(std::bit_cast<Words>(w) >> 4) & 15;
  const auto mask = __builtin_ia32_pshufb128(std::bit_cast<Chars>(masks), std::bit_cast<Chars>(w));
  const auto bit = __builtin_ia32_pshufb128(std::bit_cast<Chars>(bits), std::bit_cast<Chars>(high));
  return first_lane(std::bit_cast<LaneWord>((mask & bit) == 0));
}
#endif

// SIMD comparisons already exclude non-ASCII bytes; bit 16 ends a full run.
CURSIV_ALWAYS_INLINE inline unsigned leading_members(LaneWord admitted, LaneWord) {
  return std::countr_one(lane_bits(admitted));
}
#else
using LaneWord = std::uint64_t;
inline constexpr std::uint64_t kLaneOnes = 0x0101010101010101ull;
inline constexpr std::uint64_t kLaneHighs = 0x8080808080808080ull;

// Eight bytes of text as eight lanes, the first byte lowest.
CURSIV_ALWAYS_INLINE inline std::uint64_t load_lanes(const char* p) {
  std::uint64_t word;
  std::memcpy(&word, p, 8);
  if constexpr (std::endian::native == std::endian::big)
    word = __builtin_bswap64(word);
  return word;
}

// The high bit of every lane of `word` whose byte, under `mask`, is in
// `[lo, hi]`: seven-bit lanes, so no sum carries into its neighbour. A byte
// past ASCII is told apart by its own high bit, which the caller reads.
CURSIV_ALWAYS_INLINE inline std::uint64_t lanes_in(std::uint64_t word,
                                                  unsigned lo, unsigned hi,
                                                  unsigned mask = 0x7f) {
  const std::uint64_t lanes = word & (kLaneOnes * mask);
  if (lo == hi) return ~((lanes ^ (kLaneOnes * lo)) + kLaneOnes * 0x7fu);
  if (lo == 0) return ~(lanes + kLaneOnes * (0x7fu - hi));
  if (hi == 0x7f) return lanes + kLaneOnes * (0x80u - lo);
  return (lanes + kLaneOnes * (0x80u - lo)) ^ (lanes + kLaneOnes * (0x7fu - hi));
}

CURSIV_ALWAYS_INLINE inline unsigned first_lane(LaneWord marked) {
  return std::countr_zero(marked & kLaneHighs) / 8;
}

CURSIV_ALWAYS_INLINE inline unsigned leading_members(LaneWord admitted, LaneWord bytes) {
  return first_lane(~admitted | bytes);
}
#endif

// The end of the run of the bytes flagged in `in`, read from `p`.
CURSIV_ALWAYS_INLINE inline const char* scan_run(const std::uint8_t* in, const char* p,
                                                 const char* end) {
  while (p < end && in[byte_at(p)] != 0) ++p;
  return p;
}
// The same a register at a time: `leading` counts the lanes that lead in the
// run. Where they stop short the run ends if `Whole`, else the flags tell.
template <bool Whole, class Leading>
CURSIV_ALWAYS_INLINE inline const char* scan_run(const std::uint8_t* in, const char* p,
                                                 const char* end, Leading leading) {
  while (end - p >= static_cast<std::ptrdiff_t>(sizeof(LaneWord))) {
    const unsigned n = leading(load_lanes(p));
    p += n;
    if (n == sizeof(LaneWord)) continue;
    if (Whole || in[byte_at(p)] == 0) return p;
    ++p;
  }
  return scan_run(in, p, end);
}

// The text read between two reads of a watched stop: about a millisecond of
// lexing.
inline constexpr std::ptrdiff_t kWatchedBytes = std::ptrdiff_t{1} << 20;

// How far the lexer's automaton reads past the last end it could give before
// what it reads is noted, and how far apart the notes stand.
inline constexpr std::ptrdiff_t kQuietSpan = 64;

// The run the lexer's automaton reads a byte at a time before it calls the
// run's scanner.
inline constexpr std::ptrdiff_t kShortRun = 16;

// The real tokens a reading takes past its last edit before a repair holds,
// or past a reading that fell before that one is let go.
inline constexpr std::uint8_t kValidateShifts = 3;

// A stretch's mode, state and start: see `Machine::stretches`.
inline constexpr std::uint32_t kUnmatched = kNoToken - 1;
inline constexpr std::uint32_t kMatchState = kNoToken - 2;
inline constexpr std::uint32_t kMatched = kNoToken - 3;
constexpr std::uint64_t stretch_place(std::uint32_t mode, std::uint32_t state, TextOffset at) {
  return std::uint64_t{mode} << 48 | std::uint64_t{state} << 32 | at;
}

// Byte work available to a lexical repair, shared with its deferred guards.
struct LexWork {
  std::uint64_t limit, read = 0;
  bool cut = false;
  bool spend(std::uint64_t n = 1) {
    read += n;
    if (read > limit) cut = true;
    return !cut;
  }
};

struct Machine {
  // Completion keeps a predicate that inspected the cut with the reading that
  // asked it: where it reads on from, where its gap begins, its token.
  using Predicate = bool (*)(Machine&, const char*, const char*, Token, Indented);
  struct CaretTests {
    virtual bool test(Predicate predicate, const char* p, const char* gap, Token tok,
                      Indented indent) = 0;
    std::uint32_t chain = 0;
  };
  Machine(const Tables& tables, std::string_view text, CstRun& tape,
          const CancellationToken& stop, CaretTests* tests = nullptr)
      : t(tables),
        src(text.data()),
        end(text.data() + text.size()),
        mark(stop.stop_possible() ? src : end),
        tape(tape),
        stop(stop),
        at(text.data()),
        _caretTests(tests) {
    push(0, 0);
  }

  // A run goes on from one token to the next without coming back, and is
  // told nothing of what it derives.
  static constexpr bool kSteps = false;
  // The machine whose text the lexers read.
  CURSIV_ALWAYS_INLINE Machine& lexing() { return *this; }
  // The frames of a production popped: where its records begin.
  CURSIV_ALWAYS_INLINE NodeCount pop(std::uint32_t count, std::uint32_t = 0) {
    top -= count;
    return top->open;
  }
  // The state at a depth below the top, or none beyond the stack.
  CURSIV_ALWAYS_INLINE std::uint32_t under(std::uint32_t depth = 0) const {
    return !depth || depth < static_cast<std::size_t>(top - frames) ? (top - depth)[-1].state : ~std::uint32_t{};
  }
  // Where the records of a production that read nothing begin.
  CURSIV_ALWAYS_INLINE NodeCount here(std::uint32_t) const { return tape.records(); }
  // A run stopped after a token it shifted: it goes on from the state on
  // top, to read the next one.
  CURSIV_ALWAYS_INLINE Exit shifted() {
    resume = 2 * under();
    return Exit::shifted;
  }

  // Room for what one step of the states writes: a frame, a record, or both.
  // A step without it makes it out of line, then is taken again.
  CURSIV_ALWAYS_INLINE bool roomy(bool frame, bool record) const {
    return (!frame || top != limit) && (!record || tape.room());
  }
  [[gnu::cold]] CURSIV_NOINLINE void make_room() {
    if (top == limit) grow();
    if (!tape.room()) tape.makeRoom(tape.records() + 1);
  }
  // Whether no hidden trivia waits to be written.
  CURSIV_ALWAYS_INLINE bool flushed() const { return pending.empty(); }

  // Pushes a frame after `roomy`; derivation arguments serve graph readings.
  CURSIV_ALWAYS_INLINE void push(std::uint32_t state, NodeCount open,
                                 Token = {nullptr, 0}) {
    *top++ = {state, open};
  }

  // Lets go of the token read after `from`: the trivia kept since then is
  // read again with it, by the state that reads it next.
  void forget(const char* from) {
    const auto at = static_cast<TextOffset>(from - src);
    std::erase_if(pending, [&](const Hidden& x) {
      return x.begin >= at && x.entry != kSkippedElement;
    });
    before_leaf(at);
  }

  // Whether `p` begins a line.
  [[nodiscard]] bool line_start(const char* p) const {
    return p == src || p[-1] == '\n' || p[-1] == '\r';
  }
  // The token indentation makes at line start `p` for a reading at `at`: an
  // indent over the blanks, a dedent with no text, text no terminal reads
  // where the blanks match no level; none where they match its own, or end
  // the line.
  // The muted levels the line closes are let go from `at`.
  [[nodiscard]] Token indentation(const char* p, Indented& at);
  // Whether the first token `mode` reads from line start `p`, past trivia, is
  // the line's terminal, after `indentation` read the line's blanks: a byte
  // past them that neither trivia nor that terminal reads begins content.
  [[nodiscard]] bool first_ends_line(const char* p, std::uint16_t mode) {
    const char* const q = lineBlanks.data() + lineBlanks.size();
    return t.lineLeads != nullptr &&
           (q == end || t.lineLeads[byte_at(q)] != 0) &&
           walks_to_line(p, mode);
  }
  [[gnu::cold]] [[nodiscard]] bool walks_to_line(const char* p, std::uint16_t mode);
  // The token in hand read from `p`, or an empty line terminal before it
  // where the gap holds a line end inside a trivia the grammar names and
  // state `state` reads that terminal as it reads a line end standing there.
  [[nodiscard]] Token line_in_trivia(const char* p, Token tok, std::uint32_t state, Indented at);
  // A reading past the shift of indent `tok`, one with no text repeating the
  // level it stands in, or past a dedent.
  void indent(Indented& at, Token tok, bool muted = false);
  void dedent(Indented& at) const {
    if (at.level != 0) at.level = levels[at.level].outer;
  }
  // A reading past the shift of a bracket that opens, line ends blanks
  // inside it where it `mutes`, or of one that closes.
  CURSIV_ALWAYS_INLINE void open_bracket(Indented& at, bool mutes) {
    at.bracket = levels.inner(at.bracket, mutes);
  }
  void close_bracket(Indented& at) const {
    if (at.bracket != 0) at.bracket = levels.outer(at.bracket);
  }

  // The number of records after writing pending trivia.
  CURSIV_ALWAYS_INLINE NodeCount settle() {
    if (!pending.empty()) [[unlikely]] return flush();
    return tape.records();
  }

  // A token's leaf: where it stands.
  template <bool kMatching = true>
  CURSIV_ALWAYS_INLINE NodeCount leaf(std::uint32_t entry, Token token) {
    const NodeCount open = tape.records();
    tape.leaf<true>(token.begin(*this, kMatching), static_cast<TextOffset>(token.end - src), entry);
    return open;
  }
  // A token's leaf and frame.
  template <bool kMatching = true>
  CURSIV_ALWAYS_INLINE void shift(std::uint32_t state, std::uint32_t entry, Token token) {
    push(state, leaf<kMatching>(entry, token));
  }

  // Close the records since `open`, fusing a lone record in place.
  // An empty record stands at the lookahead after pending trivia.
  template <unsigned Shapes, class Fuse = std::nullptr_t>
  CURSIV_ALWAYS_INLINE NodeCount close(NodeCount open, std::uint32_t entry,
                                       [[maybe_unused]] const char* at,
                                       [[maybe_unused]] Fuse&& fuse = nullptr) {
    const NodeCount records = tape.records();
    const NodeCount count = records - open;
    if constexpr ((Shapes & kRecordEmpty) != 0) {
      if (Shapes == kRecordEmpty || count == 0) {
        const NodeCount stands = settle();
        auto here = static_cast<TextOffset>(at - src);
        if (stands != 0) here = std::max(here, tape.at(stands - 1).end);
        tape.leaf(here, here, entry);
        return stands;
      }
    }
    CstNode& last = tape.at(records - 1);
    if constexpr ((Shapes & kRecordLone) != 0) {
      if ((Shapes & kRecordSeveral) == 0 || last.subtreeSize == count) {
        last.setElement(fuse(last.element()));
        return open;
      }
    }
    tape.close<true>(tape.at(open).begin, last.end, count + 1, entry);
    return open;
  }

  // The one record of symbol `at` among the `size` just popped takes an
  // entry over, as `fuse` composes the two: the last record written, or the
  // one that ends before the next symbol, trivia between them.
  template <class Fuse>
  CURSIV_ALWAYS_INLINE void take(std::uint32_t at, std::uint32_t size, Fuse&& fuse) {
    NodeCount last = tape.records() - 1;
    if (at + 1 != size) {
      last = top[at + 1].open - 1;
      while (last + 1 - tape.at(last).subtreeSize != top[at].open) --last;
    }
    CstNode& record = tape.at(last);
    record.setElement(fuse(record.element()));
  }

  // Hidden trivia read before the next token, kept as it will be written;
  // with `kSkippedElement` for entry, text a repair skipped.
  CURSIV_ALWAYS_INLINE void hide(TextOffset begin, const char* until, std::uint32_t entry) {
    const Hidden value{begin, static_cast<TextOffset>(until - src), entry};
    if (pending.size() != pending.capacity()) [[likely]]
      pending.push_back(value);
    else
      more_hidden(value);
  }

  // The text is read: the last record written is the root, and the trivia
  // after the last token follows it. The root holds the text skipped around
  // it; one that read nothing else stands at the end of the text.
  void accept();

  // Write pending trivia before frames that start there and return the new record count.
  NodeCount flush();
  // Doubles the stack. A popped frame is read once more after the pop, so
  // the room past the top is kept.
  void grow();
  CURSIV_ALWAYS_INLINE bool word_at(const char* p) const { return t.word_width(p, end) != 0; }
  // Whether a line ends between `from` and `to` for a reading at `at`: none
  // does where a bracket mutes line ends.
  [[nodiscard]] bool line_between(const char* from, const char* to, Indented at) const {
    if (at.muted()) return false;
    while (from != to) {
      const char* const edge = watched(from, to);
      for (; from != edge; ++from)
        if (*from == '\n' || *from == '\r') return true;
    }
    return false;
  }
  // Whether the text from `from` up to `to` reads as monitor `monitor`
  // reads: all of it with `whole`, else some part of it.
  [[nodiscard]] bool gap_reads(std::uint32_t monitor, const char* from, const char* to,
                               bool whole) const;
  // The text read up to `to`, which reads as `ending`: the failed walks and
  // the conditions read of the text as it ended before are let go.
  void read_to(const char* to, std::uint16_t ending);
  // Read a token shared by alternatives at the same position in this input window.
  Token lookahead_token(const char* p, std::uint16_t mode);
  // Whether the conditions of list `list` hold on the text from `p` on.
  [[nodiscard]] bool settles(std::uint32_t list, const char* p, LexWork* work = nullptr);
  CURSIV_ALWAYS_INLINE bool allows(LexTest test, std::uint8_t back, std::uint16_t waits,
                                   const char* q, LexWork* work = nullptr) {
    if (test == LexTest::eof) return observe_end(q == end);
    if (test != LexTest::word) return test != LexTest::waits || settles(waits, q, work);
    const char* const at = q - back;
    if (observe_end(at == end)) return true;
    if (end - at < 4) {
      const auto lead = static_cast<std::uint8_t>(*at);
      observe_end(t.wordBytes[lead] > 1 && end - at < std::countl_one(lead));
    }
    return !word_at(at);
  }
  // Whether this terminal accepts exactly the source bytes of a committed repair.
  [[nodiscard]] bool spells(Token token);
  // Of the readings of `lexWin` word `word` for terminals that end at `q`,
  // the first whose test holds: a plain terminal as one that asks nothing,
  // one the matcher reads as its caller's to read; one of `kNoToken` where
  // none holds.
  [[nodiscard]] CURSIV_ALWAYS_INLINE LexResolution reading(std::uint16_t word, const char* q,
                                                         LexWork* work = nullptr) {
    while (word != kWinNone) {
      if (word < kWinNone) return {word};
      const LexResolution& r = t.resolutions[word & ~kWinResolved];
      if (allows(r.test, r.back, r.waits, q, work)) return r;
      word = r.otherwise;
    }
    return {};
  }
  // Where the matcher reads the terminal of entry `entry` from `begin` to: its
  // furthest end, or `exact` when requested. Null when no such match exists.
  [[nodiscard]] const char* match(std::uint32_t entry, const char* begin, const char* exact = nullptr);
  // Whether the states of a condition, from `state` on, read the text past
  // `from`, where the last token ended at indentation `indented`: all the
  // condition names, whatever follows. Its first token is `tok`, the one
  // that comes: one that reads less of its text reads none of it.
  [[nodiscard]] bool reads(std::uint32_t state, const char* from, Token tok, Indented indented);
  // Whether `tok` is the line's terminal or a copy of it with no text, which
  // stands for a line end a trivia carried, read where the gap's last byte ends.
  [[nodiscard]] bool carried_line(Token tok) const {
    const TextOffset at = tok.begin(*this);
    return src + at == tok.end && at != 0 && t.lines != kNoToken &&
           tok.terminal() < t.terminalCount && t.inSet(t.lines, tok.terminal());
  }
  [[nodiscard]] Token line_at(const char* at, std::uint32_t mode) {
    return walk(at - 1, mode, t.transition(1, t.byteClass['\n']), at);
  }
  // The set of terminals ending together that the text of `tok` leads to.
  [[nodiscard]] std::uint32_t ending(Token tok) const;
  // Whether the text of `tok`, not told yet, is also read as the other
  // terminals of tie `tie`: all end where it ends.
  [[nodiscard]] bool tied(Token tok, std::uint32_t tie) const;
  // Whether the matcher allowed this terminal, or the reading used the DFA alone.
  [[nodiscard]] bool reads_tied(Token tok, std::uint16_t terminal) const;
  // The rank of `tok` as its text reads: a terminal ranks as a literal
  // where a branch of it that reads one literal read it.
  [[nodiscard]] std::uint8_t rank(std::uint16_t terminal, bool literal) const {
    return t.terminalRank[terminal] & ~static_cast<unsigned>(literal);
  }
  [[nodiscard]] std::uint8_t rank(Token tok) const {
    return rank(tok.terminal(), (tok.head & kLiteralBranch) != 0);
  }
  [[nodiscard]] Token as_tied(Token tok, std::uint16_t terminal, bool mixed) const {
    const bool literal = mixed && !(rank(tok) & 1);
    tok.head = (std::uint64_t{tok.begin(*this)} << 32) | terminal | kTold | (literal ? kLiteralBranch : 0);
    return tok;
  }
  // Whether the terminal's own mode reads the same span at the same rank.
  [[nodiscard]] bool reads_as(Token tok, std::uint32_t mode, std::uint16_t terminal);
  // Whether an arm of tied terminal `terminal` takes `tok`, as `t.tied` reads it.
  [[nodiscard]] bool takes_tied(Token tok, std::uint16_t terminal);

  // The lexer begins no token past `mark` without reading the stop there,
  // which throws `OperationCancelled`, and moving the mark on.
  void watch(const char* at);
  // How far a reader of the text from `at` up to `to` goes on before it reads
  // the stop: all of it within a stretch, else a stretch, the stop read first.
  [[nodiscard]] const char* watched(const char* at, const char* to) const {
    if (to - at <= kWatchedBytes) return to;
    throwIfCancelled(stop);
    return at + kWatchedBytes;
  }
  // The end of the run of set `run` from `p` on, read by its scanner with
  // the stop watched on the way; a known run of the set it meets is joined.
  [[nodiscard]] const char* run_on(std::uint32_t run, const char* p);
  // Resume a generated reader at a watched stop or an opening that needs the
  // DFA. At the end of the text or past it, the token is the end.
  Token read_slow(Token x, unsigned mode, bool keep, Reader lex);
  // The longest token at `begin` among the terminals of `mode`, read by the
  // lexer's automaton from where it stands: in `state` at `q`, past the plain
  // end of `terminal` at `last` it read, if any; state 1 at `begin` is the
  // start. Text none of the terminals reads is the terminal past the last one.
  // With `kMatching`, the matcher reads the terminals whose first bytes it
  // meets; without, the walk goes on with it there.
  template <bool kMatching = false>
  [[nodiscard]] Token walk(const char* begin, std::uint32_t mode, std::uint32_t state,
                           const char* q, const char* last = nullptr,
                           std::uint16_t terminal = kNoToken) {
    if (last == nullptr) {
      last = begin;
      terminal = t.terminalCount;
    }
    return walk_from<kMatching>(begin, mode, state, q, {last, terminal, last, last, false, false});
  }
  // What a walk holds as it goes: the token it reads so far, where an end
  // was last offered and where it has been quiet since, whether the token is
  // a keyword, and whether only tests name it.
  struct Held {
    const char* last;
    std::uint16_t terminal;
    const char* offered;
    const char* quietSince;
    bool keyword;
    bool named;
    bool literal = false;
  };
  // An end a reading read past: the token that ends furthest wins, then one
  // the parse reads over one only tests name, then the terminal of lowest
  // rank, then the one found last, which a test let through; such an end may
  // stand before an earlier one. A keyword wins over trivia that begins with
  // it and reads on.
  enum class Offer { skipped, tied, better };
  CURSIV_ALWAYS_INLINE Offer offer(Held& held, const LexResolution& r, const char* q) {
    if (r.token == kNoToken || (held.keyword && t.terminalTrivia[r.token] != Trivia::none) ||
        (r.named && held.terminal != t.terminalCount &&
         t.terminalTrivia[held.terminal] != Trivia::none))
      return Offer::skipped;
    held.offered = held.quietSince = q;
    const char* const at = q - r.back;
    if (at < held.last && !(r.keyword && t.terminalTrivia[held.terminal] != Trivia::none))
      return Offer::skipped;
    Offer result = Offer::better;
    if (at == held.last) {
      if (held.terminal == t.terminalCount) return Offer::skipped;
      if (held.named != r.named) {
        if (r.named) return Offer::skipped;
      } else {
        const auto next = rank(r.token, r.literal), previous = rank(held.terminal, held.literal);
        if (next > previous) return Offer::skipped;
        if (next == previous) result = Offer::tied;
      }
    }
    held.literal = r.literal;
    held.named = r.named;
    held.terminal = r.token;
    held.last = at;
    held.keyword |= r.keyword;
    return result;
  }
  template <bool kMatching>
  [[nodiscard]] Token walk_from(const char* begin, std::uint32_t mode, std::uint32_t state,
                                const char* q, Held held);

  struct Hidden {
    TextOffset begin;
    TextOffset end;
    std::uint32_t entry;
  };
  // The write that grows `pending`, out of the lexers.
  [[gnu::cold]] CURSIV_NOINLINE void more_hidden(Hidden value) {
    pending.push_back(value);
  }

  // Empty children of a left recursion are read once at its opening. Each
  // turn writes its copies, placed ahead of the operand when the tree closes.
  void capture_prefix(NodeCount open);
  void recall_prefix(NodeCount open, std::uint32_t depth);
  void place_records();
  // Text written or read again from `begin` may stand before an empty
  // record's lookahead anchor.
  CURSIV_ALWAYS_INLINE void before_leaf(TextOffset begin) {
    if (!tape.empty() && begin < tape.at(tape.records() - 1).end) [[unlikely]]
      disordered = true;
  }
  struct Prefixes {
    struct Capture { std::size_t level, previous, begin; NodeCount open, count; };
    struct Recall { NodeCount open, from, count; std::size_t source; };
    std::vector<CstNode> records;
    std::vector<std::size_t> levels;
    std::vector<Capture> captures;
    std::vector<Recall> recalls;
  };
  std::unique_ptr<Prefixes> prefixes;

  // The machine as a run sets out: what `rewind` puts back to read the text
  // from there again. One made new stands at the start of the text.
  struct Checkpoint {
    std::vector<Frame> frames{{0, 0}};
    // The id and word of the one record of each stacked symbol that has one:
    // a later reduction may write over that word in place.
    std::vector<std::pair<NodeCount, std::uint32_t>> words;
    std::vector<Hidden> pending;
    std::vector<std::uint32_t> plan;
    std::size_t planned = 0;
    NodeCount records = 0;
    std::size_t captures = 0, recalls = 0;
    TextOffset at = 0;
    TextOffset triviaEnd = 0;
    Token tok{nullptr, 0};
    std::uint32_t resume = 0;
    Indented indented{};
  };
  // `made` holds the checkpoint before: the frames standing since are kept,
  // with their words.
  void checkpoint(Checkpoint& made) const;
  void rewind(const Checkpoint& to);
  // How many frames from the bottom stand as they did when `records` records
  // were written: those below the frame that spans them.
  [[nodiscard]] std::size_t standing(NodeCount records) const;

  // A stretch of the automaton's walk that gave no token: `state`, entered
  // at `lo` and left at `hi`.
  struct Quiet {
    std::uint32_t state;
    TextOffset lo;
    TextOffset hi;
  };

  const Tables& t;
  const char* src;
  const char* end;
  const char* mark;
  CstRun& tape;
  const CancellationToken& stop;
  // The stack: `small` until a parse nests deeper, then `wide`.
  static constexpr std::size_t kSmallStack = 64;
  Frame* frames = small;
  Frame* top = small;
  Frame* limit = small + kSmallStack;
  // Hidden trivia read and not yet written.
  std::vector<Hidden> pending;
  TextOffset triviaEnd = 0;
  std::unique_ptr<Frame[]> wide;
  // Known ends by mode, state and start, each with what its reading saw past
  // itself: the cut and the scanners' reach. Reserved modes hold the matcher's
  // tokens and failed calls, its suffixes (start means failure), and byte runs.
  struct Stretch { TextOffset end; bool atCut = false; TextOffset reach = 0; };
  std::map<std::uint64_t, Stretch> stretches;
  // Whether a walk noted a stretch it read in vain. Failed walks sort before
  // the reserved modes, the lowest `kMatched`.
  [[nodiscard]] bool noted() const {
    return !stretches.empty() && stretches.begin()->first >> 48 < kMatched;
  }
  // Replays what a known stretch's reading saw past itself.
  const Stretch& recall(const Stretch& known) {
    observe_end(known.atCut);
    scanReach = std::max(scanReach, known.reach);
    return known;
  }
  bool unmatched(std::uint64_t key) {
    const auto known = stretches.find(key);
    if (known == stretches.end()) return false;
    recall(known->second);
    return true;
  }
  std::vector<Quiet> trail;
  // One result per terminal and matcher entry in this walk, with the longest
  // failed prefix for recovery. A terminal has three branches at most.
  struct Matched {
    std::uint16_t terminal = 0;
    std::uint16_t entry = 0;
    bool named = false;
    bool keyword = false;
    bool literal = false;
    const char* end = nullptr;
    const char* unclosed = nullptr;
  };
  std::vector<Matched> matchedHere;
  std::vector<std::array<std::uint32_t, 3>> matchedOf;
  // Tokens name an immutable set of tied terminals. When its number exceeds
  // the flag bits, a separate entry holds the number and the starting offset.
  struct EqualTokens {
    template <class T> struct Index {
      std::map<T, std::uint64_t> ids;
      std::vector<const T*> values;
      std::uint64_t intern(T value) {
        const auto [it, fresh] = ids.try_emplace(std::move(value), values.size());
        if (fresh) {
          try {
            values.push_back(&it->first);
          } catch (...) {
            ids.erase(it);
            throw;
          }
        }
        return it->second;
      }
    };
    Index<std::vector<std::uint16_t>> groups;
    Index<std::pair<TextOffset, std::uint64_t>> wide;
  };
  std::shared_ptr<EqualTokens> matchTies;
  [[nodiscard]] Token grouped(Token tok, std::vector<std::uint16_t> peers);
  // The last token span looked up by ending() and its DFA accept set.
  mutable const char* endingEnd = nullptr;
  mutable TextOffset endingBegin = 0;
  mutable std::uint32_t endingSet = 0;
  // What a condition left to read past a token answered, by its monitor,
  // the monitor's state and the place it stood at, kept every
  // `kSettledStride` bytes of the text; the places a reading passed.
  static constexpr TextOffset kSettledStride = 64;
  using MonitorPlace = std::array<std::uint32_t, 3>;
  struct PredicateResult { bool value, atCut; };
  std::map<MonitorPlace, PredicateResult> settled;
  std::vector<MonitorPlace> passed;
  NodeId root = kNoNode;
  // Where the steps go on from, and with what.
  std::uint32_t resume = 0;
  const char* at;
  Token tok{nullptr, 0};
  // The actions a split stopped on, and whether the last reads the token
  // again.
  std::uint32_t arms = 0;
  std::uint32_t armCount = 0;
  std::uint32_t rereads = 0;
  // The terminal read where the text ends: the end of input, or for a text
  // read up to a caret one no state acts on; and where the first split
  // began whose readings such a text ended before telling apart.
  std::uint16_t ended = kEndOfInput;
  bool disordered = false;
  TextOffset forked = ~TextOffset{0};
 private:
  CaretTests* _caretTests;

 public:
  // A nested read or a remembered answer can depend on the current end.
  std::uint64_t endReads = 0;
  // How far the text decides the scanner answers read since it was cleared:
  // to the end of what one read, or to the end of the text when it read nothing.
  TextOffset scanReach = 0;
  bool observe_end(bool reached) {
    if (reached) ++endReads;
    return reached;
  }
  // Evaluates against the text, including nested guards, and reports a read of the cut.
  template <class Test>
  PredicateResult on_text(Test&& test) {
    struct Restore {
      Machine& m;
      CaretTests* tests;
      ~Restore() { m._caretTests = tests; }
    } restore{*this, std::exchange(_caretTests, nullptr)};
    const auto before = endReads;
    const bool value = test();
    return {value, endReads != before};
  }
  Token observed(Token tok) {
    observe_end(tok.end == end);
    return tok;
  }
  template <class Test>
  bool check(Test predicate, const char* p, const char* gap, Token tok, Indented indent) {
    if (_caretTests && ended != kEndOfInput) [[unlikely]]
      return _caretTests->test(predicate, p, gap, tok, indent);
    return predicate(*this, p, gap, tok, indent);
  }
  // An opening belongs to its outer level. A muted level closes without a dedent.
  struct Level {
    TextOffset begin = 0;
    TextOffset length = 0;
    std::uint32_t outer = 0;
    bool muted = false;
    auto key() const { return std::array<TextOffset, 4>{begin, length, outer, muted}; }
    // The line prefix already known to close this level, by offset and length.
    std::uint64_t closesOn = ~std::uint64_t{0};
  };
  struct Levels {
    // A trial on edited text reuses the openings of its source machine.
    const Levels* base = nullptr;
    std::size_t inherited() const { return base ? base->opened.size() : 0; }
    const Level& operator[](std::uint32_t id) const {
      const auto n = inherited();
      return id <= n ? base->opened[id - 1] : opened[id - n - 1];
    }
    bool closes(std::uint32_t id, std::uint64_t line) const {
      const auto n = inherited();
      if (id > n) return opened[id - n - 1].closesOn == line;
      if (!closings) return false;
      const auto it = closings->find(id);
      return it != closings->end() && it->second == line;
    }
    void close(std::uint32_t id, std::uint64_t line) {
      const auto n = inherited();
      if (id > n) opened[id - n - 1].closesOn = line;
      else {
        if (!closings) closings = std::make_unique<Closings>();
        (*closings)[id] = line;
      }
    }
    using Closings = std::map<std::uint32_t, std::uint64_t>;
    std::unique_ptr<Closings> closings;
    std::vector<Level> opened;
    // Openings arrive in source order until a speculative reading goes back.
    std::size_t ordered = 0;
    std::map<std::array<TextOffset, 4>, std::uint32_t> rest;

    // The brackets met, bracket 0 standing in none, each with the brackets
    // opened in it. A reading's bracket is twice its index, plus one where
    // line ends are blanks in it.
    struct Bracket {
      std::uint32_t outer = 0;
      std::array<std::uint32_t, 2> inner{};
    };
    std::vector<Bracket> brackets;
    // The brackets opened in inherited ones, by bracket and mute.
    std::map<std::uint64_t, std::uint32_t> innerOfBase;
    std::uint32_t outer(std::uint32_t bracket) const {
      const std::size_t b = bracket >> 1, n = base ? base->brackets.size() : 0;
      return b < n ? base->brackets[b].outer : brackets[b - n].outer;
    }
    CURSIV_ALWAYS_INLINE std::uint32_t inner(std::uint32_t bracket, bool mutes) {
      const std::size_t b = bracket >> 1;
      if (base == nullptr && b < brackets.size())
        if (const std::uint32_t known = brackets[b].inner[mutes]; known != 0) return known;
      return opening(bracket, mutes);
    }
    std::uint32_t opening(std::uint32_t bracket, bool mutes);
  } levels;
  // Indentation of the last line inspected, after its last form feed.
  const char* blankLine = nullptr;
  std::string_view lineBlanks;
  Indented indented;
  // The actions the splits to come go on from, as the reading ahead that
  // decided them chose, and how many are taken.
  std::vector<std::uint32_t> plan;
  std::size_t planned = 0;
  // What the conditions read so far came to, kept while the text is read.
  struct Conditions;
  Conditions* conditions = nullptr;
  // The room reading ahead fills at a split, kept for the next one.
  struct Lookahead;
  Lookahead* lookahead = nullptr;
  // Reader calls, shifts and reductions, including nested predicates and lexical probes.
  std::uint64_t explored = 0;
  // The matcher's searches, kept for the next token it reads.
  struct Matchings;
  std::unique_ptr<Matchings, void (*)(Matchings*)> matchings{nullptr, nullptr};
  Frame small[kSmallStack];
  ~Machine();
};

// A run of machine `m` stopped on the token in hand: it goes on from the state on top.
template <class M>
Exit refused(M& m, Token held) {
  m.tok = held;
  m.resume = 2 * m.under() + 1;
  return Exit::refused;
}

// A run stopped on a token its state has `count` actions for, each a
// resume point from `first` on: it goes on from the one chosen.
template <class M>
[[gnu::cold]] CURSIV_NOINLINE Exit split_on(M& m, Token held, std::uint32_t first,
                                            std::uint32_t count, std::uint32_t rereads = 0) {
  refused(m, held);
  m.arms = first;
  m.armCount = count;
  m.rereads = rereads;
  return Exit::split;
}

inline TextOffset Token::begin(const Machine& m, bool matching) const {
  if (matching && (head & kWide)) [[unlikely]] return m.matchTies->wide.values[head >> kGroupShift]->first;
  return static_cast<TextOffset>(head >> 32);
}

}  // namespace cursiv::engine
