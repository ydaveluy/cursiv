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
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/text/ByteLanes.hpp"
#include "cursiv/utils/Append.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

// A step over machine `M`: what a run does at `p` with the token in hand,
// going on by a tail call. `at` is the action cell with a token in hand.
// Without one, the machines that stop at each shift receive the state.
template <class M>
CURSIV_PRESERVE_NONE Exit any_step(M&, const char* p, NodeCount at,
                                   const char* tokenEnd,
                                   std::uint64_t tokenHead);
template <class M>
using State = decltype(any_step<M>);

// One symbol on the stack: the state reached, and where its records begin.
struct Frame {
  std::uint32_t state;
  NodeCount open;
};

// A token as a function hands it back, in two registers: where its text
// ends, which the next token is read from, then the rest.
struct Token {
  const char* end;
  // The start in the high half, then the flags and the terminal.
  std::uint64_t head;

  [[nodiscard]] std::uint16_t terminal() const {
    return static_cast<std::uint16_t>(head);
  }
  [[nodiscard]] TextOffset begin() const {
    return static_cast<TextOffset>(head >> 32);
  }
  // The bytes of a line ending carried by trivia.
  static constexpr std::uint64_t kCR = std::uint64_t{1} << 21, kLF = kCR << 1;
};

// The token ranks as a literal: a literal branch of its terminal read it.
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
CURSIV_ALWAYS_INLINE inline Token trivia_token(TextOffset begin,
                                               const char* end,
                                               std::uint16_t terminal) {
  return {end, kLexTrivia | std::uint64_t{terminal} << 16 |
                   std::uint64_t{begin} << 32};
}

// Where a reading stands in the indentation: its innermost level, and the
// brackets it stands in, 0 for none (`Machine::Levels::brackets`).
struct Indented {
  std::uint32_t level = 0;
  std::uint32_t bracket = 0;
  // Whether a line end is a blank here: the innermost bracket mutes it.
  bool muted() const { return (bracket & 1) != 0; }
  friend auto operator<=>(const Indented&, const Indented&) = default;
};

CURSIV_ALWAYS_INLINE inline unsigned byte_at(const char* p) {
  return static_cast<unsigned char>(*p);
}

// Whether the `N` bytes at `p`, with the bits of `bits` set, are `lower`.
template <std::size_t N>
CURSIV_ALWAYS_INLINE inline bool folded_equal(const char* p, const char* lower,
                                              const char* bits) {
  using Word = std::conditional_t<
      N == 8, std::uint64_t,
      std::conditional_t<
          N == 4, std::uint32_t,
          std::conditional_t<N == 2, std::uint16_t, std::uint8_t>>>;
  static_assert(N == sizeof(Word));
  Word text, want, set;
  std::memcpy(&text, p, N);
  std::memcpy(&want, lower, N);
  std::memcpy(&set, bits, N);
  return (text | set) == want;
}

// A word of memory with its first byte lowest.
CURSIV_ALWAYS_INLINE inline std::uint64_t first_lowest(std::uint64_t word) {
  if constexpr (std::endian::native == std::endian::big)
    return __builtin_bswap64(word);
  return word;
}

// The place among `K` of the word that starts at `p` and ends at `e`, zero for
// no keyword; 16 bytes can be read from `p`. No branch depends on the text.
template <const KeywordTable& K>
CURSIV_ALWAYS_INLINE inline std::uint32_t keyword_at(const char* p,
                                                     const char* e) {
  // The bytes that keep a text's first `n`, from the `n`th before its middle.
  static constexpr auto kKeeps = [] {
    std::array<char, 2 * kKeywordBytes + 1> bytes{};
    std::ranges::fill_n(bytes.begin(), kKeywordBytes, '\xff');
    return bytes;
  }();
  const auto half = [](const char* from) {
    std::uint64_t bytes;
    std::memcpy(&bytes, from, sizeof bytes);
    return first_lowest(bytes);
  };
  const auto n = std::min(static_cast<std::size_t>(e - p), kKeywordBytes);
  const char* const keeps = kKeeps.data() + kKeywordBytes - n;
  std::uint64_t low = half(p) & half(keeps);
  std::uint64_t high = (half(p + 8) & half(keeps + 8)) | std::uint64_t{n} << 56;
  const std::uint32_t at = K.slots[K.slot(low, high)];
  const char* const text = K.texts[at].bytes.data();
  if constexpr (K.folds != nullptr) {
    low |= half(K.folds[at].bytes.data());
    high |= half(K.folds[at].bytes.data() + 8);
  }
  const std::uint32_t kept = low == half(text) ? at : 0;
  return high == half(text + 8) ? kept : 0;
}

