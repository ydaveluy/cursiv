#include "cursiv/engine/recovery/Repair.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Language.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Repairer.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/engine/parser/StampedMap.hpp"
#include "cursiv/engine/recovery/Typos.hpp"
#include "cursiv/engine/recovery/Unclosed.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/text/scalar_at.hpp"

namespace cursiv::engine {

namespace {

constexpr std::uint32_t kNoLink = 0xFFFFFFFFu;

// What an insertion or a deletion costs, and a cheaper deletion: of trivia a
// region refused on one line, or of a token that meant nothing, such as stray
// punctuation, in a run of them.
constexpr std::uint32_t kEditCost = 8;
constexpr std::uint32_t kSpanCost = 2;
// The bytes of a walk, or the frames of a stack, one unit of work pays for.
constexpr std::uint64_t kWorkBytes = 32;
// A stack no tokens complete.
constexpr std::uint64_t kNoCompletion = ~std::uint64_t{0};
// The work one search may take, and what a parse may spend on its repairs.
constexpr std::uint64_t kWorkPerSearch = std::uint64_t{1} << 17;
constexpr std::uint64_t kWorkPerParse = 2 * kWorkPerSearch;
// The tokens a search reads past where it set out, at most, before it weighs
// its readings.
constexpr std::uint32_t kHorizon = 512;
// The tokens before the one refused a search looks back over for a keyword
// misspelt, and the rank of its readings: behind the edits of that token.
constexpr unsigned kBackTokens = 8;
constexpr std::uint32_t kBackChoice = 0x40000000u;

// Where a reading stands in the fault it repairs, `(ins)* (rep | del+)?`, in
// the order a fault goes through them.
enum class Phase : std::uint8_t { beforeEdit, inserting, discardOnly };

// The work queued for a reading, or none when its attempt was refused. At one
// key, edits wait until the readings that at best tie them are made, and the
// way to the horizon until the edits are.
enum class Work : std::uint8_t {
  none,
  read,
  fork,
  insertions,
  replacement,
  horizon
};

// One edit of a path, and where it was made.
struct Edit {
  // A token inserted; the author's text read as a terminal (`rep`) or refused
  // trivia (`skip`); the token in hand dropped (`del`); open constructs
  // abandoned; a split's action (`arm`).
  enum Kind : std::uint8_t { root, ins, rep, skip, del, abandon, arm };
  std::uint32_t parent = kNoLink;
  // Its place among the edits of its reading: the lower ranks first.
  std::uint32_t choice = 0;
  Kind kind = root;
  // The first edit of a fault.
  bool opens = false;
  // Its terminal is one of the alternatives its fault names.
  bool names = false;
  // Made of a word the states read: the machine is stood before it first.
  bool word = false;
  // The terminal inserted before the token refused, which ends at `end`, or the
  // one the bytes up to there are read as.
  std::uint16_t term = 0;
  TextOffset end = 0;
  // The state on top of the stack it was made on.
  std::uint32_t state = 0;
  const char* at = nullptr;
  Token tok{nullptr, 0};
  std::uint32_t cost = 0;
  // The action an arm goes on from, or the frames a construct given up keeps.
  std::uint32_t resume = kNoStack;

  [[nodiscard]] bool matches(const Machine& m) const {
    return m.tok.head == tok.head && m.tok.end == tok.end && m.under() == state;
  }
  // The token it writes, the same for the search and the written path. It is
  // the repair's own text, never given back to a state: an insertion holds no
  // bytes; bytes read as a terminal are that terminal whatever they spell.
  [[nodiscard]] Token written(const Machine& m) const {
    if (kind == ins) {
      Token result = token(static_cast<TextOffset>(at - m.src), at, term);
      result.head |= kReplaced;
      return result;
    }
    Token result = token(tok.begin(), m.src + end, term);
    result.head |= kReplaced | kTold;
    return result;
  }
};

// Whether the edit writes a terminal there: an insertion or a reading as one.
constexpr bool writes(const Edit& e) {
  return e.kind == Edit::ins || e.kind == Edit::rep;
}

enum class Pin : std::uint8_t { none, invented, reread };

struct Word {
  TextOffset begin, end;
};

// The author's tokens read since the search set out, and the literals read as
// such or deleted: a keyword read as a name is not one.
struct Reads {
  std::uint32_t tokens = 0;
  std::uint32_t literals = 0;
  friend auto operator<=>(const Reads&, const Reads&) = default;
};

struct Candidate : Reading, Reads {
  // The key: what its edits cost, the author's tokens they lost, how many they
  // are, the faults they make and the tokens they invented.
  std::uint32_t cost = 0;
  std::uint32_t lost = 0;
  std::uint32_t edits = 0;
  std::uint32_t faults = 0;
  std::uint32_t invented = 0;
  // Once it validated, the tokens it reads on to.
  std::uint32_t until = 0;
  // The representative of an equal reading on its way to the horizon.
  std::uint32_t joined = 0;
  // The actions of the split it stands at.
  Arms arms;
  // In a run of insertions on the cheapest completion of the stack, the fewest
  // tokens that complete the stack its last one left: the next costs nothing
  // where it lowers that.
  std::uint64_t freeInserts = 0;
  // The fewest tokens that complete the stack its last insertion left, and that
  // stack, with the token invented on top.
  std::uint64_t rest = 0;
  std::uint32_t invention = 0;
  // Real tokens read since its last edit, as far as a goal counts them.
  std::uint8_t shifts = 0;
  Phase phase = Phase::beforeEdit;
  bool held = false;
  // The token it holds is one an edit put there: invented, or the author's
  // bytes read again.
  Pin pin = Pin::none;
  bool due = false;
  // The token inserted last leaves more of them to insert.
  bool adds = false;
  bool done = false;
  // No edit since its last token: the next one opens a fault.
  bool fresh = true;
  bool gone = false;

  [[nodiscard]] bool goal() const { return done || shifts >= kValidateShifts; }
  // What its edits cost, with the one it needs at least where it is refused.
  [[nodiscard]] std::uint32_t total() const {
    return cost + (held ? kEditCost : 0);
  }
};

// Work queued at `f`, with its key, source reading and first edit rank.
struct Entry {
  std::uint32_t f, lost, edits, faults, invented, seq, at;
  std::uint32_t rank;
  Work work;
};

// The key: what the edits cost, then the author's tokens they lost, how many
// edits and faults they make and the tokens they invented.
template <class A, class B>
std::strong_ordering cost_order(std::uint32_t costA, const A& a,
                                std::uint32_t costB, const B& b) {
  return std::tie(costA, a.lost, a.edits, a.faults, a.invented) <=>
         std::tie(costB, b.lost, b.edits, b.faults, b.invented);
}

// Edits queued to be made once a reading that costly is asked for.
constexpr bool deferred(Work work) {
  return work == Work::insertions || work == Work::replacement;
}
constexpr int turn(Work work) {
  return work == Work::horizon ? 2 : deferred(work) ? 1 : 0;
}

// The least key first; at one key, by the work, a horizon by its rank; then the
// first queued.
constexpr auto kEntryAfter = [](const Entry& a, const Entry& b) {
  const auto k = cost_order(a.f, a, b.f, b);
  if (k != 0) return k > 0;
  if (turn(a.work) != turn(b.work)) return turn(a.work) > turn(b.work);
  if (a.work == Work::horizon && a.rank != b.rank) return a.rank > b.rank;
  return a.seq > b.seq;
};

// What tells two readings apart: those of one future read on alike.
struct Future {
  std::uint64_t stack;
  std::uint64_t token;
  std::uint64_t flags;
  std::uint64_t indented;
  bool operator==(const Future&) const = default;
};
struct FutureHash {
  std::uint64_t operator()(const Future& f) const {
    return (f.stack * 0x9E3779B97F4A7C15ull) ^ std::rotl(f.token, 29) ^
           std::rotl(f.flags, 47) ^ std::rotl(f.indented, 13);
  }
};

// Where two paths part: the link they share, and under it the link of each,
// none for a path that ends there; and where each first edits the text past
// it, null where it edits none.
struct Parting {
  std::uint32_t shared = kNoLink;
  std::uint32_t a = kNoLink;
  std::uint32_t b = kNoLink;
  const char* editA = nullptr;
  const char* editB = nullptr;
};

// The places an unclosed token may stop at, found one at a time: the end of its
// first line, each before it that cuts no word, then line ends twice as many
// lines on each time.
struct Ends {
  std::vector<TextOffset> found;
  TextOffset line = 0;
  TextOffset next = 0;
  std::uint32_t lines = 0;
};

// The edits a repair makes with no token read between them: one note.
struct Fault {
  bool open = false;
  bool del = false;
  bool mixedIndent = false;
  // The first terminal invented, the one a misspelling is read as, and the
  // token a deletion resumes on.
  ElementId first = kNoElement;
  ElementId read = kNoElement;
  ElementId resume = kNoElement;
  // Where the text was read up to when the fault opened, or the token in hand
  // where no token was read: an insertion's caret.
  TextOffset point = 0;
  // The author's bytes the fault takes.
  TextOffset begin = 0;
  TextOffset end = 0;
  // The terminals the first written one could as cheaply have been.
  std::vector<ElementId> also;
};

// A step borrows its edit until the next search, with whether it ends its
// fault and what it adds to the cost.
struct Step {
  const Edit& edit;
  bool closes = true;
  std::uint32_t cost = 0;
};

class Repair {
 public:
  Repair(Repairer& machine, const Language& language)
      : m(machine), t(machine.t), _language(language), _keywords(language) {}

  // The token the machine was refused: the next edit is written, and the
  // machine set to go on. False where there is none.
  bool pause();
  // The machine reads on to the next token refused or to the end.
  Exit onward();
  // The faults repaired, noted on `builder`.
  void finish(CstBuilder& builder);

 private:
  [[nodiscard]] TextOffset offset(const char* p) const {
    return static_cast<TextOffset>(p - m.src);
  }
  [[nodiscard]] bool spent() const { return _work > _limit; }
  // Release trial edits and their diagnostic names once the queue passes them
  // over.
  void discard(std::size_t first) {
    while (_readings.size() > first) {
      const auto path = static_cast<std::uint32_t>(_links.size() - 1);
      _naming -= _links.back().names;
      _under.erase(path);
      _links.pop_back();
      _readings.pop_back();
    }
  }
  // The token held is told by its whole span and by what put it in hand.
  [[nodiscard]] Future future(const Candidate& r) const {
    const std::uint64_t flags = r.shifts | static_cast<unsigned>(r.phase) << 2 |
                                unsigned{r.fresh} << 4 | unsigned{r.done} << 5 |
                                unsigned{r.held} << 6 |
                                static_cast<unsigned>(r.pin) << 7;
    return {std::uint64_t{r.node} << 32 | offset(r.at), r.held ? r.tok.head : 0,
            std::uint64_t{r.held ? offset(r.tok.end) : 0} << 32 | flags,
            std::uint64_t{r.indented.level} << 32 | r.indented.bracket};
  }

  // Stop before an unread word, which all before it still reads ahead.
  template <class Run, class Reads>
  bool stood(Word word, const Run& run, Reads&& reads) {
    const char* const cut = m.src + word.begin;
    if (run.at > cut) return false;
    const char* const whole = m.cut_at(cut);
    const Exit exit = reads();
    m.cut_at(whole);
    return exit == Exit::refused && run.at <= cut &&
           run.tok.terminal() == t.terminalCount &&
           run.tok.begin() == word.begin;
  }
  // Where a token inserted at `at` stands: at the start of the text, past the
  // comments.
  [[nodiscard]] const char* point(const char* at) const {
    return at != m.src || m.pending.empty() ? at : m.src + m.pending.back().end;
  }
  // `word` in hand as a token of no terminal: an edit of it is made on that.
  [[nodiscard]] Token unread(Word word) const {
    return token(word.begin, m.src + word.end, t.terminalCount);
  }