#if defined(__SSE2__) || defined(__wasm_simd128__)
using detail::lane_bits;
using detail::LaneWord;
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
CURSIV_ALWAYS_INLINE inline LaneWord lanes_in(LaneWord w, unsigned lo,
                                              unsigned hi,
                                              unsigned mask = 0x7f) {
  if (mask != 0x7f) w &= splat(mask | 0x80);
  if (lo == hi) return w == splat(lo);
  w += splat(127 - hi);
  return std::bit_cast<SignedLanes>(w) >
         std::bit_cast<SignedLanes>(splat(126 - (hi - lo)));
}

// Index of the first flagged lane, or the full width.
CURSIV_ALWAYS_INLINE inline unsigned first_lane(LaneWord marked) {
  return std::countr_zero(lane_bits(marked) | (1u << sizeof(LaneWord)));
}

#if defined(__SSSE3__)
// For each ASCII byte, the low nibble selects a mask and the high nibble its
// bit.
CURSIV_ALWAYS_INLINE inline unsigned leading_ascii(LaneWord w, LaneWord masks) {
  using Chars = char __attribute__((vector_size(16)));
  using Words = std::uint16_t __attribute__((vector_size(16)));
  constexpr LaneWord bits{1, 2, 4, 8, 16, 32, 64, 128};
  const LaneWord high =
      std::bit_cast<LaneWord>(std::bit_cast<Words>(w) >> 4) & 15;
  const auto mask = __builtin_ia32_pshufb128(std::bit_cast<Chars>(masks),
                                             std::bit_cast<Chars>(w));
  const auto bit = __builtin_ia32_pshufb128(std::bit_cast<Chars>(bits),
                                            std::bit_cast<Chars>(high));
  return first_lane(std::bit_cast<LaneWord>((mask & bit) == 0));
}
#endif

// SIMD comparisons already exclude non-ASCII bytes; bit 16 ends a full run.
CURSIV_ALWAYS_INLINE inline unsigned leading_members(LaneWord admitted,
                                                     LaneWord) {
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
  return first_lowest(word);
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
  return (lanes + kLaneOnes * (0x80u - lo)) ^
         (lanes + kLaneOnes * (0x7fu - hi));
}

CURSIV_ALWAYS_INLINE inline unsigned first_lane(LaneWord marked) {
  return std::countr_zero(marked & kLaneHighs) / 8;
}

CURSIV_ALWAYS_INLINE inline unsigned leading_members(LaneWord admitted,
                                                     LaneWord bytes) {
  return first_lane(~admitted | bytes);
}
#endif