  // The search.
  bool unwind(NodeCount record);
  bool back();
  bool stand(Word word);
  // Whether the span holds one word, a keyword misspelt.
  [[nodiscard]] bool misspelt(Word at) const {
    const std::string_view text = word(at.begin);
    return !text.empty() && text.size() == at.end - at.begin &&
           _keywords.misspelt(text);
  }
  // Whether the span spells a literal.
  [[nodiscard]] bool literal(Word at) const {
    const std::string_view text = word(at.begin);
    const std::size_t size = at.end - at.begin;
    return size <= text.size() &&
           _language.grammar.spelled(text.substr(0, size)).has_value();
  }
  // Whether the span, read as terminal `term`, is a literal taken for a name.
  [[nodiscard]] bool taken(Word at, std::uint16_t term) const {
    return (t.terminalRank[term] & 1) != 0 && literal(at);
  }
  [[nodiscard]] bool separator(const char* p) const {
    return byte_at(p) < 0x80 && !m.word_at(p);
  }
  [[nodiscard]] TextOffset reopened(ModeLexer mode, Word word,
                                    std::uint16_t term, TextOffset past);
  void misread(std::uint32_t at, std::uint32_t read);
  void start();
  std::uint32_t run(bool& exhausted);
  std::uint32_t close_greedily();
  void expand(std::uint32_t at);
  [[nodiscard]] bool keyword(std::uint16_t term) const;
  [[nodiscard]] std::uint16_t forced(std::uint32_t state) const;
  void insertions(std::uint32_t from, std::uint32_t rank,
                  std::uint16_t before = kNoToken);
  enum class Reread : std::uint8_t { plain, lossless, alone };
  bool reread(std::uint32_t from, Edit edit, std::uint32_t cost,
              Reread how = Reread::plain);
  void delimiters(std::uint32_t at, ModeLexer mode, std::uint32_t& choice,
                  bool word);
  void lexical(std::uint32_t at, ModeLexer mode, std::uint32_t& choice);
  void replacement(std::uint32_t from, std::uint32_t rank);
  bool more_ends(Ends& ends, TextOffset p, TextOffset end);
  template <class Try>
  void stops(TextOffset p, TextOffset last, Try&& holds);
  [[nodiscard]] bool cuts(TextOffset at) const;
  ModeLexer lexer(const Candidate& r) const {
    return {m, _stacks.state(r.node)};
  }
  Unclosed unclosed_at(ModeLexer mode, TextOffset at);
  [[nodiscard]] Token mode_token(std::uint16_t mode, TextOffset at,
                                 std::uint16_t start = 1);
  // What the search's share has left, and how far a walk may read on it.
  [[nodiscard]] std::uint64_t room() const {
    return _limit > _work ? _limit - _work : 0;
  }
  [[nodiscard]] std::uint64_t lex_room() const { return room() * kWorkBytes; }
  // What `walk` reads from `at` in a window of the text the search pays for,
  // doubled only when the lexer reaches its end; none once the share runs out.
  template <class Read>
  std::optional<Token> windowed(TextOffset at, Read&& walk) {
    const auto remaining = offset(m.end) - at;
    for (std::uint64_t window = kWorkBytes;; window *= 2) {
      const auto width = static_cast<TextOffset>(
          std::min<std::uint64_t>({window, remaining, lex_room()}));
      if (width == 0 && remaining != 0) break;
      bool complete = width == remaining;
      Token result;
      if (complete) {
        result = walk(m);
      } else {
        Machine probe(t, {m.src, at + width}, m.tape, m.stop);
        probe.ended = t.terminalCount;
        result = walk(probe);
        complete = probe.endReads == 0 && result.end != probe.end;
      }
      _work +=
          std::max<std::uint64_t>(1, (width + kWorkBytes - 1) / kWorkBytes);
      if (complete) return result;
      if (lex_room() <= width) break;
    }
    _work = std::max(_work, _limit + 1);
    return std::nullopt;
  }
  void charge(const LexWork& work) {
    _work += 1 + work.read / kWorkBytes;
    if (work.cut) _work = std::max(_work, _limit + 1);
  }
  // The word at `at`, or the symbols up to a blank or a word.
  [[nodiscard]] std::string_view word(TextOffset at) const {
    const char* const p = m.src + at;
    const char* q = p;
    const char* const last = m.end - p > 64 ? p + 65 : m.end;
    while (q < last) {
      const auto width = t.word_width(q, m.end);
      if (width == 0) break;
      q += width;
    }
    if (q == p)
      while (q != last && byte_at(q) > ' ' && separator(q)) ++q;
    return {p, static_cast<std::size_t>(q - p)};
  }
  // What the word at `at`, alone or torn by a stray letter, may be read as.
  const std::vector<Typo>& typos_at(ModeLexer mode, TextOffset at);
  [[nodiscard]] bool rereads(const Candidate& r);
  // Whether dropping the token reading `at` holds may cost a span: its deletion
  // takes the caller's trivia with no line end, or the reading's last deletion
  // that took no trivia dropped a token of no meaning, with none read since.
  [[nodiscard]] bool spans(std::uint32_t at) {
    const Candidate& r = _readings[at];
    if (deleted(lexer(r), r.indented, r.tok, r.node).lossless) return true;
    std::uint32_t link = at;
    while (_links[link].kind == Edit::del && !_readings[link].fresh &&
           t.terminalTrivia[_links[link].term] != Trivia::none)
      link = _links[link].parent;
    return _links[link].kind == Edit::del && !_readings[link].fresh &&
           !meant(ModeLexer(m, _links[link].state), _links[link].tok);
  }
  // Whether token `tok` in state `state` carries what the author meant: a word,
  // or text the fault mode reads as a named terminal.
  [[nodiscard]] bool meant(ModeLexer mode, Token tok) {
    if (m.word_at(m.src + tok.begin())) return true;
    const Token whole = tok.terminal() < t.terminalCount
                            ? tok
                            : mode_token(mode.fault().mode, tok.begin());
    return whole.terminal() < t.terminalCount && (m.rank(whole) & 1) != 0;
  }
  std::uint32_t child(std::uint32_t from, Edit edit);
  [[nodiscard]] Followed split_at(const Candidate& r);
  [[nodiscard]] std::uint32_t unchosen(std::uint32_t at) const;
  void forks(std::uint32_t at);
  std::uint32_t invent(std::uint32_t from, std::uint16_t term, TextOffset end);
  void cover(Candidate& r, const Edit& edit, TextOffset end);
  Work read(std::uint32_t at);
  Exit step(Candidate& r, Token* taken = nullptr,
            std::span<const std::uint32_t>* rest = nullptr);
  void admit(std::uint32_t at, Work work);
  bool merge(std::uint32_t at, std::uint32_t& kept);
  void queue(std::uint32_t f, const Candidate& r, std::uint32_t at, Work work,
             std::uint32_t rank = 0);
  [[nodiscard]] Parting part(std::uint32_t a, std::uint32_t b) const;
  std::uint64_t completion(std::uint32_t node);
  [[nodiscard]] bool before(const Parting& p, const Reads& one,
                            const Reads& other) const;
  bool tie(std::uint32_t kept, const Reads& reads, std::uint32_t other);
  void add_name(std::uint32_t path, ElementId term);
  void name(std::uint32_t path);
  std::uint32_t elect(bool& bounded);
  // What deleting a token takes, and whether that costs a span and loses no
  // token: the caller's trivia with no line end in it.
  struct Dropped {
    Token tok;
    bool lossless = false;
  };
  [[nodiscard]] Dropped deleted(ModeLexer mode, Indented at, Token tok,
                                std::uint32_t node);
  // A reading past an indent dropped, at a level that closes with no
  // dedent, or past a dedent dropped.
  void indentation_dropped(Indented& at, Token tok) {
    if (tok.terminal() == t.indentTerminal && t.indentTerminal != 0)
      m.indent(at, tok, true);
    else if (tok.terminal() == t.dedentTerminal && t.dedentTerminal != 0)
      m.dedent(at);
  }
  template <class Visit>
  void each_insert(std::uint32_t state, Visit&& visit) const;

  // The elected path, written a step a pause.
  void plan_path(std::uint32_t reading);
  bool write(const Step& st);
  [[nodiscard]] bool arm_here() const;
  std::uint32_t split_arm();
  bool write_token(Token token);
  bool write_insert(Edit edit);
  TextOffset skip(const Edit& edit);
  bool take(std::uint32_t elected, bool bound);
  bool apply();
  bool degrade();
  void give_up(std::uint32_t keep);
  void note();
  void open_span(TextOffset from, std::uint64_t least);
  void note_span();

  Repairer& m;
  const Tables& t;

  // The work spent on repairs, and where the search under way stops. Past
  // `kWorkPerParse`, a fault takes the first edit that holds.
  std::uint64_t _work = 0;
  std::uint64_t _limit = 0;
  bool _degraded = false;

  // The machine as it last set out to read after an edit, where a search
  // sets it back: stale once an edit is written, back while a search has it
  // stand before a word it read, used once one did.
  enum class Marked : std::uint8_t { stale, fresh, back, used };
  Marked _marked = Marked::fresh;
  Machine::Checkpoint _mark;
  // For a reading that made no edit: how it stood before each of its last
  // words, with the count of tokens read before it. Each step overwrites the
  // next slot's `before`: only words read within kBackTokens of a stop count.
  struct Looked {
    Candidate before;
    Word word;
    std::uint32_t index;
    std::uint16_t term;
  };
  std::array<Looked, kBackTokens + 1> _looked{};
  std::uint32_t _lookedCount = 0;
  // The token the machine was refused when it was set back.
  Token _refused{nullptr, 0};

  // Where the searches at the end of the text stop, once one has begun.
  std::uint64_t _endLimit = 0;
  // Per stack and the nonterminal read on it, the fewest tokens completing it.
  std::unordered_map<std::uint64_t, std::uint64_t> _completions;
  struct CompletionFrame {
    std::uint32_t node;
    std::uint16_t read, kernel;
    std::uint32_t cursor, pending;
    std::uint64_t* least;
  };
  std::vector<CompletionFrame> _completionFrames;

  // One search: the stacks, the readings, the paths and the queue.
  Cactus _stacks;
  std::vector<std::uint32_t> _above;
  // The last decision at each split and position.
  struct Plan {
    SplitSite site{};
    std::vector<std::uint32_t> arms;
  };
  Plan _scratch;
  std::unordered_map<std::uint64_t, Plan> _plans;
  // Each candidate owns the edit at the same index.
  std::vector<Candidate> _readings;
  std::vector<Edit> _links;
  std::vector<Entry> _heap;
  std::uint32_t _seq = 0;
  StampedMap<Future, std::uint32_t, FutureHash> _seen;
  // Per future a reading passed on its way to the horizon, the one that did and
  // the literals it had read there.
  struct Passed {
    std::uint32_t at;
    std::uint32_t literals;
  };
  StampedMap<Future, Passed, FutureHash> _passed;
  // The goals of the least cost.
  std::vector<std::uint32_t> _goals;
  // Per link, the first terminals written by the paths dropped for one as
  // cheap that goes through it; and what the elected path's first could as
  // cheaply have been.
  std::unordered_map<std::uint32_t, std::set<ElementId>> _under;
  // The links whose own terminal names an alternative.
  std::uint32_t _naming = 0;
  // Per first edit of a later fault of the path, what its first written
  // terminal could as cheaply have been.
  std::unordered_map<std::uint32_t, std::vector<ElementId>> _alsoOf;
  std::vector<ElementId> _also;
  // For one call: the lexer states a walk asks about.
  LexVisits _visits;

  // What the text reads as, kept for the whole repair: no entry depends on a
  // search's stacks. Per mode and place, the keywords misspelt there.
  const Language& _language;
  const Keywords _keywords;
  std::unordered_map<std::uint64_t, std::vector<Typo>> _typos;
  // Modes that agree on all visited states share a walk at the same offset,
  // but for one its share cut. A token also depends on the state its walk
  // started in.
  struct Walk {
    std::uint16_t mode;
    Unclosed found;
    std::uint32_t first;
    std::uint32_t count;
  };
  std::unordered_map<TextOffset, std::vector<Walk>> _walks;
  std::vector<std::uint16_t> _walked;
  std::unordered_map<std::uint64_t, Ends> _ends;
  std::unordered_map<std::uint64_t, Token> _modeTokens;
  // What each deletion takes, kept for when it is written: the work that is
  // left bounds the search.
  std::map<std::tuple<std::uint64_t, std::uint16_t, bool>, Dropped> _unread;