// The end of the run of the bytes flagged in `in`, read from `p`.
CURSIV_ALWAYS_INLINE inline const char* scan_run(const std::uint8_t* in,
                                                 const char* p,
                                                 const char* end) {
  while (p < end && in[byte_at(p)] != 0) ++p;
  return p;
}
// The same a register at a time: `leading` counts the lanes that lead in the
// run. Where they stop short the run ends if `Whole`, else the flags tell.
template <bool Whole, class Leading>
CURSIV_ALWAYS_INLINE inline const char* scan_run(const std::uint8_t* in,
                                                 const char* p, const char* end,
                                                 Leading leading) {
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

// The last mode number in stretches is for byte scans.
constexpr std::uint64_t stretch_place(std::uint32_t mode, std::uint32_t state,
                                      TextOffset at) {
  return std::uint64_t{mode} << 48 | std::uint64_t{state} << 32 | at;
}

// Byte work available to a lexical repair.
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
  // asked it: where its gap begins, its token.
  using Predicate = bool (*)(Machine&, const char*, Token, Indented);
  struct CaretTests {
    virtual bool test(Predicate predicate, const char* p, Token tok,
                      Indented indent) = 0;
  };
  Machine(const Tables& tables, std::string_view text, CstRun& tape,
          const CancellationToken& stop, CaretTests* tests = nullptr)
      : t(tables),
        src(text.data()),
        end(text.data() + text.size()),
        cut(end),
        mark(stop.stop_possible() ? src : end),
        watchedTo(mark),
        tape(tape),
        stop(stop),
        at(text.data()),
        _caretTests(tests) {
    push(0, 0);
  }

  // A run goes on from one token to the next without coming back.
  static constexpr bool kSteps = false;
  // The machine whose text the lexers read.
  CURSIV_ALWAYS_INLINE Machine& lexing() { return *this; }
  // The frames of a production popped: where its records begin.
  CURSIV_ALWAYS_INLINE NodeCount pop(std::uint32_t count) {
    top -= count;
    return top->open;
  }
  // The state on top.
  CURSIV_ALWAYS_INLINE std::uint32_t under() const { return top[-1].state; }
  // Where the records of a production that read nothing begin.
  CURSIV_ALWAYS_INLINE NodeCount here() const { return tape.records(); }
  // Room for what one step of the states writes: a frame, a record, or both.
  // A step without it makes it out of line, then is taken again.
  CURSIV_ALWAYS_INLINE bool roomy(bool frame, bool record) const {
    return (!frame || top != limit) && (!record || tape.room() != 0);
  }
  CURSIV_COLD CURSIV_NOINLINE void make_room() {
    if (top == limit) grow();
    if (tape.room() == 0) tape.makeRoom(tape.records() + 1);
  }
  // Room for a token's leaf, and for its frame with `frame`, where nothing
  // waits to be written before it.
  CURSIV_ALWAYS_INLINE bool ready(bool frame) const {
    return (!frame || top != limit) && tape.records() < leafRoom;
  }

  // Pushes a frame after `roomy`. The token in hand serves readings ahead.
  CURSIV_ALWAYS_INLINE void push(std::uint32_t state, NodeCount open,
                                 Token = {nullptr, 0}) {
    *top++ = {state, open};
  }

  // Only the prefix before the first changed leaf still matches the checkpoint.
  auto pending_from(TextOffset at) {
    auto first = pending.end();
    while (first != pending.begin() && first[-1].begin >= at) --first;
    keptPending =
        std::min(keptPending, static_cast<NodeCount>(first - pending.begin()));
    return first;
  }

  // The text is read again from `from`: the trivia read since is let go but
  // for skipped text, and the records past it wait for the next token.
  void forget(const char* from) {
    const auto at = static_cast<TextOffset>(from - src);
    const auto first = pending_from(at);
    pending.erase(std::remove_if(first, pending.end(),
                                 [](const Hidden& x) {
                                   return x.entry != kSkippedElement;
                                 }),
                  pending.end());
    if (written() > at) leafRoom = 0;
  }

  // Whether `p` begins a line.
  [[nodiscard]] bool line_start(const char* p) const {
    return p == src || is_line_end(p[-1]);
  }
  // The token indentation makes at line start `p` for a reading at `at`: an
  // indent, a dedent, text no terminal reads where the blanks match no level,
  // or none. The muted levels the line closes are let go from `at`.
  [[nodiscard]] Token indentation(const char* p, Indented& at);
  // Whether the first token `mode` reads from line start `p`, past trivia, is
  // the line's terminal, after `indentation` read the line's blanks: a byte
  // past them that neither trivia nor that terminal reads begins content.
  [[nodiscard]] bool first_ends_line(const char* p, std::uint16_t mode) {
    const char* const q = lineBlanks.data() + lineBlanks.size();
    return t.lineLeads != nullptr &&
           (q == end || t.lineLeads[byte_at(q)] != 0) && walks_to_line(p, mode);
  }
  CURSIV_COLD [[nodiscard]] bool walks_to_line(const char* p,
                                               std::uint16_t mode);
  // The token in hand read from `p`, or an empty line terminal before it
  // where the gap holds a line end inside a trivia the grammar names and
  // state `state` reads that terminal as it reads a line end standing there.
  [[nodiscard]] Token line_in_trivia(const char* p, Token tok,
                                     std::uint32_t state, Indented at);
  // The token mode `mode` reads from `p`: before `to`, the line ends that a
  // bracket mutes are blanks.
  [[nodiscard]] Token next_token(const char* p, std::uint16_t mode, Indented at,
                                 TextOffset to);
  // A reading past the shift of indent `tok`, one with no text repeating the
  // level it stands in, or past a dedent.
  void indent(Indented& at, Token tok, bool muted = false);
  void dedent(Indented& at) const {
    if (at.level != 0) at.level = levels[at.level].outer;
  }
  // Leaves the innermost level where it is muted, which closes without a
  // dedent.
  bool leave_muted(Indented& at) const {
    if (at.level == 0 || !levels[at.level].muted) return false;
    at.level = levels[at.level].outer;
    return true;
  }
  // A reading past the shift of a bracket that opens, line ends blanks
  // inside it where it `mutes`, or of one that closes.
  CURSIV_ALWAYS_INLINE void open_bracket(Indented& at, bool mutes) {
    at.bracket = levels.inner(at.bracket, mutes);
  }
  void close_bracket(Indented& at) const {
    if (at.bracket != 0) at.bracket = levels.outer(at.bracket);
  }

  // Where the last record written ends.
  CURSIV_ALWAYS_INLINE TextOffset written() const {
    return tape.empty() ? 0 : tape.at(tape.records() - 1).end;
  }
  // The first of the records that wait with the trivia for the token at `at`:
  // the empty ones closed with a token in hand, and those they end.
  [[nodiscard]] NodeCount waiting(TextOffset at) const;
  // Writes the trivia read before the token at `at`, then what waits with it.
  void settle(TextOffset at);

  // A token's leaf: where it stands.
  CURSIV_ALWAYS_INLINE NodeCount leaf(std::uint32_t entry, Token token) {
    const NodeCount open = tape.records();
    tape.leaf<true>(token.begin(), static_cast<TextOffset>(token.end - src),
                    entry);
    return open;
  }
  // A token's leaf and frame.
  CURSIV_ALWAYS_INLINE void shift(std::uint32_t state, std::uint32_t entry,
                                  Token token) {
    push(state, leaf(entry, token));
  }

  // Close the records since `open`, fusing a lone record in place.
  // An empty record stands at `at`, past the trivia read.
  template <unsigned Shapes, class Fuse = std::nullptr_t>
  CURSIV_ALWAYS_INLINE void close(NodeCount open, std::uint32_t entry,
                                  [[maybe_unused]] const char* at,
                                  [[maybe_unused]] Fuse&& fuse = nullptr) {
    const NodeCount records = tape.records();
    const NodeCount count = records - open;
    if constexpr ((Shapes & kRecordEmpty) != 0) {
      if (Shapes == kRecordEmpty || count == 0) {
        auto here = std::max(static_cast<TextOffset>(at - src), written());
        if (!pending.empty()) here = std::max(here, pending.back().end);
        tape.leaf(here, here, entry);
        return;
      }
    }
    CstNode& last = tape.at(records - 1);
    if constexpr ((Shapes & kRecordLone) != 0) {
      if ((Shapes & kRecordSeveral) == 0 || last.subtreeSize == count) {
        last.setElement(fuse(last.element()));
        return;
      }
    }
    tape.close<true>(tape.at(open).begin, last.end, count + 1, entry);
  }

  // The one record of symbol `at` among the `size` just popped takes an
  // entry over, as `fuse` composes the two: the last record written, or the
  // one that ends before the next symbol, trivia between them.
  template <class Fuse>
  CURSIV_ALWAYS_INLINE void take(std::uint32_t at, std::uint32_t size,
                                 Fuse&& fuse) {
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
  CURSIV_ALWAYS_INLINE void hide(TextOffset begin, const char* until,
                                 std::uint32_t entry) {
    detail::append(pending,
                   Hidden{begin, static_cast<TextOffset>(until - src), entry});
    leafRoom = 0;
  }

  // The text is read and settled: the trivia after the last token follows the
  // root. The root holds the text skipped around it; one that read nothing else
  // stands at the end of the text.
  void accept();

  // Doubles the stack. A popped frame is read once more after the pop, so
  // the room past the top is kept.
  void grow();
  CURSIV_ALWAYS_INLINE bool word_at(const char* p) const {
    return t.word_width(p, end) != 0;
  }
  // The first line ending in the gap, null where none is visible.
  [[nodiscard]] const char* line_between(const char* from, const char* to,
                                         Indented at) const {
    if (at.muted()) return nullptr;
    while (from != to) {
      const char* const edge = watched(from, to);
      for (; from != edge; ++from)
        if (is_line_end(*from)) return from;
    }
    return nullptr;
  }
  // Whether the text from `from` up to `to` reads as monitor `monitor`
  // reads: all of it with `whole`, else some part of it.
  [[nodiscard]] bool gap_reads(std::uint32_t monitor, const char* from,
                               const char* to, bool whole) const;
  // The text read up to `to`, which reads as `ending`: the failed walks and
  // the conditions read of the text as it ended before are let go.
  void read_to(const char* to, std::uint16_t ending);
  // Set the cut to `to` and return where it was.
  const char* cut_at(const char* to) {
    mark = std::min(mark, to);
    return std::exchange(cut, to);
  }
  // What is read ahead goes on past the cut, to the end of the text, while this
  // lives. A text read up to a caret tells nothing past it.
  class WholeText {
   public:
    explicit WholeText(Machine& m)
        : _m(m), _cut(m.cut_at(m.ended == kEndOfInput ? m.end : m.cut)) {}
    WholeText(const WholeText&) = delete;
    WholeText& operator=(const WholeText&) = delete;
    ~WholeText() { _m.cut_at(_cut); }

   private:
    Machine& _m;
    const char* _cut;
  };
  CURSIV_ALWAYS_INLINE bool allows(LexTest test, std::uint8_t back,
                                   std::uint16_t entry, const char* q) {
    const char* const at = q - back;
    if (test == LexTest::eof) return observe_end(q == end);
    if (test != LexTest::word)
      return test != LexTest::ahead || match(entry, q) != nullptr;
    if (observe_end(at == end)) return true;
    if (end - at < 4) {
      const auto lead = static_cast<std::uint8_t>(*at);
      observe_end(t.wordBytes[lead] > 1 && end - at < std::countl_one(lead));
    }
    return !word_at(at);
  }
  // The first reading of `lexWin` word `word` for terminals that end at `q`
  // whose test holds: a plain terminal asks nothing, a matcher-read one is its
  // caller's to read. One of `kNoToken` where none holds.
  [[nodiscard]] CURSIV_ALWAYS_INLINE LexResolution reading(std::uint16_t word,
                                                           const char* q) {
    while (word != kWinNone) {
      if (word < kWinNone) return {word};
      const LexResolution& r = t.resolutions[word & ~kWinResolved];
      if (allows(r.test, r.back, r.entry, q)) return r;
      word = r.otherwise;
    }
    return {};
  }
  // Where the matcher reads the terminal of entry `entry` from `begin` to: its
  // furthest end, or `exact` when requested. Null when no such match exists.
  [[nodiscard]] const char* match(std::uint32_t entry, const char* begin,
                                  const char* exact = nullptr);
  // Whether the states of a condition, from `state` on, read all the text it
  // names past `from`, whatever follows, where the last token ended at
  // indentation `indented`. The first reads the whole of `tok`, the one that
  // comes.
  [[nodiscard]] bool reads(std::uint32_t state, const char* from, Token tok,
                           Indented indented);
  // The DFA state after the line ending a trivia carries to the next token.
  [[nodiscard]] std::uint16_t line_state(std::uint64_t bytes) const {
    auto state = bytes & Token::kCR ? t.transition(1, t.byteClass['\r'])
                                    : std::uint16_t{1};
    return bytes & Token::kLF ? t.transition(state, t.byteClass['\n']) : state;
  }
  [[nodiscard]] Token line_at(const char* at, std::uint32_t mode,
                              std::uint64_t bytes) {
    return walk_on(at - std::popcount(bytes), mode, line_state(bytes), at);
  }
  // The DFA state the text of `tok` leads to.
  [[nodiscard]] std::uint32_t ending(Token tok);
  // The rank of `tok` as its text reads: a terminal ranks as a literal
  // where a branch of it that reads one literal read it.
  [[nodiscard]] std::uint8_t rank(std::uint16_t terminal, bool literal) const {
    return t.terminalRank[terminal] & ~static_cast<unsigned>(literal);
  }
  [[nodiscard]] std::uint8_t rank(Token tok) const {
    return rank(tok.terminal(), (tok.head & kLiteralBranch) != 0);
  }
  [[nodiscard]] Token as_tied(Token tok, std::uint16_t terminal) const {
    const bool literal = (rank(tok) & 1) == 0;
    tok.head = (std::uint64_t{tok.begin()} << 32) | terminal | kTold |
               (tok.head & (Token::kCR | Token::kLF | kReplaced)) |
               (literal ? kLiteralBranch : 0);
    return tok;
  }
  // The rank `terminal` reads the text of `tok` at, all of it and no more;
  // `kUnread` where it does not.
  static constexpr std::uint8_t kUnread = 0xFF;
  [[nodiscard]] std::uint8_t reads_as(Token tok, std::uint16_t terminal);
  // Whether the text of `tok` begins with the first and the second bytes that
  // stand at `bytes`; a text too short to tell does.
  [[nodiscard]] bool begins(Token tok, const std::uint64_t* bytes) const {
    const char* const begin = src + tok.begin();
    const auto holds = [&](std::size_t i) {
      const unsigned byte = byte_at(begin + i);
      return (bytes[i * TieCheck::kByteWords + byte / 64] >> (byte % 64) & 1) !=
             0;
    };
    const auto length = tok.end - begin;
    return (length < 1 || holds(0)) && (length < 2 || holds(1));
  }
  // Whether one of `terminals`, those the automaton reads then those the
  // matcher does, reads the text of `tok` as well as its own.
  [[nodiscard]] bool reads_as_any(Token tok, const std::uint64_t* terminals);
  // Whether `terminal` reads `tok` as well as the terminal it was read as.
  [[nodiscard]] bool takes(Token tok, std::uint16_t terminal) {
    return tok.terminal() == terminal || reads_as(tok, terminal) == rank(tok);
  }

  // The lexer begins no token at `mark` or past it, and goes on in none past
  // `watchedTo`, without reading the stop there, which throws
  // `OperationCancelled`, and moving both on: the mark no further than the cut.
  void watch(const char* at);
  // How far a reader of the text from `at` up to `to` goes on before it reads
  // the stop: all of it within a stretch, else a stretch, the stop read first.
  [[nodiscard]] const char* watched(const char* at, const char* to) const {
    if (to - at <= kWatchedBytes) return to;
    throwIfCancelled(stop);
    return at + kWatchedBytes;
  }
  // Join known runs of a byte set.
  [[nodiscard]] const char* run_on(std::uint32_t run, const char* p);
  // Resume a generated reader at a watched stop or an opening that needs the
  // DFA. At the cut, at the end of the text or past it, the token is the end.
  Token read_slow(Token x, unsigned mode, bool keep, Reader lex);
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
  // Offers an end a reading read past: the furthest end wins, then a token the
  // parse reads over one only tests name, then the lowest rank, then the last
  // found. A keyword wins over trivia that begins with it and reads on.
  CURSIV_ALWAYS_INLINE void offer(Held& held, const LexResolution& r,
                                  const char* q) const {
    if (r.token == kNoToken ||
        (held.keyword && t.terminalTrivia[r.token] != Trivia::none))
      return;
    held.offered = held.quietSince = q;
    const char* const at = q - r.back;
    if (at < held.last &&
        !(r.keyword && t.terminalTrivia[held.terminal] != Trivia::none))
      return;
    if (at == held.last) {
      if (held.terminal == t.terminalCount) return;
      if (held.named != r.named) {
        if (r.named) return;
      } else if (rank(r.token, r.literal) > rank(held.terminal, held.literal)) {
        return;
      }
    }
    held.literal = r.literal;
    held.named = r.named;
    held.terminal = r.token;
    held.last = at;
    held.keyword |= r.keyword;
  }
  // The token at `begin` as `mode` reads it, whose text up to `q` leads to
  // `state`. Once the text is read ahead, each mode keeps its last one.
  [[nodiscard]] Token walk(const char* begin, std::uint32_t mode,
                           std::uint32_t state, const char* q,
                           const char* last = nullptr,
                           std::uint16_t terminal = kNoToken);
  // The same from a state the text itself does not lead to: it is not kept.
  [[nodiscard]] Token walk_on(const char* begin, std::uint32_t mode,
                              std::uint32_t state, const char* q) {
    Walked& kept = walked[mode % walked.size()];
    kept = {};
    const Token token = walk(begin, mode, state, q);
    kept = {};
    return token;
  }
  struct Walked {
    const char* at = nullptr;
    Token token{nullptr, 0};
    TextOffset reach = 0;
    std::uint16_t mode = kNoToken;
    bool atCut = false;
  };
  std::array<Walked, 8> walked{};
  // The last token of the text read again from `at` in mode `mode`.
  struct Again {
    const char* at = nullptr;
    Token token{nullptr, 0};
    std::uint16_t mode = kNoToken;
  } again{};

  struct Hidden {
    TextOffset begin;
    TextOffset end;
    std::uint32_t entry;
  };
  void copy_pending(std::vector<Hidden>& into, const std::vector<Hidden>& from);

  // The id and word of the one record of each stacked symbol that has one: a
  // later reduction may write over that word in place.
  using Words = std::vector<std::pair<NodeCount, std::uint32_t>>;
  // The machine as a run sets out: what `rewind` puts back to read the text
  // from there again. One made new stands at the start of the text.
  struct Checkpoint {
    std::vector<Frame> frames{{0, 0}};
    Words words;
    std::vector<Hidden> pending;
    // The records past the first `records`, which wait with the trivia.
    std::vector<CstNode> waiting;
    std::vector<std::uint32_t> plan;
    NodeCount records = 0;
    TextOffset at = 0;
    Token tok{nullptr, 0};
    std::uint32_t resume = 0;
    Indented indented{};
  };
  // Reuse the previous checkpoint, keeping unchanged frames, words and trivia.
  void checkpoint(Checkpoint& made);
  void rewind(const Checkpoint& to);
  // How many frames stand as they did when the tape held `records` records.
  [[nodiscard]] std::size_t kept(NodeCount records) const;
  // Past the records of the symbol of frame `f`, before the trivia read after.
  CURSIV_ALWAYS_INLINE NodeCount records_of(const Frame* f) const {
    NodeCount id = f + 1 != top ? f[1].open : tape.records();
    while (id != f->open && tape.at(id - 1).element() >= kSkippedElement) --id;
    return id;
  }
  // Adds the lone record of the symbol of frame `f` where it has one.
  CURSIV_ALWAYS_INLINE void lone_word(const Frame* f, Words& words) const {
    const NodeCount id = records_of(f);
    if (id != f->open && id - tape.at(id - 1).subtreeSize == f->open)
      words.emplace_back(id - 1, tape.at(id - 1).engine());
  }
  // Where the machine stood past an edit that the text up to `fault` forced,
  // after its stack from frame `kept` on: per frame its state and the word of
  // its lone record, or one of these for none and several.
  static constexpr std::uint32_t kNoRecord = kSkippedElement;
  static constexpr std::uint32_t kRecords = ~std::uint32_t{0};
  struct Stood {
    std::uint32_t kept, size;
    TextOffset at, fault;
    Indented indented;
  };
  void stood(std::vector<std::uint32_t>& stands, std::size_t kept,
             TextOffset fault) const;
  // The indentation levels and brackets the stands name, after them.
  void stood_in(std::vector<std::uint32_t>& stands) const;
  // Stands where the parse stood last before `to` past an edit of `stands` that
  // the text before `forced` made; false, at the start of the text, for none.
  bool stand(std::span<const std::uint32_t> stands, TextOffset to,
             TextOffset forced);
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
  // Where a run stops: a token that begins there or past it is one no state
  // acts on, but at the end of the text, which reads as `ended`.
  const char* cut;
  const char* mark;
  const char* watchedTo;
  CstRun& tape;
  const CancellationToken& stop;
  // The stack: `small` until a parse nests deeper, then `wide`.
  static constexpr std::size_t kSmallStack = 64;
  Frame* frames = small;
  Frame* top = small;
  Frame* limit = small + kSmallStack;
  // Hidden trivia read and not yet written.
  std::vector<Hidden> pending;
  NodeCount keptPending = 0;
  // The records up to which a token's leaf has room; 0 where something may wait
  // to be written before it.
  std::size_t leafRoom = 0;
  std::unique_ptr<Frame[]> wide;
  // Where lexer walks and byte runs end, by place, for range lookups.
  std::map<std::uint64_t, TextOffset> stretches;
  // What the matcher found at a place: where it ends, whether it met the cut
  // and how far it read.
  struct Answer {
    TextOffset end;
    bool atCut = false;
    TextOffset reach = 0;
  };
  using MatchCache = std::unordered_map<std::uint64_t, Answer>;
  MatchCache& matches();
  // Where the walks that failed stop: a token that begins there or further
  // meets none of them.
  TextOffset failedTo = 0;
  [[nodiscard]] bool failed(const char* p) const {
    return static_cast<TextOffset>(p - src) < failedTo;
  }
  [[nodiscard]] const Answer* matched(std::uint64_t key, bool longest);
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
  const char* matchedFrom = nullptr;
  // The furthest end entry `entry` of `terminal` reads from `begin`, null for
  // none: what the last walk found where it began there too.
  [[nodiscard]] const char* furthest(std::uint16_t terminal,
                                     std::uint16_t entry, const char* begin) {
    if (matchedFrom == begin && !matchedHere.empty())
      for (const std::uint32_t i : matchedOf[terminal])
        if (i != 0 && matchedHere[i - 1].entry == entry)
          return matchedHere[i - 1].end;
    return match(entry, begin);
  }
  // The last span `ending` read, and where it led.
  const char* endingEnd = nullptr;
  TextOffset endingBegin = 0;
  std::uint32_t endingState = 0;
  struct PredicateResult {
    bool value, atCut;
  };
  NodeId root = kNoNode;
  // Where the steps go on from, and with what.
  std::uint32_t resume = 0;
  const char* at;
  Token tok{nullptr, 0};
  // The actions of the split it stopped at; none elsewhere.
  Arms arms;
  // The terminal read where the text ends: the end of input, or for a text
  // read up to a caret one no state acts on; and where the first split
  // began whose readings such a text ended before telling apart.
  std::uint16_t ended = kEndOfInput;
  TextOffset forked = ~TextOffset{0};

 private:
  CaretTests* _caretTests;

 public:
  // A nested read or a remembered answer can depend on the current end.
  std::uint64_t endReads = 0;
  // How far the text decides the scanner answers read since it was cleared:
  // to the end of what one read, or to the end of the text when it read
  // nothing.
  TextOffset scanReach = 0;
  bool observe_end(bool reached) {
    if (reached) ++endReads;
    return reached;
  }
  // Evaluates against the text, including nested guards, and reports a read of
  // the cut.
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
    observe_end(tok.end >= cut);
    return tok;
  }
  template <class Test>
  bool check(Test predicate, const char* p, Token tok, Indented indent) {
    if (_caretTests && ended != kEndOfInput) [[unlikely]]
      return _caretTests->test(predicate, p, tok, indent);
    return predicate(*this, p, tok, indent);
  }
  // An opening belongs to its outer level. A muted level closes without a
  // dedent.
  struct Level {
    TextOffset begin = 0;
    TextOffset length = 0;
    std::uint32_t outer = 0;
    bool muted = false;
    auto key() const {
      return std::array<TextOffset, 4>{begin, length, outer, muted};
    }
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
      if (id > n)
        opened[id - n - 1].closesOn = line;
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
    CURSIV_ALWAYS_INLINE std::uint32_t inner(std::uint32_t bracket,
                                             bool mutes) {
      const std::size_t b = bracket >> 1;
      if (base == nullptr && b < brackets.size())
        if (const std::uint32_t known = brackets[b].inner[mutes]; known != 0)
          return known;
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
  // Reader calls, shifts and reductions, including nested predicates and
  // lexical probes.
  std::uint64_t explored = 0;
  // The matcher's searches, kept for the next token it reads.
  struct Matchings;
  std::unique_ptr<Matchings, void (*)(Matchings*)> matchings{nullptr, nullptr};
  Frame small[kSmallStack];
  ~Machine();
};

// A run of machine `m` stopped on the token in hand: it goes on from the state
// on top.
template <class M>
Exit refused(M& m, Token held) {
  m.tok = held;
  m.resume = 2 * m.under() + 1;
  m.arms = {};
  return Exit::refused;
}

// A run stopped on a token its state has several actions for: it goes on from
// the one chosen of `arms`.
template <class M>
CURSIV_COLD CURSIV_NOINLINE Exit split_on(M& m, Token held, Arms arms) {
  refused(m, held);
  m.arms = arms;
  return Exit::split;
}

}  // namespace cursiv::engine