  // Where the text was read up to with no edit: a repair validates on the
  // tokens past it.
  TextOffset _reached = 0;
  std::vector<Step> _plan;
  // What the edits written cost, and what they did when the plan was made.
  std::uint32_t _cost = 0;
  Fault _fault;
  std::vector<ParseDiagnostic> _notes;
  // Where the machine stood past each edit, how many records it had written
  // the last time, and up to where the text forced the edits.
  std::vector<std::uint32_t> _stands;
  NodeCount _stoodOn = 0;
  TextOffset _refusedAt = 0;
  // Where a path that stopped inside a fault left the text, and where the
  // last edit made without a search did.
  const char* _openAt = nullptr;
  const char* _degradedAt = nullptr;
  // The note of the constructs given up, none before one is.
  std::size_t _givenUpNote = ~std::size_t{0};
  // A span a work bound decided, said once its path is written and the
  // edits cost `_spanLeast` at least.
  static constexpr std::uint64_t kNoSpan = ~std::uint64_t{0};
  TextOffset _spanBegin = 0;
  TextOffset _spanEnd = 0;
  std::uint64_t _spanLeast = kNoSpan;
};

void Repair::queue(std::uint32_t f, const Candidate& r, std::uint32_t at,
                   Work work, std::uint32_t rank) {
  const bool opens =
      r.fresh && (deferred(work) || (work == Work::read && !r.goal()));
  // A deferred entry counts the edit it makes where that edit costs.
  _heap.push_back({f, r.lost,
                   r.edits + (deferred(work) && f != r.cost ? 1u : 0u),
                   r.faults + (opens ? 1u : 0u),
                   r.invented + (work == Work::insertions ? 1u : 0u), _seq++,
                   at, rank, work});
  std::ranges::push_heap(_heap, kEntryAfter);
}

// The fewest tokens completing this stack.
std::uint64_t Repair::completion(std::uint32_t node) {
  const auto enter = [&](std::uint32_t n, std::uint16_t read) {
    const auto [known, fresh] =
        _completions.try_emplace(std::uint64_t{n} << 16 | read, kNoCompletion);
    if (fresh) {
      const auto kernel = t.kernelOf[_stacks.state(n)];
      _completionFrames.push_back(
          {n, read, kernel, t.kernelAt[kernel], 0, &known->second});
    }
    return &known->second;
  };
  const auto* const result = enter(node, KernelCost::kNone);
  while (!_completionFrames.empty()) {
    throwIfCancelled(m.stop);
    auto& frame = _completionFrames.back();
    auto& least = *frame.least;
    if (frame.cursor == t.kernelAt[frame.kernel + 1]) {
      ++_work;
      _completionFrames.pop_back();
      if (!_completionFrames.empty() && least != kNoCompletion) {
        const auto& parent = _completionFrames.back();
        *parent.least = std::min(*parent.least, least + parent.pending);
      }
      continue;
    }
    const KernelCost item = KernelCost::of(t.kernels[frame.cursor++]);
    if (item.tail == KernelCost::kNever) continue;
    const auto read = frame.read;
    std::uint32_t prefix = 0;
    if (read != item.symbol) {
      if (item.symbol == KernelCost::kNone) continue;
      if (read == KernelCost::kNone) {
        prefix = t.yields[item.symbol];
      } else {
        const std::uint32_t* first = t.corners + t.cornerAt[item.symbol];
        const std::uint32_t* last = t.corners + t.cornerAt[item.symbol + 1];
        const std::uint32_t* corner = std::lower_bound(
            first, last, read,
            [](std::uint32_t c, std::uint16_t s) { return (c & 0xFFFF) < s; });
        if (corner == last || (*corner & 0xFFFF) != read) continue;
        prefix = *corner >> 16;
      }
      if (prefix == KernelCost::kNever) continue;
    }
    std::uint64_t below = 0;
    if (item.lhs != KernelCost::kAccept) {
      std::uint32_t none = 0;
      const auto start = _stacks.down(frame.node, item.frames, nullptr, none);
      frame.pending = prefix + item.tail;
      below = *enter(start, item.lhs);
    }
    if (below != kNoCompletion)
      least = std::min(least, below + prefix + item.tail);
  }
  return *result;
}

// Walk the newer link up until both paths reach their common prefix.
Parting Repair::part(std::uint32_t a, std::uint32_t b) const {
  Parting p;
  while (a != b) {
    if (a > b) {
      p.a = a;
      if (_links[a].kind != Edit::arm) p.editA = _links[a].at;
      a = _links[a].parent;
    } else {
      p.b = b;
      if (_links[b].kind != Edit::arm) p.editB = _links[b].at;
      b = _links[b].parent;
    }
  }
  p.shared = a;
  return p;
}

// Whether the first path of `p` ranks before the second: of two that edit other
// places, the one that read more tokens, then more literals, then that edits
// later; else the lower choice where they part, and a path that ends there.
bool Repair::before(const Parting& p, const Reads& one,
                    const Reads& other) const {
  if (p.editA != p.editB && one != other) return one > other;
  if (p.a == kNoLink || p.b == kNoLink) return p.a == kNoLink && p.b != kNoLink;
  if (p.editA != p.editB)
    return p.editA == nullptr || (p.editB != nullptr && p.editA > p.editB);
  return _links[p.a].choice != _links[p.b].choice
             ? _links[p.a].choice < _links[p.b].choice
             : p.a < p.b;
}

// Whether `other` outdoes `kept`, which had read `reads` where they met with
// one key and future. The winner takes the other's names; both edit histories
// stay immutable.
bool Repair::tie(std::uint32_t kept, const Reads& reads, std::uint32_t other) {
  const Parting p = part(other, kept);
  const bool wins = before(p, _readings[other], reads);
  if (_naming == 0 && _under.empty()) return wins;
  const auto branch = wins ? p.a : p.b;
  const auto winner = wins ? other : kept;
  const auto target = branch == kNoLink ? winner : branch;
  for (auto link = wins ? kept : other; link != p.shared;
       link = _links[link].parent) {
    if (_links[link].names) {
      add_name(target, _links[link].term);
      ++_work;
    }
    if (const auto it = _under.find(link); it != _under.end()) {
      const auto& names = it->second;
      for (const ElementId term : names) add_name(target, term);
      _work += names.size();
    }
  }
  return wins;
}

void Repair::add_name(std::uint32_t path, ElementId term) {
  if (!_links[path].names || _links[path].term != term)
    _under[path].insert(term);
}

// Collect the alternatives the path's links hold, each for the fault its link
// is of: the first fault's for its note, the others' under their first edit.
void Repair::name(std::uint32_t path) {
  std::vector<ElementId> held;
  std::uint32_t first = kNoLink;
  for (std::uint32_t l = path; _links[l].parent != kNoLink;
       l = _links[l].parent) {
    if (_links[l].names) held.push_back(_links[l].term);
    if (const auto under = _under.find(l); under != _under.end())
      held.insert(held.end(), under->second.begin(), under->second.end());
    if (!_links[l].opens) continue;
    auto& fault = _alsoOf[l];
    fault.insert(fault.end(), held.begin(), held.end());
    held.clear();
    first = l;
  }
  if (const auto fault = _alsoOf.find(first); fault != _alsoOf.end()) {
    held.insert(held.end(), fault->second.begin(), fault->second.end());
    _alsoOf.erase(fault);
  }
  _also.insert(_also.end(), held.begin(), held.end());
}

// Keep the better reading of a future. Existing descendants keep their original
// history.
bool Repair::merge(std::uint32_t at, std::uint32_t& kept) {
  if (at == kept) return false;
  Candidate& r = _readings[at];
  Candidate& x = _readings[kept];
  const auto k =
      x.gone ? std::strong_ordering::less : cost_order(r.cost, r, x.cost, x);
  if (k > 0 ? r.freeInserts <= x.freeInserts
            : k == 0 && r.freeInserts == x.freeInserts) {
    if (k != 0 || !tie(kept, x, at)) {
      r.gone = true;
      return true;
    }
  } else if (!x.gone && (k >= 0 || x.freeInserts > r.freeInserts)) {
    return false;
  }
  x.gone = true;
  kept = at;
  return false;
}

// Candidate `at` queued, unless the one its future keeps outdoes it. A refused
// reading costs at least a re-reading more; one at a split does not.
void Repair::admit(std::uint32_t at, Work work) {
  if (work != Work::none) {
    const Candidate& r = _readings[at];
    const auto [kept, fresh] = _seen.try_emplace(future(r), at);
    if (fresh || !merge(at, kept)) {
      const auto more = work != Work::read || r.goal() || r.freeInserts != 0 ? 0
                        : spans(at) ? kSpanCost
                                    : kRereadCost;
      queue(r.cost + more, r, at, work);
      return;
    }
  }
  // The readings made of the words it read stand without it; one that read
  // on to the horizon stands for the futures it passed.
  if (at + 1 == _readings.size() && _readings[at].until == 0) discard(at);
}

// The reading of `from` with `term` put in hand before its token, which ends
// at `end`.
std::uint32_t Repair::invent(std::uint32_t from, std::uint16_t term,
                             TextOffset end) {
  const std::uint32_t e =
      child(from, {.kind = Edit::ins, .term = term, .end = end});
  Candidate& r = _readings[e];
  r.tok = _links[e].written(m);
  r.held = true;
  r.pin = Pin::invented;
  r.invented += 1;
  r.phase = Phase::inserting;
  return e;
}

std::uint32_t Repair::child(std::uint32_t from, Edit edit) {
  const auto at = static_cast<std::uint32_t>(_links.size());
  Candidate& r = _readings.emplace_back(_readings[from]);
  if (edit.kind == Edit::ins) r.at = point(r.at);
  edit.parent = from;
  edit.state = _stacks.state(r.node);
  edit.at = r.at;
  edit.tok = r.tok;
  edit.cost = r.cost;
  if (edit.kind == Edit::arm) {
    r.resume = edit.resume;
  } else {
    edit.opens = r.fresh;
    edit.names = (r.edits == 0 || edit.opens) && writes(edit);
    _naming += edit.names;
    r.faults += r.fresh;
    ++r.edits;
    r.fresh = false;
    r.until = r.shifts = 0;
  }
  _links.push_back(edit);
  r.joined = at;
  r.gone = false;
  ++_work;
  return at;
}

// One token of `r`: shifted, which `taken` is then set to, refused in the
// state on top, the text's end, or a split the text read ahead left
// undecided, which `r` then stands at.
Exit Repair::step(Candidate& r, Token* taken,
                  std::span<const std::uint32_t>* rest) {
  const std::uint32_t from = r.node;
  const auto before = m.explored;
  Explorer x(m, _stacks, r);
  Exit exit = x.step();
  auto plan = rest ? *rest : std::span<const std::uint32_t>{};
  while (exit == Exit::split) {
    // One election serves the consecutive shifts of this reading until its next
    // edit.
    if (plan.empty() || !x.arms.has(plan.front())) {
      const auto site = x.site(x.arms.first);
      // Share only on an interned stack past the search origin, where
      // the held token advances the reading in the full text.
      const bool shared =
          x.at > m.at && x.tok.end > x.at && x.node >= _stacks.base();
      auto& saved = shared ? _plans[std::uint64_t{_stacks.state(x.node)} << 32 |
                                    offset(x.at)]
                           : _scratch;
      if (!shared || saved.site != site) {
        _above.clear();
        std::uint32_t n = x.node;
        for (; n != kNoStack && n >= _stacks.base(); n = _stacks.parent(n))
          _above.push_back(_stacks.state(n));
        std::ranges::reverse(_above);
        saved.arms.clear();
        const auto stack = _stacks.frames(n);
        resolve(m, stack, _above, x.at, x.tok, x.indented, x.arms, saved.arms,
                room());
        _work += (stack.size() + _above.size()) / kWorkBytes;
        saved.site = site;
      }
      plan = saved.arms;
      if (plan.empty()) break;
    }
    x.resume = plan.front();
    plan = plan.subspan(1);
    exit = x.step();
  }
  if (rest) *rest = plan;
  _work += m.explored - before;
  r.reading() = x.reading();
  r.arms = x.arms;
  r.held = exit == Exit::refused || exit == Exit::split;
  if (r.held) return exit;
  if (taken != nullptr) *taken = x.taken;
  if (exit == Exit::accepted) {
    r.done = true;
  } else if (r.pin == Pin::invented) {
    // An invented token is not the author's: the fault goes on. Past a run's
    // first, one that lowers the fewest tokens that complete the stack is free.
    r.pin = Pin::none;
    r.invention = r.node;
    r.rest = completion(r.node);
    const std::uint64_t before =
        r.freeInserts != 0 ? r.freeInserts : completion(from);
    r.due = r.rest < before;
    r.adds = r.rest > before;
    const bool goesOn = r.due && r.freeInserts != 0;
    r.cost += goesOn ? 0 : kEditCost;
    r.edits -= goesOn ? 1u : 0u;
    r.freeInserts = r.due ? r.rest : 0;
  } else {
    // The author's bytes read again are their token, but none past the edit
    // that read them; a reading validates only past an edit, on tokens with
    // text past the refusal, and an indent, made of blanks, validates nothing.
    const std::uint16_t taken = x.taken.terminal();
    if (r.pin == Pin::none && r.edits != 0 && r.shifts < kValidateShifts &&
        taken != t.indentTerminal && x.taken.end != m.src + x.taken.begin() &&
        x.taken.begin() >= _reached)
      ++r.shifts;
    r.pin = Pin::none;
    ++r.tokens;
    r.literals += (t.terminalRank[taken] & 1) == 0 ? 1u : 0u;
    r.fresh = true;
    r.phase = Phase::beforeEdit;
    r.freeInserts = 0;
  }
  return exit;
}

// Has `r` pay for the author's tokens up to `end`, read as one with the token
// refused behind what `edit` inserted: that one is lost, and each of the others
// costs its deletion, no more of them than a search deletes.
void Repair::cover(Candidate& r, const Edit& edit, TextOffset end) {
  const Candidate& before = _readings[edit.parent];
  const ModeLexer mode = lexer(before);
  const auto trivia = [&](Token tok) {
    return t.terminalTrivia[tok.terminal()] != Trivia::none;
  };
  ++r.lost;
  for (TextOffset at = edit.end; at < end && r.lost < kHorizon && !spent();) {
    const Token next = mode_token(mode.mode, at);
    const Token whole = deleted(mode, before.indented, next, before.node).tok;
    at = std::max(offset(whole.end), at + 1);
    if (trivia(next) || trivia(whole)) continue;
    ++r.lost;
    r.cost += meant(mode, next) ? kEditCost : kSpanCost;
    ++_work;
  }
}

// Reads on to a refusal, a split or a goal; none when its edit was refused
// or the search's share ran out.
Work Repair::read(std::uint32_t at) {
  // An unedited reading keeps how it stood before its last words.
  const bool plain = _readings[at].edits == 0;
  if (plain) _lookedCount = 0;
  Token taken{nullptr, 0};
  std::span<const std::uint32_t> plan;
  for (std::uint32_t read = 0;; ++read) {
    Candidate& r = _readings[at];
    if (r.done || (r.pin == Pin::none && r.goal() && r.tokens >= r.until))
      return Work::read;
    if (spent()) return Work::none;
    Looked& looked = _looked[_lookedCount % _looked.size()];
    if (plain) looked.before = r;
    const bool inserted = r.phase == Phase::inserting && r.pin == Pin::none;
    const Exit exit = step(r, &taken, &plan);
    if (inserted) {
      std::uint32_t link = at;
      while (_links[link].kind == Edit::arm) link = _links[link].parent;
      const auto& edit = _links[link];
      // Preserve the span of a word revisited.
      if (edit.word &&
          (exit != Exit::shifted ? !r.due
                                 : taken.begin() != edit.tok.begin() ||
                                       taken.end != edit.tok.end))
        return Work::none;
      if (exit == Exit::shifted && taken.begin() < edit.end &&
          offset(taken.end) > edit.end)
        cover(r, edit, offset(taken.end));
    }
    if (exit == Exit::refused && r.pin != Pin::none) return Work::none;
    const Token tok = r.held ? r.tok : taken;
    // A shift reads its token and a stop holds it; an acceptance reads none.
    if (plain && !looked.before.held && (r.held || exit == Exit::shifted) &&
        tok.terminal() < t.terminalCount) {
      looked.word = {tok.begin(), offset(tok.end)};
      looked.index = read;
      looked.term = tok.terminal();
      ++_lookedCount;
    }
    if (!r.held) {
      // On its way to the horizon, it stops where a cheaper reading passed
      // with the same future, and else stands for that future. Both went past
      // the same text by then: how many tokens they made of it tells nothing.
      if (r.until != 0) {
        auto [passed, fresh] = _passed.try_emplace(future(r), {at, r.literals});
        auto& kept = passed.at;
        if (fresh || kept == at) continue;
        while (_readings[kept].joined != kept) {
          auto& next = _readings[kept].joined;
          next = _readings[next].joined;
          kept = next;
        }
        if (kept == at) continue;
        const Candidate& x = _readings[kept];
        if (!x.gone) {
          const auto c = cost_order(r.cost, r, x.cost, x);
          if (c > 0) return Work::none;
          if (c == 0 && !tie(kept, {r.tokens, passed.literals}, at)) {
            r.joined = kept;
            return Work::none;
          }
        }
        passed = {at, r.literals};
      }
      continue;
    }
    if (plain) {
      _reached = std::max(_reached, offset(r.at));
      misread(at, read);
    }
    return exit == Exit::refused ? Work::read : Work::fork;
  }
}

// The end of a delimited `word`'s text, if its closer opens another `term` that
// reaches `past`: its opener is one too many, or its own closer is missing.
// Zero otherwise.
TextOffset Repair::reopened(ModeLexer mode, Word word, std::uint16_t term,
                            TextOffset past) {
  if (word.end - word.begin < 2 || !separator(m.src + word.begin)) return 0;
  // A suffix can follow the closer in the same token.
  const std::string_view text(m.src, m.end - m.src);
  auto closer = detail::scalar_start(text, word.end - 1);
  while (closer > word.begin && m.word_at(m.src + closer) &&
         word.end - closer < lex_room())
    closer = detail::scalar_start(text, closer - 1);
  _work += (word.end - closer) / kWorkBytes;
  if (closer <= word.begin || m.src[word.begin] != m.src[closer]) return 0;
  const Token next = mode_token(mode.mode, static_cast<TextOffset>(closer));
  if (next.terminal() != term || offset(next.end) < past) return 0;
  auto end = closer;
  while (end > word.begin + 1 && mode.trivia(m.src + end - 1) &&
         closer - end < lex_room())
    --end;
  _work += (closer - end) / kWorkBytes;
  return static_cast<TextOffset>(end);
}

// Reconsider recent spellings and token boundaries, including shifts
// on a split that only reached the refusal after reading the token.
void Repair::misread(std::uint32_t at, std::uint32_t read) {
  const Candidate stopped = _readings[at];
  const bool boundary =
      stopped.at < m.end && t.lexOpeners[byte_at(stopped.at)] &&
      separator(stopped.at) && !lexer(stopped).trivia(stopped.at);
  std::uint32_t choice = kBackChoice;
  const auto kept = std::min<std::uint32_t>(_lookedCount, _looked.size());
  for (std::uint32_t k = _lookedCount - kept; k != _lookedCount; ++k) {
    if (spent()) break;
    Looked& looked = _looked[k % _looked.size()];
    const auto distance = read - looked.index;
    if (distance > kBackTokens) continue;
    const Word word = looked.word;
    const auto p = word.begin;
    const bool spelling = misspelt(word);
    const bool recent = at == 0 && distance && distance < kValidateShifts;
    const bool name =
        (recent || (boundary && distance && distance <= kValidateShifts)) &&
        m.word_at(m.src + p);
    // At two adjacent punctuation marks, repair the one the parser refused.
    const bool insert =
        recent && (distance > 1 || name || (t.terminalRank[looked.term] & 1) ||
                   meant(lexer(stopped), stopped.tok));
    const bool opener =
        distance && p < word.end && t.lexOpeners[byte_at(m.src + p)];
    // The token refused, the one before it or a literal read as a name may be
    // one too many.
    const bool extra = distance <= 1 || (recent && taken(word, looked.term));
    if (!insert && !spelling && !opener && !name && !extra) continue;
    Candidate& before = looked.before;
    if (!stood(word, before, [&] { return step(before); })) continue;
    before.tok = unread(word);
    _readings[at] = before;
    const auto mode = lexer(before);
    if (insert) {
      insertions(at, choice, looked.term);
      choice += t.terminalCount;
    }
    if (name) delimiters(at, mode, choice, true);
    if (extra)
      reread(at,
             {.choice = choice++,
              .kind = Edit::del,
              .word = true,
              .term = looked.term,
              .end = word.end},
             kEditCost, distance <= 1 ? Reread::plain : Reread::alone);
    if (!spelling) {
      if (!opener) continue;
      const auto closer = reopened(mode, word, looked.term, offset(stopped.at));
      if (closer == 0) continue;
      const auto attempt = [&](Edit::Kind kind, TextOffset end) {
        return reread(at,
                      {.choice = choice++,
                       .kind = kind,
                       .word = true,
                       .term = looked.term,
                       .end = end},
                      kRereadCost);
      };
      stops(p, closer, [&](TextOffset end) { return attempt(Edit::rep, end); });
      attempt(Edit::del, p + 1);
      continue;
    }
    for (const Typo& typo : typos_at(mode, word.begin)) {
      if (spent()) break;
      if (typo.length != word.end - word.begin) continue;
      reread(at,
             {.choice = choice++,
              .kind = Edit::rep,
              .word = true,
              .term = typo.terminal,
              .end = word.end},
             typo.cost);
    }
  }
  _readings[at] = stopped;
}

// The actions the split `r` stands at reads on with, as `followed` narrows
// them: where the text refuses the ordinary ones, an edit may follow them too.
Followed Repair::split_at(const Candidate& r) {
  const auto before = m.explored;
  const Followed arms = followed(m, _stacks, r, r.arms);
  _work += m.explored - before;
  return {r.arms.first, arms.end, arms.fallback};
}

// Where the text reading `at` is refused at was put in hand: a split whose
// actions all refuse it drops it before any of them is taken.
std::uint32_t Repair::unchosen(std::uint32_t at) const {
  const TextOffset begin = _readings[at].tok.begin();
  while (_links[at].kind == Edit::arm) {
    const std::uint32_t split = _links[at].parent;
    const Candidate& r = _readings[split];
    if (r.pin != Pin::none || r.tokens != _readings[at].tokens ||
        r.tok.begin() != begin)
      break;
    at = split;
  }
  return at;
}

// The split's actions rank ahead of a repair of the word they disagree on.
void Repair::forks(std::uint32_t at) {
  const Followed arms = split_at(_readings[at]);
  for (auto arm = arms.begin; arm != arms.end && !spent(); ++arm) {
    const std::uint32_t e = child(
        at, {.choice = arm - arms.begin, .kind = Edit::arm, .resume = arm});
    admit(e, read(e));
  }
}

// The terminals a state offers a repair to insert, in the order of its list.
template <class Visit>
void Repair::each_insert(std::uint32_t state, Visit&& visit) const {
  const std::uint32_t list = t.insertOf[state];
  for (std::uint32_t at = t.insertAt[list]; at != t.insertAt[list + 1]; ++at)
    if (!visit(t.insertWord[at])) return;
}

// The unclosed token at this offset, named from the terminals the state
// expects: as a mode that reads alike in the states it asked about read it, or
// read now and counted as work. None where the search's share runs out.
Unclosed Repair::unclosed_at(ModeLexer mode, TextOffset at) {
  if (m.src + at >= m.end || t.lexOpeners[byte_at(m.src + at)] == 0 || spent())
    return {};
  std::vector<Walk>& walks = _walks[at];
  const auto known = std::ranges::find_if(walks, [&](const Walk& w) {
    return w.mode == mode.mode ||
           std::ranges::all_of(
               std::span(_walked).subspan(w.first, w.count),
               [&](std::uint16_t s) { return mode.alike(w.mode, s); });
  });
  Unclosed found;
  if (known != walks.end()) {
    found = known->found;
  } else {
    LexWork work{lex_room()};
    found = unclosed(mode, at, work, _visits);
    charge(work);
    const auto& states = _visits.states;
    if (!work.cut) {
      walks.push_back({mode.mode, found,
                       static_cast<std::uint32_t>(_walked.size()),
                       static_cast<std::uint32_t>(states.size())});
      _walked.insert(_walked.end(), states.begin(), states.end());
    }
    _visits.clear();
    if (work.cut) return {};
  }
  if (found.body != 0) found.terminal = mode.leads_to(found.body);
  return found;
}

// The longest token from this state of the mode's automaton.
Token Repair::mode_token(std::uint16_t mode, TextOffset at,
                         std::uint16_t start) {
  const auto key = std::uint64_t{start} << 48 | std::uint64_t{mode} << 32 | at;
  if (const auto hit = _modeTokens.find(key); hit != _modeTokens.end())
    return hit->second;
  const auto read = windowed(at, [&](Machine& x) {
    return x.walk_on(m.src + at, mode, start, m.src + at);
  });
  if (!read) return token(at, m.src + at, t.terminalCount);
  _modeTokens.try_emplace(key, *read);
  return *read;
}

// What deleting `tok` takes: its span, or where the top reads no token, the
// unclosed token there, the caller's trivia, the fault mode's token (not trivia
// only the top reads) or unclosed token, else text to a blank, line or token.
Repair::Dropped Repair::deleted(ModeLexer mode, Indented at, Token tok,
                                std::uint32_t node) {
  const TextOffset begin = tok.begin();
  if (tok.terminal() != t.terminalCount)
    return {token(begin, tok.end, t.terminalCount)};
  const auto fault = mode.fault();
  const Unclosed own = unclosed_at(mode, begin);
  // The caller, for text of no width the fault mode reads and no token of the
  // top's left open: the first mode under the top's that reads trivia there,
  // past modes that read a token the fault mode reads further than.
  std::uint16_t caller = kNoToken;
  if (own.terminal == kNoToken && offset(tok.end) == begin &&
      node != kNoStack &&
      mode_token(fault.mode, begin).terminal() != t.terminalCount) {
    std::uint16_t last = mode.mode;
    std::uint64_t frames = 0;
    for (node = _stacks.parent(node); node != kNoStack && !spent();
         node = _stacks.parent(node)) {
      const std::uint16_t under = t.stateMode[_stacks.state(node)];
      if (++frames % kWorkBytes == 0) ++_work;
      if (under == kNoToken || std::exchange(last, under) == under) continue;
      const Token read = mode_token(under, begin);
      if (t.terminalTrivia[read.terminal()] != Trivia::none) {
        caller = under;
        break;
      }
      if (read.terminal() != t.terminalCount &&
          read.end >= mode_token(fault.mode, begin).end)
        break;
    }
  }
  const auto key = std::tuple{mode.key(begin), caller, at.muted()};
  if (const auto hit = _unread.find(key); hit != _unread.end())
    return hit->second;
  // The caller's trivia runs on from here up to a token the top reads; none
  // where blanks indent the line.
  TextOffset run = begin;
  std::uint16_t trivia = t.terminalCount;
  if (caller != kNoToken &&
      !((t.indentTerminal != 0 || t.dedentTerminal != 0) &&
        m.line_start(m.src + begin)))
    if (const Token first = mode_token(caller, begin);
        const auto stop = windowed(offset(first.end), [&](Machine& x) {
          const char* p = first.end;
          while (p != x.end) {
            if (mode.step(1, byte_at(p)) != 0) {
              const std::uint16_t read = x.walk(p, mode.mode, 1, p).terminal();
              if (read < t.terminalCount &&
                  t.terminalTrivia[read] == Trivia::none)
                break;
            }
            const Token next = x.walk(p, caller, 1, p);
            if (t.terminalTrivia[next.terminal()] == Trivia::none ||
                next.end == p)
              break;
            p = next.end;
          }
          return token(offset(p), p, t.terminalCount);
        })) {
      run = stop->begin();
      trivia = first.terminal();
    }
  TextOffset end = begin + 1;
  std::uint16_t terminal = t.terminalCount;
  if (own.terminal != kNoToken) {
    end = unclosed_cut(begin, own);
  } else if (run > begin) {
    end = run;
    terminal = trivia;
  } else if (const Token whole = mode_token(fault.mode, begin);
             whole.terminal() != t.terminalCount && offset(whole.end) > begin &&
             (caller != kNoToken ||
              t.terminalTrivia[whole.terminal()] == Trivia::none ||
              mode_token(mode.mode, begin).terminal() == t.terminalCount)) {
    end = offset(whole.end);
  } else if (const auto& open = unclosed_at(fault, begin);
             open.terminal != kNoToken) {
    end = unclosed_cut(begin, open);
  } else {
    const TextOffset bound =
        begin + std::min<std::uint64_t>(lex_room(), offset(m.end) - begin);
    for (; end < bound && !spent(); ++end) {
      const auto b = byte_at(m.src + end);
      if (is_line_end(m.src[end]) || t.skipBytes[b]) break;
      if (fault.step(1, b) || fault.accepts(1)) {
        const Token next = mode_token(fault.mode, end);
        if ((next.terminal() != t.terminalCount && offset(next.end) > end) ||
            unclosed_at(fault, end).terminal != kNoToken)
          break;
      }
      if ((end - begin) % kWorkBytes == 0) {
        ++_work;
        if (m.src + end >= m.watchedTo) m.watch(m.src + end);
      }
    }
    // Even when the search runs out of work, drop a whole scalar.
    const std::string_view text(m.src, m.end - m.src);
    while (detail::scalar_start(text, end) != end) ++end;
    if (end >= bound && bound < offset(m.end))
      _work = std::max(_work, _limit + 1);
    ++_work;
  }
  const Dropped result{
      token(begin, m.src + end, terminal),
      run > begin && !m.line_between(m.src + begin, m.src + run, at)};
  if (!spent()) _unread.try_emplace(key, result);
  return result;
}

// The keywords the state expects that the word at `at` misspells.
const std::vector<Typo>& Repair::typos_at(ModeLexer mode, TextOffset at) {
  const auto [known, fresh] = _typos.try_emplace(mode.key(at));
  if (!fresh) return known->second;
  const std::string_view whole = word(at);
  if (whole.empty()) return known->second;
  const auto* const follow = t.setOf(mode.followSet);
  auto& found = known->second = _keywords.near(whole, follow);
  // A keyword written where a name stands is read as the name.
  if (const Token read = mode_token(mode.fault().mode, at);
      m.word_at(whole.data()) && read.terminal() < t.terminalCount &&
      (m.rank(read) & 1) == 0 && read.end == whole.data() + whole.size()) {
    std::uint16_t s = 1;
    for (const char c : whole)
      if (s != 0) s = mode.step(s, static_cast<unsigned char>(c));
    const auto name = s != 0 ? mode.leads_to(s) : kNoToken;
    if (name != kNoToken && (t.terminalRank[name] & 1) != 0 &&
        t.terminalTrivia[name] == Trivia::none)
      found.push_back(
          {static_cast<std::uint32_t>(whole.size()), name, kRereadCost});
  }
  const std::string_view text(m.src, m.end - m.src);
  std::size_t rest = at + whole.size();
  if (rest == text.size() || !m.word_at(whole.data())) return found;
  do ++rest;
  while (detail::scalar_start(text, rest) != rest);
  if (const auto torn = word(static_cast<TextOffset>(rest)); !torn.empty())
    for (const Typo& typo :
         _keywords.near({whole.data(), torn.data() + torn.size()}, follow))
      found.push_back(typo);
  return found;
}

// Whether refused reading `r` may go on by reading its token again.
bool Repair::rereads(const Candidate& r) {
  if (r.tok.terminal() == kEndOfInput) return false;
  const auto mode = lexer(r);
  if (unclosed_at(mode, r.tok.begin()).terminal != kNoToken) return true;
  return (r.phase != Phase::discardOnly &&
          !typos_at(mode, r.tok.begin()).empty()) ||
         spent();
}

// Whether reading the edited span as a terminal or skipping it validates the
// repair.
bool Repair::reread(std::uint32_t from, Edit edit, std::uint32_t cost,
                    Reread how) {
  const Edit::Kind kind = edit.kind;
  const TextOffset end = edit.end;
  const std::uint32_t e = child(from, edit);
  Candidate& r = _readings[e];
  const bool moved =
      how == Reread::alone || (edit.word && end != offset(r.tok.end));
  r.cost += cost;
  if (kind == Edit::del && how != Reread::lossless) {
    ++r.lost;
    r.literals += literal({r.tok.begin(), end}) ? 1u : 0u;
  }
  r.freeInserts = 0;
  if (kind == Edit::skip || kind == Edit::del) {
    if (kind == Edit::del) indentation_dropped(r.indented, r.tok);
    r.at = std::max(r.at, m.src + end);
    r.held = false;
    r.resume = 2 * _stacks.state(r.node);
    r.phase = Phase::discardOnly;
  } else {
    r.tok = _links[e].written(m);
    r.held = true;
    r.resume = 2 * _stacks.state(r.node) + 1;
    r.pin = Pin::reread;
  }
  const Work work = read(e);
  const bool holds = work != Work::none && _readings[e].goal();
  // A shifted word boundary or an adjacent delimiter must validate on its own.
  admit(e, moved && !holds ? Work::none : work);
  return holds;
}

// Whether an end at `at` would cut a scalar, or a word, in two.
bool Repair::cuts(TextOffset at) const {
  const std::string_view text(m.src, m.end - m.src);
  if (at >= text.size()) return false;
  if (detail::scalar_start(text, at) != at) return true;
  return at && m.word_at(m.src + at) &&
         m.word_at(m.src + detail::scalar_start(text, at - 1));
}

// The next place the unclosed token from `p` may stop at, up to `end`, or
// false.
bool Repair::more_ends(Ends& ends, TextOffset p, TextOffset end) {
  if (ends.next > end) return false;
  // A line break starts at its first byte.
  const auto eol = [&](TextOffset i) {
    return m.src[i] == '\r' ||
           (m.src[i] == '\n' && (i == 0 || m.src[i - 1] != '\r'));
  };
  LexWork work{lex_room()};
  const auto until = [&](TextOffset x, auto stop) {
    for (; x < end && work.spend(); ++x) {
      if (m.src + x >= m.watchedTo) m.watch(m.src + x);
      if (stop(x)) break;
    }
    return x;
  };
  TextOffset x = 0;
  auto lines = ends.lines;
  if (ends.found.empty()) {
    x = ends.line = until(p + 1, eol);
    ends.next = p + 1;
  } else {
    x = until(ends.next,
              [&](TextOffset i) { return i >= ends.line || !cuts(i); });
    if (x >= ends.line) {
      x = std::max(x, ends.line + 1);
      std::uint64_t skip = (std::uint64_t{1} << lines++) - 1;
      x = until(x, [&](TextOffset i) { return eol(i) && skip-- == 0; });
    }
  }
  charge(work);
  if (work.cut) return false;
  if (!ends.found.empty()) ends.next = x + 1;
  ends.lines = lines;
  if (x > end) return false;
  ends.found.push_back(x);
  return true;
}

// For a missing opener, starts in its body and requires the matching closer on
// the same line.
void Repair::delimiters(std::uint32_t at, ModeLexer mode, std::uint32_t& choice,
                        bool word) {
  const Token tok = _readings[at].tok;
  const auto p = tok.begin();
  if (p >= offset(m.end) || tok.end == m.end) return;
  const auto close =
      t.lexOpeners[byte_at(tok.end)] ? mode.step(1, byte_at(tok.end)) : 0;
  const auto* edges = t.lexLeads + t.lexLeadAt[1];
  for (const auto body : std::span(edges + 1, *edges)) {
    if (spent()) break;
    if ((!t.lexBodies[body] && body != close) || !mode.lives(body) ||
        mode.accepts(body))
      continue;
    const auto next = mode_token(mode.mode, p, body);
    const auto end = offset(next.end);
    if (next.end <= tok.end || end <= p + 1 ||
        next.terminal() >= t.terminalCount ||
        !t.inSet(mode.followSet, next.terminal()) || !separator(next.end - 1) ||
        mode.step(1, byte_at(next.end - 1)) != body ||
        (p && m.src[p - 1] == next.end[-1]) || m.word_at(next.end) ||
        m.line_between(m.src + p, next.end, {}))
      continue;
    const bool adjacent = next.end == tok.end + 1;
    const auto cost =
        adjacent || (word && mode.trivia(tok.end)) ? kEditCost : kReplaceCost;
    reread(at,
           {.choice = choice++,
            .kind = Edit::rep,
            .word = word,
            .term = next.terminal(),
            .end = end},
           cost, adjacent ? Reread::alone : Reread::plain);
  }
}

// An unclosed trivia already has its opener. Otherwise try a missing opener,
// then a closed token without its opener, or the possible ends of an unclosed
// one.
void Repair::lexical(std::uint32_t at, ModeLexer mode, std::uint32_t& choice) {
  const TextOffset p = _readings[at].tok.begin();
  const Unclosed reading = unclosed_at(mode, p);
  const bool trivia = reading.terminal != kNoToken &&
                      t.terminalTrivia[reading.terminal] != Trivia::none;
  if (!trivia && !_readings[at].edits) delimiters(at, mode, choice, false);
  if (reading.terminal == kNoToken) {
    const auto fault = mode.fault();
    const Token whole = mode_token(fault.mode, p);
    const auto end = offset(whole.end);
    if (whole.terminal() < t.terminalCount &&
        reopened(fault, {p, end}, whole.terminal(), end) != 0)
      reread(at,
             {.choice = choice++,
              .kind = Edit::del,
              .term = whole.terminal(),
              .end = p + 1},
             kEditCost);
    return;
  }
  if (!trivia && (_readings[at].phase == Phase::discardOnly ||
                  !t.inSet(mode.followSet, reading.terminal)))
    return;
  const auto one = [&](TextOffset end) {
    return reread(at,
                  {.choice = choice++,
                   .kind = trivia ? Edit::skip : Edit::rep,
                   .term = reading.terminal,
                   .end = end},
                  kRereadCost);
  };
  if (reading.closed) {
    one(reading.end);
    return;
  }
  stops(p, reading.end, one);
}

// Tries the places the unclosed token from `p` may stop at, up to `last`: the
// end of its first line, then all others on that line, for half of what the
// search has left, then one line end after another. A step that holds ends it.
template <class Try>
void Repair::stops(TextOffset p, TextOffset last, Try&& holds) {
  Ends& ends = _ends[std::uint64_t{last} << 32 | p];
  const std::uint64_t half = _work + room() / 2;
  bool held = false;
  for (std::size_t k = 0; !(held && k == 1) && !spent(); ++k) {
    if (k == ends.found.size() && !more_ends(ends, p, last)) return;
    const TextOffset end = ends.found[k];
    if (held && end > ends.line) return;
    if (end < ends.line && _work > half) return;
    held |= holds(end);
  }
}

// The word in hand read as the one keyword its state acts on, over the span
// its deletion takes: one edit at the cost of both.
void Repair::replacement(std::uint32_t from, std::uint32_t rank) {
  const Candidate& r = _readings[from];
  const Token tok = r.tok;
  const std::uint16_t term = forced(_stacks.state(r.node));
  const auto mode = lexer(r);
  const TextOffset end = offset(deleted(mode, r.indented, tok, r.node).tok.end);
  for (const Typo& typo : typos_at(mode, tok.begin()))
    if (typo.terminal == term) return;
  if (spent() || (m.src + end < m.end && m.word_at(m.src + end))) return;
  reread(from, {.choice = rank, .kind = Edit::rep, .term = term, .end = end},
         kReplaceCost);
}

// Whether `term` is a keyword spelled as a word.
bool Repair::keyword(std::uint16_t term) const {
  if ((t.terminalRank[term] & 1) != 0) return false;
  const auto& spellings = _language.grammar.terminals[term].spellings;
  if (spellings.empty()) return false;
  const std::string_view word = spellings.front();
  return t.word_width(word.data(), word.data() + word.size()) != 0;
}

// The keyword `state` acts on where it acts on no other token.
std::uint16_t Repair::forced(std::uint32_t state) const {
  const std::uint32_t* const list = t.insertAt + t.insertOf[state];
  if (list[1] - list[0] != 1) return kNoToken;
  const std::uint16_t term = t.insertWord[list[0]];
  return keyword(term) ? term : kNoToken;
}

// Reads the insertions of refused reading `from`, those that leave the least to
// complete first; `before` a token already read, only literals, or any before a
// literal taken for a name. Past one that opened a construct, only the first
// that goes on completing it.
void Repair::insertions(std::uint32_t from, std::uint32_t rank,
                        std::uint16_t before) {
  const bool back = before != kNoToken;
  // A keyword put before another takes its place: one edit more.
  const bool replaces = back && keyword(before);
  const Candidate& r = _readings[from];
  const Token next = r.tok;
  // The span its deletion takes.
  const TextOffset end =
      offset(deleted(lexer(r), r.indented, next, r.node).tok.end);
  const bool named = back && taken({next.begin(), offset(next.end)}, before);
  std::vector<std::pair<std::uint32_t, Work>> held;
  const bool opened =
      _readings[from].phase == Phase::inserting && _readings[from].adds;
  each_insert(_stacks.state(_readings[from].node), [&](std::uint16_t term) {
    if (spent()) return false;
    if (back && !named && (t.terminalRank[term] & 1)) return true;
    const std::uint32_t made = invent(from, term, end);
    _links[made].word = back;
    if (replaces && keyword(term)) ++_readings[made].edits;
    const Work work = read(made);
    const Candidate& r = _readings[made];
    if (work == Work::none || (opened && !r.due) ||
        (back && (!r.goal() || !r.shifts) && !(named && r.due)))
      admit(made, Work::none);
    else
      held.emplace_back(made, work);
    return !opened || held.empty();
  });
  std::ranges::stable_sort(
      held, {}, [&](const auto& made) { return _readings[made.first].rest; });
  for (const auto& [made, work] : held) {
    _links[made].choice = rank++;
    admit(made, work);
  }
}

// Try lexical repairs before a forced keyword, insertions and deletion.
void Repair::expand(std::uint32_t at) {
  const Candidate b = _readings[at];
  const std::uint32_t state = _stacks.state(b.node);
  const bool atEnd = b.tok.terminal() == kEndOfInput;
  const bool replaces = b.phase != Phase::discardOnly && !atEnd;
  std::uint32_t choice = 0;
  const auto mode = lexer(b);
  if (!atEnd) lexical(at, mode, choice);
  if (replaces)
    for (const Typo& typo : typos_at(mode, b.tok.begin())) {
      if (spent()) break;
      const auto from = b.tok.begin();
      reread(at,
             {.choice = choice++,
              .kind = Edit::rep,
              .term = typo.terminal,
              .end = from + typo.length},
             typo.cost);
    }
  // What the fault mode reads where the state's own read no token.
  const bool unread = !atEnd && b.tok.terminal() == t.terminalCount &&
                      mode_token(mode.fault().mode, b.tok.begin()).terminal() ==
                          t.terminalCount;
  // A word in place of the one keyword its state acts on stands for it,
  // whatever it resembles: behind one entry, at the cost of both edits.
  if (replaces && !unread && forced(state) != kNoToken &&
      m.word_at(m.src + b.tok.begin()))
    queue(b.cost + kReplaceCost, b, at, Work::replacement, choice);
  ++choice;
  // Bytes no terminal reads refuse every reading alike: insertions before
  // them are told apart only past them, so one is made there, never a run.
  const bool garbage =
      unread && unclosed_at(mode, b.tok.begin()).terminal == kNoToken;
  // Past the first, a run goes on where the last one left fewer to insert, or
  // more before a token; at the end of the text, where it left no more.
  if (b.phase == Phase::beforeEdit ||
      (b.phase == Phase::inserting && !garbage && (b.due || b.adds != atEnd))) {
    const std::uint32_t rank = choice;
    choice += t.terminalCount;
    // They wait behind one entry, at the least the next of a run can cost.
    queue(b.cost + (b.freeInserts != 0 ? 0 : kEditCost), b, at,
          Work::insertions, rank);
  }
  if (!atEnd) {
    const std::uint32_t from = unchosen(at);
    const Candidate& r = _readings[from];
    const auto lex = lexer(r);
    const auto [dropped, lossless] = deleted(lex, r.indented, r.tok, r.node);
    const bool trivia = t.terminalTrivia[dropped.terminal()] != Trivia::none;
    const auto cost =
        lossless || (spans(from) && (trivia || !meant(lex, r.tok))) ? kSpanCost
                                                                    : kEditCost;
    reread(from,
           {.choice = choice,
            .kind = Edit::del,
            .term = dropped.terminal(),
            .end = offset(dropped.end)},
           cost, lossless ? Reread::lossless : Reread::plain);
  }
}

// The machine read on up to `word` and stood before it, the word in hand.
// False where it does not stand there.
bool Repair::stand(Word word) {
  const bool stands = stood(word, m, [&] {
    // A token it holds past the cut is none of the text cut there: the state
    // on top reads again.
    if (offset(m.tok.end) > word.begin) {
      m.forget(m.at);
      m.resume = 2 * m.under();
    }
    return engine::run(m);
  });
  m.tok = unread(word);
  return stands;
}

// The machine as it set out to read the innermost symbol that holds the token
// before `record`, the trivia in front of it read again. False where the mark
// is as near, or the stack does not tell all.
bool Repair::unwind(NodeCount record) {
  if (!t.stackTellsAll || !_mark.plan.empty()) return false;
  const auto blank = [&](NodeCount id) {
    const CstNode& n = m.tape.at(id);
    return n.isHidden() || n.begin == n.end;
  };
  while (record > _mark.records &&
         (blank(record - 1) || m.tape.at(record - 1).subtreeSize != 1))
    --record;
  Frame* below = m.top;
  while (below != m.frames && below[-1].open >= record) --below;
  if (below == m.frames) return false;
  const NodeCount last = (--below)->open;
  NodeCount text = last;
  while (text > _mark.records && blank(text - 1)) --text;
  if (text <= _mark.records) return false;
  m.at = m.src + m.tape.at(text - 1).end;
  m.top = below;
  const auto gap = m.tape.all().subspan(text, last - text);
  const auto first =
      text + (std::ranges::find_if(gap, &CstNode::isHidden) - gap.begin());
  const auto trivia = static_cast<NodeCount>(
      std::ranges::remove_if(gap, &CstNode::isHidden).size());
  for (; below != m.frames && below[-1].open > first; --below)
    below[-1].open -= trivia;
  m.tape.truncate(last - trivia);
  m.leafRoom = 0;
  m.pending.clear();
  m.keptPending = 0;
  m.plan.clear();
  m.planned = 0;
  m.tok = {nullptr, 0};
  m.resume = 2 * m.under();
  return true;
}

// Revisit a possible misspelling, or the words just before the token refused:
// a split holds another, read before it.
// False where the machine set back does not stand before that word.
bool Repair::back() {
  if (_marked != Marked::fresh) return true;
  std::uint64_t scanned = 0;
  unsigned tokens = 0;
  // The token in hand first: the states reduced on it as on the name it reads
  // as.
  Word word{m.tok.begin(), offset(m.tok.end)};
  NodeCount record = m.tape.records();
  const auto term = m.tok.terminal();
  bool found = term < t.terminalCount && misspelt(word);
  for (NodeCount i = m.tape.records();
       i > _mark.records && tokens != kBackTokens && !spent();) {
    const CstNode& n = m.tape.at(--i);
    ++scanned;
    if (n.subtreeSize != 1 || n.isHidden() || n.isRecovered() ||
        n.begin == n.end)
      continue;
    ++tokens;
    if ((m.arms.count == 0 && term != kEndOfInput &&
         tokens < kValidateShifts) ||
        misspelt({n.begin, n.end})) {
      word = {n.begin, n.end};
      record = i;
      found = true;
    }
  }
  _work += scanned / kWorkBytes;
  if (spent() || !found) return true;
  _marked = Marked::back;
  _refused = m.tok;
  if (!unwind(record)) m.rewind(_mark);
  return stand(word);
}

// The machine's stack as the root of a search, queued as refused. The root of
// a machine set back reads on to the token refused.
void Repair::start() {
  // The search stands on the machine's stack, which only its plan changes.
  _stacks.clear({m.frames, static_cast<std::size_t>(m.top - m.frames)});
  _readings.clear();
  _links.clear();
  _heap.clear();
  if (!_plans.empty()) _plans = decltype(_plans){};
  _seen.clear();
  _passed.clear();
  if (!_completions.empty()) _completions = decltype(_completions){};
  _goals.clear();
  if (!_under.empty()) _under = decltype(_under){};
  _naming = 0;
  if (!_alsoOf.empty()) _alsoOf = decltype(_alsoOf){};
  _also.clear();
  _seq = 0;
  Candidate root;
  root.node = static_cast<std::uint32_t>(m.top - m.frames) - 1;
  root.at = m.at;
  root.tok = m.tok;
  root.indented = m.indented;
  _links.emplace_back();
  _reached = offset(m.at);
  // A fault a path left open goes on.
  root.fresh = !_fault.open;
  root.held = _marked != Marked::back;
  root.resume = 2 * m.under() + (root.held ? 1 : 0);
  // A machine stopped at a split the text left undecided: its actions are read
  // on before any edit.
  if (root.held) root.arms = m.arms;
  _readings.push_back(root);
  Work work = root.arms.count != 0 ? Work::fork : Work::read;
  // On the way, the search also tries the spellings of the words read again.
  if (!root.held && read(0) == Work::fork) work = Work::fork;
  queue(work == Work::fork ? 0 : kRereadCost, _readings[0], 0, work);
}

// The reading elected: a goal of the least cost, or with none before the work
// ran out, the one that went past the most of the author's tokens. A machine
// set back finds none: it goes on to the token refused, searched from there.
std::uint32_t Repair::run(bool& exhausted) {
  std::uint32_t furthest = kNoLink;
  std::uint64_t most = 0;
  std::uint32_t least = ~std::uint32_t{0};
  exhausted = false;
  while (!_heap.empty()) {
    throwIfCancelled(m.stop);
    std::ranges::pop_heap(_heap, kEntryAfter);
    const Entry e = _heap.back();
    _heap.pop_back();
    if (_readings[e.at].gone) continue;
    if (!_goals.empty() && e.f >= least) {
      if (e.f > least) break;
      const Candidate& first = _readings[_goals.front()];
      // At equal cost, a goal that was not refused stands for all that its
      // key comes before.
      if (first.cost == least && !first.held) {
        if (e.lost > first.lost) break;
        if (cost_order(e.f, e, least, first) > 0) continue;
      }
    }
    if (spent()) {
      exhausted = true;
      break;
    }
    if (e.work == Work::fork) {
      forks(e.at);
      continue;
    }
    if (e.work == Work::insertions) {
      insertions(e.at, e.rank);
      continue;
    }
    if (e.work == Work::replacement) {
      replacement(e.at, e.rank);
      continue;
    }
    const Candidate& x = _readings[e.at];
    if (const std::uint64_t went = std::uint64_t{x.tokens} + x.lost;
        furthest == kNoLink ||
        std::pair{went, x.at} > std::pair{most, _readings[furthest].at}) {
      furthest = e.at;
      most = went;
    }
    // A validated reading continues to the horizon, or to its next refusal:
    // that fault has a search of its own.
    if (x.goal() || (x.held && x.edits != 0 && x.tokens >= kHorizon)) {
      if (!x.done && !x.held && x.tokens < kHorizon) {
        // The reading that edits the text later goes first, and stands for
        // those it meets.
        if (e.work != Work::horizon) {
          TextOffset first = 0;
          for (auto link = e.at; _links[link].parent != kNoLink;
               link = _links[link].parent)
            if (_links[link].kind != Edit::arm) first = offset(_links[link].at);
          queue(e.f, x, e.at, Work::horizon, ~first);
          continue;
        }
        _readings[e.at].until = kHorizon;
        admit(e.at, read(e.at));
        continue;
      }
      least = std::min(least, x.total());
      _goals.push_back(e.at);
      continue;
    }
    // Queued as if a re-reading went on from it: with none, it costs a whole
    // edit.
    if (x.freeInserts == 0 && e.f < x.cost + kEditCost && !rereads(x) &&
        !spans(e.at)) {
      queue(x.cost + kEditCost, x, e.at, Work::read);
      continue;
    }
    expand(e.at);
  }
  exhausted = exhausted || spent();
  if (!_goals.empty()) return elect(exhausted);
  // With no goal at the end of the text, it closes what it can one step at a
  // time.
  if (m.tok.terminal() == kEndOfInput)
    if (const std::uint32_t closed = close_greedily(); closed != kNoLink)
      return closed;
  return _marked == Marked::back ? kNoLink : furthest;
}

// Each step reads the first token inserted that ends the text or lowers the
// fewest tokens completing the stack, else starts over with the constructs
// open on top given up. None where no frame is left.
std::uint32_t Repair::close_greedily() {
  const std::uint64_t limit = _limit;
  // Each step lowers that count or the frames kept: no share bounds them.
  _limit = ~std::uint64_t{0} / kWorkBytes;
  // Reading `e` read on, or the first arm of the split it stands at, where
  // `fits` takes it.
  const auto settled = [&](std::uint32_t e, auto&& fits) {
    const Work work = read(e);
    if (work == Work::read) return fits(e) ? e : kNoLink;
    if (work == Work::fork) {
      const Followed arms = split_at(_readings[e]);
      for (auto a = arms.begin; a != arms.end; ++a) {
        const std::uint32_t arm = child(
            e, {.choice = a - arms.begin, .kind = Edit::arm, .resume = a});
        if (read(arm) == Work::read && fits(arm)) return arm;
        discard(arm);
      }
    }
    return kNoLink;
  };
  std::uint32_t at = 0;
  std::uint32_t kept = _readings[0].node + 1;
  while (at != kNoLink && !_readings[at].done) {
    throwIfCancelled(m.stop);
    const std::uint64_t here = completion(_readings[at].node);
    const auto lowers = [&](std::uint32_t e) {
      return _readings[e].done || completion(_readings[e].node) < here;
    };
    std::uint32_t next = kNoLink;
    each_insert(_stacks.state(_readings[at].node), [&](std::uint16_t term) {
      const std::uint32_t made = invent(at, term, offset(m.end));
      next = settled(made, lowers);
      if (next != kNoLink) return false;
      discard(made);
      return true;
    });
    // Down to the deepest frame the search stood on whose state takes the
    // end, fewer than the last time.
    if (next == kNoLink) {
      std::uint32_t node = _stacks.parent(_readings[at].node);
      while (node != kNoStack && node >= _stacks.base())
        node = _stacks.parent(node);
      std::uint32_t keep = std::min(node + 1, kept - 1);
      while (keep != 0 &&
             !t.inSet(t.followOf[_stacks.state(keep - 1)], kEndOfInput))
        --keep;
      if (keep != 0) {
        kept = keep;
        next = child(0, {.kind = Edit::abandon, .resume = keep});
        Candidate& r = _readings[next];
        r.node = keep - 1;
        r.resume = 2 * _stacks.state(r.node) + 1;
        next = settled(next, [](std::uint32_t) { return true; });
      }
    }
    at = next;
  }
  _limit = limit;
  return at;
}

// The goal of the least total, then one whose last invention stands in no
// construct still open, then the one that went past the most of the author's
// tokens unless both read the whole text, then the least key and first rank.
std::uint32_t Repair::elect(bool& bounded) {
  const auto open = [&](const Candidate& r) {
    std::uint32_t node = r.node;
    while (node != kNoStack && node > r.invention) node = _stacks.parent(node);
    return r.invented != 0 && node == r.invention;
  };
  const auto order = [&](std::uint32_t one, std::uint32_t other) {
    const Candidate& a = _readings[one];
    const Candidate& b = _readings[other];
    auto k = a.total() <=> b.total();
    if (k == 0 && !(a.done && b.done))
      k = std::pair{open(a), b.tokens + b.lost} <=>
          std::pair{open(b), a.tokens + a.lost};
    return k != 0 ? k : cost_order(a.cost, a, b.cost, b);
  };
  std::uint32_t won = _goals.front();
  for (const std::uint32_t goal : _goals)
    if (const auto k = order(goal, won);
        k != 0 ? k < 0
               : before(part(goal, won), _readings[goal], _readings[won]))
      won = goal;
  // What reads as well as the winner names what its first written terminal
  // could have been.
  const Candidate& best = _readings[won];
  for (const std::uint32_t goal : _goals)
    if (order(goal, won) == 0) {
      name(goal);
      // Two that still stand apart: the horizon decided between them.
      bounded = bounded ||
                (_readings[goal].node != best.node && !best.done && !best.held);
    }
  return won;
}

// The path of `reading` as steps, one an edit.
void Repair::plan_path(std::uint32_t reading) {
  const auto order = [&](std::vector<ElementId>& names, ElementId first) {
    std::erase(names, first);
    std::ranges::sort(names, {},
                      [&](ElementId term) { return t.terminalOrder[term]; });
    names.erase(std::ranges::unique(names).begin(), names.end());
  };
  // Walk back from the goal. An edit closes the fault if the next edit
  // opens one; a split action carries only the cost to the next step.
  bool closes = _readings[reading].goal();
  auto cost = _readings[reading].cost;
  ElementId first = kNoElement;
  _plan.clear();
  for (; _links[reading].parent != kNoLink; reading = _links[reading].parent) {
    const Edit& edit = _links[reading];
    // The actions taken past the last edit are the parse's own to choose.
    if (edit.kind == Edit::arm && _plan.empty() &&
        _readings[reading].edits != 0)
      continue;
    _plan.push_back({edit, closes, cost - edit.cost});
    cost = edit.cost;
    if (edit.kind == Edit::arm) continue;
    first = writes(edit) ? edit.term : kNoElement;
    closes = edit.opens;
    if (const auto fault = _alsoOf.find(reading); fault != _alsoOf.end())
      order(fault->second, first);
  }
  if (first == kNoElement)
    _also.clear();
  else
    order(_also, first);
}

void Repair::open_span(TextOffset from, std::uint64_t least) {
  if (_spanLeast == kNoSpan) _spanBegin = _spanEnd = from;
  _spanLeast = std::min(_spanLeast, least);
}

void Repair::note_span() {
  if (_cost < _spanLeast) return;
  _spanLeast = kNoSpan;
  ParseDiagnostic n;
  n.kind = DiagnosticKind::Bounded;
  n.begin = _spanBegin;
  n.end = std::max(_spanEnd, _spanBegin);
  if (!_notes.empty() && _notes.back().end > n.end) n.end = _notes.back().end;
  _notes.push_back(std::move(n));
}

void Repair::note() {
  Fault& f = _fault;
  if (!f.open) return;
  ParseDiagnostic n;
  n.kind = DiagnosticKind::Deleted;
  n.element = f.resume;
  n.begin = f.begin;
  n.end = f.end;
  n.also = std::move(f.also);
  if (f.read != kNoElement || (f.first != kNoElement && f.del)) {
    n.kind = DiagnosticKind::Replaced;
    n.element = f.read != kNoElement ? f.read : f.first;
  } else if (f.first != kNoElement) {
    n.kind = DiagnosticKind::Inserted;
    n.element = f.first;
    n.begin = n.end = f.point;
  } else
    n.mixedIndent = f.mixedIndent;
  if (_spanLeast != kNoSpan && n.begin < _spanBegin) _spanBegin = n.begin;
  _notes.push_back(std::move(n));
  f = Fault{};
}

// `token` written in place of the one in hand, with the reductions it makes: a
// split whose actions the text refuses all goes on from the first. False where
// the states refuse it: the token in hand is back.
bool Repair::write_token(Token token) {
  const Token held = m.tok;
  m.tok = token;
  m.resume = 2 * m.under() + 1;
  Exit exit = t.repair(m);
  for (; exit == Exit::split; exit = t.repair(m)) {
    const std::uint32_t arm = split_arm();
    m.resume = arm != kNoStack ? arm : m.arms.first;
  }
  if (exit == Exit::shifted) return true;
  m.tok = held;
  m.resume = 2 * m.under() + 1;
  return false;
}

// Whether the path's next step is the action taken at the split the states
// stand at.
bool Repair::arm_here() const {
  return !_plan.empty() && _plan.back().edit.kind == Edit::arm &&
         _plan.back().edit.matches(m);
}

// The action a split goes on from: the path's, where its next step is taken
// there, else the text read ahead's; none where the text refuses them all.
std::uint32_t Repair::split_arm() {
  if (arm_here()) {
    const auto resume = _plan.back().edit.resume;
    _cost += _plan.back().cost;
    _plan.pop_back();
    return resume;
  }
  return arm(m);
}

// The token insertion `edit` writes, before the token in hand, which the
// states then read again.
bool Repair::write_insert(Edit edit) {
  // The trivia read past the point is read again with the token in hand.
  const char* const from = std::exchange(m.at, point(m.at));
  const auto past = m.pending_from(offset(m.at));
  const std::vector<Machine::Hidden> later(past, m.pending.end());
  m.pending.erase(past, m.pending.end());
  edit.at = m.at;
  if (write_token(edit.written(m))) return true;
  m.at = from;
  m.pending.insert(m.pending.end(), later.begin(), later.end());
  return false;
}

// Advance past deleted text or repaired trivia and return where its hidden
// record begins: for trivia deleted past another edit of its fault, where the
// fault began, or where the last record ends if that is further.
TextOffset Repair::skip(const Edit& edit) {
  TextOffset begin = std::max(m.tok.begin(), offset(m.at));
  const TextOffset end = edit.end;
  // What was closed on the token stands before it.
  if (m.waiting(begin) != m.tape.records()) m.settle(begin);
  if (edit.kind == Edit::del) {
    indentation_dropped(m.indented, m.tok);
    if (t.terminalTrivia[edit.term] != Trivia::none && !edit.opens)
      begin = std::min(begin, std::max(_fault.point, m.written()));
    const auto from = m.pending_from(begin);
    m.pending.erase(from, m.pending.end());
    m.hide(begin, m.src + std::max(end, begin), kSkippedElement);
  } else if (t.terminalTrivia[edit.term] == Trivia::hidden && end > begin) {
    m.hide(begin, m.src + end, t.terminalEntry[edit.term]);
  }
  m.at = std::max(m.at, m.src + end);
  m.resume = 2 * m.under();
  return begin;
}

bool Repair::write(const Step& st) {
  _marked = Marked::stale;
  // The action the path took at a split, where the text read ahead could not
  // tell.
  if (st.edit.kind == Edit::arm) {
    m.resume = st.edit.resume;
    _cost += st.cost;
    return true;
  }
  if (st.edit.kind == Edit::abandon) {
    note();
    give_up(st.edit.resume);
    _cost += st.cost;
    return true;
  }
  Fault& f = _fault;
  if (st.edit.opens) {
    note();
    const auto link = static_cast<std::uint32_t>(&st.edit - _links.data());
    if (const auto fault = _alsoOf.find(link); fault != _alsoOf.end())
      _also = std::move(fault->second);
  }
  if (!f.open) {
    f.open = true;
    f.point = m.at != m.src ? offset(m.at) : m.tok.begin();
    f.begin = f.end = m.tok.begin();
  }
  // The first edit that takes bytes says where the fault begins.
  const bool taken = f.read != kNoElement || f.del;
  // The terminal the note names lists what the path's first written
  // terminal could as cheaply have been, when it is that one.
  if (st.edit.kind == Edit::ins) {
    if (!write_insert(st.edit)) return false;
    if (f.first == kNoElement) {
      f.first = st.edit.term;
      if (f.read == kNoElement) f.also = std::exchange(_also, {});
    }
  } else if (st.edit.kind != Edit::del) {
    const TextOffset begin = m.tok.begin();
    if (st.edit.kind == Edit::skip)
      skip(st.edit);
    else if (!write_token(st.edit.written(m)))
      return false;
    if (st.edit.kind == Edit::skip || f.first != kNoElement ||
        f.read != kNoElement)
      f.also.clear();
    else
      f.also = std::exchange(_also, {});
    f.read = st.edit.term;
    if (!taken) f.begin = begin;
    f.end = st.edit.end;
  } else {
    if (!taken) {
      f.begin = m.tok.begin();
      f.mixedIndent = (m.tok.head & kMixedIndent) != 0;
    }
    f.del = true;
    f.begin = std::min(f.begin, skip(st.edit));
    f.end = offset(m.at);
    const std::uint16_t mode = t.stateMode[m.under()];
    f.resume = m.next_token(m.at, mode, m.indented, offset(m.end)).terminal();
  }
  _cost += st.cost;
  if (st.closes) note();
  m.stood(_stands, _stands.empty() ? 0 : m.kept(_stoodOn), _refusedAt);
  _stoodOn = m.tape.records();
  return true;
}

// The first edit that holds, with no search: the token in hand dropped. Where
// the readings read ahead all fell well past it, the one that read furthest
// leads there first.
bool Repair::degrade() {
  // A way back follows the same plan: it is marked where the machine sets out.
  if (follow_furthest(m)) {
    _marked = Marked::stale;
    return true;
  }
  // No token read since the last of them: the same fault goes on.
  if (m.at != _degradedAt) note();
  open_span(m.tok.begin(), _cost + kRereadCost);
  if (m.tok.terminal() != kEndOfInput) {
    const Dropped dropped =
        deleted(ModeLexer(m, m.under()), m.indented, m.tok, kNoStack);
    const Edit deletion{.kind = Edit::del, .end = offset(dropped.tok.end)};
    write({deletion, false, kEditCost});
    _degradedAt = m.at;
    _spanEnd = offset(m.at);
    return true;
  }
  note();
  return false;
}

// The constructs open at the end of the text given up down to `keep` frames,
// the text they read skipped. Those given up at the end are one fault.
void Repair::give_up(std::uint32_t keep) {
  if (_givenUpNote == ~std::size_t{0}) {
    _givenUpNote = _notes.size();
    ParseDiagnostic& n = _notes.emplace_back();
    n.kind = DiagnosticKind::Incomplete;
    each_insert(m.under(), [&](std::uint16_t term) {
      n.element = term;
      return false;
    });
    n.begin = n.end = offset(m.end);
  }
  ParseDiagnostic& note = _notes[_givenUpNote];
  // The tape ends on the last symbol kept, as a reduction reads it. What
  // follows, to the end of the text given up, waits as one skipped leaf.
  NodeCount from = m.frames[keep].open;
  while (from != m.frames[keep - 1].open &&
         m.tape.at(from - 1).element() >= kSkippedElement)
    --from;
  Machine::Hidden skipped{~TextOffset{0}, 0, kSkippedElement};
  for (NodeCount r = from; r < m.tape.records(); ++r) {
    const CstNode& leaf = m.tape.at(r);
    if (leaf.subtreeSize != 1 || leaf.begin == leaf.end) continue;
    skipped.begin = std::min(skipped.begin, leaf.begin);
    skipped.end = std::max(skipped.end, leaf.end);
    if (leaf.element() < kSkippedElement)
      note.begin = std::min(note.begin, leaf.begin);
  }
  if (skipped.begin < skipped.end) {
    m.leafRoom = 0;
    m.keptPending = 0;
    // Skipped text waiting first follows it: the two are one leaf.
    if (!m.pending.empty() && m.pending.front().entry == kSkippedElement)
      m.pending.front() = {skipped.begin,
                           std::max(skipped.end, m.pending.front().end),
                           kSkippedElement};
    else
      m.pending.insert(m.pending.begin(), skipped);
  }
  m.tape.truncate(from);
  _stoodOn = std::min(_stoodOn, from);
  m.top = m.frames + keep;
  m.resume = 2 * m.under() + 1;
}

// The next step of the plan written: false where the states refuse it, and
// the plan is dropped.
bool Repair::apply() {
  const Step step = _plan.back();
  _plan.pop_back();
  if (!write(step)) {
    _plan.clear();
    return false;
  }
  if (_plan.empty() && _fault.open) _openAt = m.at;
  if (_degraded) _degradedAt = m.at;
  if (_spanLeast != kNoSpan) {
    _spanEnd = offset(m.at);
    if (_plan.empty() && !_fault.open && !_degraded) note_span();
  }
  return true;
}

// The first step of the elected path written, the rest planned; `bound`
// says a work bound decided the election.
bool Repair::take(std::uint32_t elected, bool bound) {
  const bool back = _marked == Marked::back;
  if (back) _marked = Marked::used;
  const TextOffset from = (back ? _refused : m.tok).begin();
  const std::uint64_t least = std::uint64_t{_cost} + kRereadCost;
  if (bound) open_span(from, least);
  _degraded = _work > kWorkPerParse;
  if (elected != kNoLink) plan_path(elected);
  // A machine set back reads on: to the word the path edits first, or by the
  // parse's own way to the token it was refused.
  if (back) {
    if (_plan.empty()) {
      m.rewind(_mark);
    } else {
      m.forget(m.at);
      m.resume = 2 * m.under();
    }
    return true;
  }
  if (!_plan.empty()) {
    if (apply()) return true;
    _degraded = true;
  }
  open_span(from, least);
  return degrade();
}

bool Repair::pause() {
  throwIfCancelled(m.stop);
  _refusedAt = std::max(_refusedAt, m.tok.begin());
  // What was read ahead of the token refused says nothing past an edit.
  m.plan.clear();
  m.planned = 0;
  // The plan's next step is taken where it was made; elsewhere the plan is
  // dropped.
  if (!_plan.empty()) {
    const Edit& edit = _plan.back().edit;
    if (edit.matches(m) && apply()) return true;
    _plan.clear();
  }
  // Out of work, there is no search but at the end of the text, where no
  // token can be dropped: the end has a share of its own, however many
  // searches it takes.
  const bool end = m.tok.terminal() == kEndOfInput;
  if (_degraded && !end) return degrade();
  if (_openAt != m.at) {
    note();
    note_span();
  }
  _openAt = nullptr;
  if (end && _endLimit == 0) _endLimit = _work + kWorkPerSearch;
  _limit = end ? _endLimit : kWorkPerParse;
  // A search leaves half of the work to the faults after its own.
  if (!end) _limit = _work + room() / 2;
  // A repair may start before the word the machine refused.
  if (!back()) return take(kNoLink, false);
  start();
  // Nor does what a machine set back read ahead on its way.
  m.plan.clear();
  m.planned = 0;
  bool exhausted = false;
  const std::uint32_t elected = run(exhausted);
  return take(elected, exhausted);
}

// The states read on.
Exit Repair::onward() {
  const bool word = !_plan.empty() && _plan.back().edit.word;
  if (_marked == Marked::stale && (_plan.empty() || word)) {
    m.checkpoint(_mark);
    _marked = Marked::fresh;
  }
  // The next step edits a word the states read: the machine is stood before
  // it in the state the step was made in, or else reads on without the plan.
  if (word) {
    const Edit& edit = _plan.back().edit;
    if (_marked != Marked::stale &&
        stand({edit.tok.begin(), offset(edit.tok.end)}) && edit.matches(m))
      return Exit::refused;
    _plan.clear();
    if (_marked != Marked::stale) m.rewind(_mark);
  }
  // The states stop at a split where the path's next step takes an action,
  // which the next pause writes.
  const Exit exit = engine::run(m, false, [&] { return arm_here(); });
  return exit == Exit::split ? Exit::refused : exit;
}

void Repair::finish(CstBuilder& builder) {
  note();
  note_span();
  for (ParseDiagnostic& n : _notes)
    builder.noteRepair(n.kind, n.element, n.begin, n.end, std::move(n.also),
                       n.mixedIndent);
  if (!_stands.empty()) m.stood_in(_stands);
  builder.keepStands(std::move(_stands));
}

}  // namespace

bool repair(Repairer& machine, CstBuilder& builder, const Language& language) {
  Repair search(machine, language);
  Exit exit = Exit::refused;
  while (exit == Exit::refused && search.pause()) exit = search.onward();
  search.finish(builder);
  return exit == Exit::accepted;
}

}  // namespace cursiv::engine
