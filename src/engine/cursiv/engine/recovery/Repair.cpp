#include "cursiv/engine/recovery/Repair.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Repairer.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/engine/recovery/Typos.hpp"
#include "cursiv/engine/recovery/Unclosed.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/text/scalar_at.hpp"

namespace cursiv::engine {

bool Machine::spells(Token tok) {
  const auto terminal = tok.terminal();
  const char* const begin = src + tok.begin(*this);
  const auto scope = t.sectionOf(under());
  Machine& body = scope.mode == kNoToken ? *this : section_reader(scope);
  Machine& input =
      body.outer && terminal == scope.close ? body.host_reader(begin) : body;
  if (tok.end > input.end) return false;
  const char* const last =
      tok.end + std::min<std::ptrdiff_t>(
                    input.end - tok.end,
                    std::numeric_limits<decltype(LexAccept::back)>::max());
  // The matcher entries tried: a terminal has three branches at most.
  std::array<std::uint16_t, 3> tried{};
  std::size_t ntried = 0;
  std::uint16_t state = 1;
  for (const char* q = begin;; ++q) {
    if (q >= input.mark) input.watch(q);
    const auto& s = t.lexStates[state];
    if (!t.inSet(s.reach, terminal)) return false;
    if (s.accept && (q >= tok.end || t.match)) {
      for (const LexAccept& a : std::ranges::equal_range(
               t.endings(s.accept), terminal, {}, &LexAccept::term)) {
        if (a.guard == LexTest::match) {
          if (std::find(tried.begin(), tried.begin() + ntried, a.waits) !=
              tried.begin() + ntried)
            continue;
          tried[ntried++] = a.waits;
          if (input.match(a.waits, begin, tok.end)) return true;
        } else if (q - tok.end == a.back &&
                   input.allows(a.guard, a.back, a.waits, q)) {
          return true;
        }
      }
    }
    if (q == last) return false;
    state = t.transition(state, t.byteClass[byte_at(q)]);
    if (!state) return false;
  }
}

namespace {

constexpr std::uint32_t kNoLink = 0xFFFFFFFFu;
constexpr std::uint32_t kNoReading = 0xFFFFFFFFu;

// What an insertion or a deletion costs, and a cheaper deletion: of trivia a
// region refused on one line, or of a token that meant nothing, such as stray
// punctuation, in a run of them.
constexpr std::uint32_t kEditCost = 8;
constexpr std::uint32_t kSpanCost = 2;
// The bytes of a walk, or the frames of a stack, one unit of work pays for.
constexpr std::uint64_t kWorkBytes = 32;
// A stack no tokens complete.
constexpr std::uint64_t kNoCompletion = ~std::uint64_t{0};
// The work a parse may spend on its repairs: a floor and a share a byte, up
// to what bounds its latency; and the most one search takes of it.
constexpr std::uint64_t kWorkFloor = std::uint64_t{1} << 16;
constexpr std::uint64_t kWorkPerByte = 64;
constexpr std::uint64_t kWorkPerParse = std::uint64_t{1} << 21;
constexpr std::uint64_t kWorkPerSearch = std::uint64_t{1} << 19;
// The tokens a search reads past where it set out before it weighs its
// readings: one refused on the way repairs there the fault it met.
constexpr std::uint32_t kHorizon = 1024;
// The tokens before the one refused a search looks back over for a keyword
// misspelt, and the rank of its readings: behind the edits of that token.
constexpr unsigned kBackTokens = 8;
constexpr std::uint32_t kBackChoice = 0x40000000u;

// Where a reading stands in the fault it repairs, `(ins)* (rep | del+)?`, in
// the order a fault goes through them.
enum class Phase : std::uint8_t { beforeEdit, inserting, discardOnly };

// The work queued for a reading, or none when its attempt was refused.
enum class Work : std::uint8_t { none, read, fork, insertions, replacement };

// One edit of a path, and where it was made.
struct Edit {
  // A token inserted; the author's text read as a terminal (`rep`, `substitute`
  // if respelled) or refused trivia (`skip`); the token in hand dropped
  // (`del`); open constructs abandoned; a split's action (`arm`).
  enum Kind : std::uint8_t {
    root,
    ins,
    rep,
    skip,
    del,
    abandon,
    arm,
    substitute
  };
  std::uint32_t parent = kNoLink;
  // Its place among the edits of its reading: the lower ranks first.
  std::uint32_t choice = 0;
  Kind kind = root;
  // The first edit of a fault.
  bool opens = false;
  // Made of a word the states read: the machine is stood before it first.
  bool word = false;
  // The terminal inserted, or the one the bytes up to `end` are read as.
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
    Token result = token(tok.begin(m), m.src + end, term);
    result.head |= kReplaced | kTold;
    if (kind == substitute && (m.t.terminalRank[term] & 1))
      result.head |= kLiteralBranch;
    return result;
  }
};

// Whether the edit writes a terminal there: an insertion or a reading as one.
constexpr bool writes(const Edit& e) {
  return e.kind == Edit::ins || e.kind == Edit::rep ||
         e.kind == Edit::substitute;
}

enum class Pin : std::uint8_t { none, invented, reread };

struct Word {
  TextOffset begin, end;
};

struct Candidate : Reading {
  // The key: what its edits cost, the tokens they invented that no state
  // needed, the author's tokens they lost, how many they are, the faults
  // they make and the tokens they invented.
  std::uint32_t cost = 0;
  std::uint32_t unneeded = 0;
  std::uint32_t lost = 0;
  std::uint32_t edits = 0;
  std::uint32_t faults = 0;
  std::uint32_t invented = 0;
  // The author's tokens it read since the search set out, and once it
  // validated, those it reads on to.
  std::uint32_t tokens = 0;
  std::uint32_t until = 0;
  // The representative of an equal reading on its way to the horizon.
  std::uint32_t joined = 0;
  // The least edit a goal owes where a new search can revisit an earlier word.
  std::uint32_t owed = 0;
  // The last two words read on the way to the horizon.
  Word previous{}, last{};
  // Where the text was read up to at the refusal it repairs: it validates
  // on the tokens past it.
  TextOffset past = 0;
  // In a run of insertions on the cheapest completion of the stack, the fewest
  // tokens that complete the stack its last one left: the next costs nothing
  // where it lowers that.
  std::uint64_t freeInserts = 0;
  // Real tokens read since its last edit, as far as a goal counts them.
  std::uint8_t shifts = 0;
  Phase phase = Phase::beforeEdit;
  bool held = false;
  // The token it holds is one an edit put there: invented, or the author's
  // bytes read again. An invented one shifted, whether its state needed it.
  Pin pin = Pin::none;
  bool due = false;
  bool done = false;
  // No edit since its last token: the next one opens a fault.
  bool fresh = true;
  bool gone = false;

  [[nodiscard]] bool goal() const { return done || shifts >= kValidateShifts; }
};

// Work queued at `f`, with its key, source reading and first edit rank.
struct Entry {
  std::uint32_t f, unneeded, lost, edits, faults, invented, seq, at;
  std::uint32_t rank;
  Work work;
};

// What readings cost: their edits, then the author's tokens they lost, how
// many edits and faults they make and the tokens they invented.
template <class A, class B>
std::strong_ordering cost_order(std::uint32_t costA, const A& a,
                                std::uint32_t costB, const B& b) {
  if (costA != costB) return costA <=> costB;
  if (a.lost != b.lost) return a.lost <=> b.lost;
  if (a.edits != b.edits) return a.edits <=> b.edits;
  if (a.faults != b.faults) return a.faults <=> b.faults;
  return a.invented <=> b.invented;
}

// The key: at one cost and one loss of the author's tokens, the readings
// that invented fewer tokens no state needed first.
template <class A, class B>
std::strong_ordering key_order(std::uint32_t costA, const A& a,
                               std::uint32_t costB, const B& b) {
  if (costA == costB && a.lost == b.lost && a.unneeded != b.unneeded)
    return a.unneeded <=> b.unneeded;
  return cost_order(costA, a, costB, b);
}

// Edits queued to be made once a reading that costly is asked for.
constexpr bool deferred(Work work) {
  return work == Work::insertions || work == Work::replacement;
}

// The least key first; at one key, readings before the deferred edits that
// at best tie them; then the first queued.
constexpr auto kEntryAfter = [](const Entry& a, const Entry& b) {
  const auto k = key_order(a.f, a, b.f, b);
  if (k != 0) return k > 0;
  return deferred(a.work) != deferred(b.work) ? deferred(a.work)
                                              : a.seq > b.seq;
};

// What tells two readings apart: those of one future read on alike.
struct Future {
  std::uint64_t stack;
  std::uint64_t token;
  std::uint64_t flags;
  std::uint64_t indented;
  TextOffset past;
  bool operator==(const Future&) const = default;
};
struct FutureHash {
  std::size_t operator()(const Future& f) const {
    return static_cast<std::size_t>(
        (f.stack * 0x9E3779B97F4A7C15ull) ^ std::rotl(f.token, 29) ^
        std::rotl(f.flags, 47) ^ std::rotl(f.indented, 13) ^
        (std::uint64_t{f.past} << 17));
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

// The ends an unclosed token's readings may stop at, found one at a time:
// line ends twice as many lines on each time where it spans several lines,
// each place that cuts no word where it ends with its line, else its own end.
struct Ends {
  enum Regime : std::uint8_t { none, lines, line, last };
  std::vector<TextOffset> found;
  TextOffset scanned = 0;
  Regime regime = none;
  bool done = false;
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
  // With `backs`, a search may set the machine back before a word it read.
  Repair(Machine& machine, bool backs)
      : m(machine),
        t(machine.t),
        _budget(
            std::min(static_cast<std::uint64_t>(m.end - m.src) * kWorkPerByte +
                         kWorkFloor,
                     kWorkPerParse)),
        _backs(backs),
        _marked(backs ? Marked::fresh : Marked::stale) {}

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
      if (const auto names = _under.find(path); names != _under.end()) {
        for (const ElementId term : names->second)
          _named.erase(std::uint64_t{path} << 32 | term);
        _under.erase(names);
      }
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
            std::uint64_t{r.indented.level} << 32 | r.indented.bracket, r.past};
  }

  // Stop before an unread word. The prefix has its own end of text, so
  // keep the full input's matcher results apart until it is restored.
  template <class Run, class Reads>
  bool stood(Word word, const Run& run, Reads&& reads) {
    const char* const cut = m.src + word.begin;
    if (run.at > cut) return false;
    const char* const whole = m.end;
    const std::uint16_t ended = m.ended;
    auto matches = std::move(m.matchings);
    if (m.conditions && !_plans.empty()) _plans = decltype(_plans){};
    m.read_to(cut, t.terminalCount);
    const Exit exit = reads();
    m.read_to(whole, ended);
    m.matchings = std::move(matches);
    return exit == Exit::refused && run.at <= cut &&
           run.tok.terminal() == t.terminalCount &&
           run.tok.begin(m) == word.begin;
  }
  // `word` in hand as a token of no terminal: an edit of it is made on that.
  [[nodiscard]] Token unread(Word word) const {
    return token(word.begin, m.src + word.end, t.terminalCount);
  }

  // The search.
  bool back();
  void forth();
  bool stand(Word word);
  [[nodiscard]] bool misspelt(Word word);
  [[nodiscard]] bool separator(const char* p) const {
    return byte_at(p) < 0x80 && !m.word_at(p);
  }
  [[nodiscard]] Word reopened(ModeLexer mode, Word word,
                              std::uint16_t term = kNoToken);
  void misread(std::uint32_t at, std::uint32_t read, Exit exit);
  bool start();
  std::uint32_t run(bool& exhausted);
  std::uint32_t close_greedily();
  void expand(std::uint32_t at);
  bool insertions(std::uint32_t from, std::uint32_t rank, bool required);
  enum class Reread : std::uint8_t { plain, lossless, adjacent };
  bool reread(std::uint32_t from, Edit edit, std::uint32_t cost,
              Reread how = Reread::plain);
  void delimiters(std::uint32_t at, ModeLexer mode, std::uint32_t& choice);
  void lexical(std::uint32_t at, ModeLexer mode, std::uint32_t& choice);
  void replacement(std::uint32_t from, std::uint32_t rank);
  bool more_ends(Ends& ends, TextOffset p, const Unclosed& reading);
  [[nodiscard]] bool cuts(TextOffset at) const;
  ModeLexer lexer(const Candidate& r) const {
    return {m, _stacks.state(r.node), r.indented};
  }
  Unclosed unclosed_at(ModeLexer mode, TextOffset at);
  bool walk_unclosed(const ModeLexer& mode, TextOffset at, Unclosed& out);
  [[nodiscard]] Token mode_token(std::uint16_t mode, TextOffset at,
                                 std::uint16_t start = 1);
  // How far a walk from `at` may read on what the search's share has left.
  [[nodiscard]] std::uint64_t lex_room() const {
    return (_limit > _work ? _limit - _work : 0) * kWorkBytes;
  }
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
      Token result{nullptr, 0};
      if (complete) {
        result = walk(m);
      } else {
        Machine probe(t, {m.src, at + width}, m.tape, m.stop);
        probe.matchTies = m.matchTies;
        probe.ended = t.terminalCount;
        result = walk(probe);
        complete = probe.endReads == 0 && result.end != probe.end;
        if (complete && result.hasGroup())
          m.matchTies = std::move(probe.matchTies);
      }
      _work +=
          std::max<std::uint64_t>(1, (width + kWorkBytes - 1) / kWorkBytes);
      if (complete) return result;
      if (lex_room() <= width) break;
    }
    _work = std::max(_work, _limit + 1);
    return std::nullopt;
  }
  [[nodiscard]] TextOffset walk_bound(TextOffset at) const {
    return at + std::min<std::uint64_t>(lex_room(), offset(m.end) - at);
  }
  void charge(const LexWork& work) {
    _work += 1 + work.read / kWorkBytes;
    if (work.cut) _work = std::max(_work, _limit + 1);
  }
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
           !meant(ModeLexer(m, _links[link].state, _readings[link].indented),
                  _links[link].tok);
  }
  // Whether token `tok` in state `state` carries what the author meant: a word,
  // or text the fault mode reads as a named terminal.
  [[nodiscard]] bool meant(ModeLexer mode, Token tok) {
    if (m.word_at(m.src + tok.begin(m))) return true;
    const Token whole = tok.terminal() < t.terminalCount
                            ? tok
                            : mode_token(mode.fault().mode, tok.begin(m));
    return whole.terminal() < t.terminalCount && (m.rank(whole) & 1) != 0;
  }
  std::uint32_t child(std::uint32_t from, Edit edit);
  [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> split_at(
      const Candidate& r);
  void forks(std::uint32_t at);
  std::uint32_t invent(std::uint32_t from, std::uint16_t term,
                       std::uint32_t choice);
  Work read(std::uint32_t at);
  Exit step(Candidate& r, Token* taken = nullptr,
            std::span<const std::uint32_t>* rest = nullptr);
  void admit(std::uint32_t at, Work work);
  bool merge(std::uint32_t at, std::uint32_t& kept);
  void queue(std::uint32_t f, const Candidate& r, std::uint32_t at, Work work,
             std::uint32_t rank = 0);
  [[nodiscard]] Parting part(std::uint32_t a, std::uint32_t b) const;
  std::uint64_t completion(std::uint32_t node);
  [[nodiscard]] bool before(const Parting& p) const;
  bool tie(std::uint32_t kept, std::uint32_t other, bool rankPaths);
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
  Exit shift(bool repairs);
  bool write_token(Token token);
  bool write_insert(const Edit& edit);
  TextOffset skip(const Edit& edit);
  bool take(std::uint32_t elected, bool bound);
  bool apply();
  bool degrade();
  void give_up(std::uint32_t keep);
  void note();
  void open_span(TextOffset from, std::uint64_t least);
  void note_span();

  Machine& m;
  const Tables& t;

  // The work the parse may spend on repairs, what it spent, and where the
  // search under way stops. Spent, every later fault takes the first edit
  // that holds.
  std::uint64_t _budget;
  std::uint64_t _work = 0;
  std::uint64_t _limit = 0;
  bool _degraded = false;

  // The machine as it last set out to read after an edit, where a search
  // sets it back: stale once an edit is written, back while a search has it
  // stand before a word it read, used once one did.
  enum class Marked : std::uint8_t { stale, fresh, back, used };
  const bool _backs;
  Marked _marked;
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
  // What the machine was refused when it was set back: the token, where it
  // stood in the indentation and the states under it.
  Token _refused{nullptr, 0};
  Indented _refusedIn{};
  std::vector<std::uint32_t> _refusedOn;

  // Where the searches at the end of the text stop, once one has begun.
  std::uint64_t _endLimit = 0;
  // Index new stacks directly. Original frames and completions after
  // a nonterminal use the sparse table.
  std::unordered_map<std::uint64_t, std::uint64_t> _completions;
  std::vector<std::uint64_t> _stackCosts;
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
  // The last decision at each split and position, charged alike on every path.
  struct Plan {
    SplitSite site{};
    std::uint64_t work = 0;
    std::vector<std::uint32_t> arms;
  };
  Plan _scratch;
  std::unordered_map<std::uint64_t, Plan> _plans;
  // Each candidate owns the edit at the same index.
  std::vector<Candidate> _readings;
  std::vector<Edit> _links;
  std::vector<Entry> _heap;
  std::uint32_t _seq = 0;
  std::unordered_map<Future, std::uint32_t, FutureHash> _seen;
  // Per future a reading passed on its way to the horizon, the one that did.
  std::unordered_map<Future, std::uint32_t, FutureHash> _passed;
  // Per token shifted past an edit, the least cost a reading shifted it at.
  std::unordered_map<TextOffset, std::uint32_t> _shifted;
  // The goals of the least cost.
  std::vector<std::uint32_t> _goals;
  // Per link, the first terminals written by the paths dropped for one as
  // cheap that goes through it; and what the elected path's first could as
  // cheaply have been.
  std::unordered_map<std::uint32_t, std::vector<ElementId>> _under;
  // Per first edit of a later fault of the path, what its first written
  // terminal could as cheaply have been.
  std::unordered_map<std::uint32_t, std::vector<ElementId>> _alsoOf;
  std::vector<ElementId> _also;
  std::unordered_set<std::uint64_t> _named;
  // For one call: the misspellings of a walk the search's share cut, which
  // are not all of them, and the lexer states a walk asks about.
  std::vector<Typo> _cutTypos;
  LexVisits _visits;

  // What the text reads as, kept for the whole repair: no entry depends on a
  // search's stacks or comes from a walk its share cut. Per mode and place,
  // the misspellings there.
  std::unordered_map<std::uint64_t, std::vector<Typo>> _typos;
  // The terminals read as literals, and per fault mode and place whether the
  // word there misspells one.
  std::vector<std::uint64_t> _literals;
  std::map<std::tuple<std::uint16_t, TextOffset, TextOffset>, bool> _misspelt;
  // Modes that agree on all visited states share a walk at the same offset.
  // A token also depends on the state its walk started in.
  struct Walk {
    std::uint16_t mode;
    Unclosed found;
    std::uint32_t first;
    std::uint32_t count;
  };
  std::unordered_map<std::uint64_t, Unclosed> _unclosed;
  std::unordered_map<TextOffset, std::vector<Walk>> _walks;
  std::vector<std::uint16_t> _walked;
  std::unordered_map<std::uint64_t, Ends> _ends;
  std::unordered_map<std::uint64_t, Token> _modeTokens;
  std::map<std::tuple<std::uint64_t, std::uint16_t, bool>, Dropped> _unread;

  std::vector<Step> _plan;
  // What the edits written cost, and what they did when the plan was made.
  std::uint32_t _cost = 0;
  std::uint32_t _costBase = 0;
  Fault _fault;
  std::vector<ParseDiagnostic> _notes;
  // Where a path that stopped inside a fault left the text, and where the
  // last edit made without a search did.
  const char* _openAt = nullptr;
  const char* _degradedAt = nullptr;
  // The note of the constructs given up, none before one is.
  std::size_t _givenUpNote = ~std::size_t{0};
  // A span a work bound decided, said once its path is written and the
  // edits cost `_spanLeast` at least.
  bool _spanOpen = false;
  TextOffset _spanBegin = 0;
  TextOffset _spanEnd = 0;
  std::uint64_t _spanLeast = ~std::uint64_t{0};
};

void Repair::queue(std::uint32_t f, const Candidate& r, std::uint32_t at,
                   Work work, std::uint32_t rank) {
  const bool opens =
      r.fresh && (deferred(work) || (work == Work::read && !r.goal()));
  // A deferred entry counts the edit it makes where that edit costs.
  _heap.push_back({f, r.unneeded, r.lost,
                   r.edits + (deferred(work) && f != r.cost ? 1u : 0u),
                   r.faults + (opens ? 1u : 0u),
                   r.invented + (work == Work::insertions ? 1u : 0u), _seq++,
                   at, rank, work});
  std::ranges::push_heap(_heap, kEntryAfter);
}

// The fewest tokens completing this stack. Each child starts lower with
// a nonterminal, so only the root can grow _stackCosts and move its entries.
std::uint64_t Repair::completion(std::uint32_t node) {
  constexpr auto kUnknown = kNoCompletion - 1;
  const auto enter = [&](std::uint32_t n,
                         std::uint16_t read) -> std::uint64_t& {
    const auto index = n - _stacks.base();
    const bool direct = read == KernelCost::kNone && n >= _stacks.base();
    if (direct && index >= _stackCosts.size())
      _stackCosts.resize(index + 1, kUnknown);
    auto& least =
        direct
            ? _stackCosts[index]
            : _completions.try_emplace(std::uint64_t{n} << 16 | read, kUnknown)
                  .first->second;
    if (least == kUnknown) {
      const auto kernel = t.kernelOf[_stacks.state(n)];
      _completionFrames.push_back(
          {n, read, kernel, t.kernelAt[kernel], 0, &least});
      least = kNoCompletion;
    }
    return least;
  };
  const auto& result = enter(node, KernelCost::kNone);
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
      const auto start = _stacks.down<true>(frame.node, item.dot, nullptr);
      if (start == kNoStack) continue;
      frame.pending = prefix + item.tail;
      below = enter(start, item.lhs);
    }
    if (below != kNoCompletion)
      least = std::min(least, below + prefix + item.tail);
  }
  return result;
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

// Whether the first path of `p` ranks before the second: the one that edits
// the text later, keeping more of it as written; then the lower choice where
// they part, and a path that ends there first.
bool Repair::before(const Parting& p) const {
  if (p.a == kNoLink || p.b == kNoLink) return p.a == kNoLink && p.b != kNoLink;
  if (p.editA != p.editB)
    return p.editA == nullptr || (p.editB != nullptr && p.editA > p.editB);
  return _links[p.a].choice != _links[p.b].choice
             ? _links[p.a].choice < _links[p.b].choice
             : p.a < p.b;
}

// Transfer the losing path's names to the winner. Both edit histories stay
// immutable.
bool Repair::tie(std::uint32_t kept, std::uint32_t other, bool rankPaths) {
  if (!rankPaths && _under.empty()) return false;
  const Parting p = part(other, kept);
  const bool wins = rankPaths && before(p);
  if (_under.empty()) return wins;
  const auto branch = wins ? p.a : p.b;
  const auto winner = wins ? other : kept;
  const auto target = branch == kNoLink ? winner : branch;
  for (auto link = wins ? kept : other; link != p.shared;
       link = _links[link].parent) {
    if (const auto it = _under.find(link); it != _under.end()) {
      const auto& names = it->second;
      for (const ElementId term : names) add_name(target, term);
      _work += names.size();
    }
  }
  return wins;
}

void Repair::add_name(std::uint32_t path, ElementId term) {
  if (term != kNoElement &&
      _named.insert(std::uint64_t{path} << 32 | term).second)
    (path == kNoLink ? _also : _under[path]).push_back(term);
}

// Collect the alternatives the path's links hold, each for the fault its link
// is of: the first fault's for its note, the others' under their first edit.
void Repair::name(std::uint32_t path) {
  std::vector<ElementId> held;
  std::uint32_t first = kNoLink;
  for (std::uint32_t l = path; _links[l].parent != kNoLink;
       l = _links[l].parent) {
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
  for (const ElementId term : held) add_name(kNoLink, term);
}

// Keep the better reading of a future. Existing descendants keep their original
// history.
bool Repair::merge(std::uint32_t at, std::uint32_t& kept) {
  if (at == kept) return false;
  Candidate& r = _readings[at];
  Candidate& x = _readings[kept];
  const auto k =
      x.gone ? std::strong_ordering::less : key_order(r.cost, r, x.cost, x);
  const bool alike = !x.gone && cost_order(r.cost, r, x.cost, x) == 0;
  if (k > 0 ? r.freeInserts <= x.freeInserts
            : k == 0 && r.freeInserts == x.freeInserts) {
    if (!alike || !tie(kept, at, k == 0)) {
      r.gone = true;
      return true;
    }
  } else if (x.gone || (k < 0 && x.freeInserts <= r.freeInserts)) {
    if (alike) tie(at, kept, false);
  } else {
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
    const auto [it, fresh] = _seen.try_emplace(future(r), at);
    if (fresh || !merge(at, it->second)) {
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

// The reading of `from` with `term` put in hand before its token.
std::uint32_t Repair::invent(std::uint32_t from, std::uint16_t term,
                             std::uint32_t choice) {
  const std::uint32_t e =
      child(from, {.choice = choice, .kind = Edit::ins, .term = term});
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
  edit.parent = from;
  edit.state = _stacks.state(r.node);
  edit.at = r.at;
  edit.tok = r.tok;
  edit.cost = r.cost;
  if (edit.kind == Edit::arm) {
    r.resume = edit.resume;
  } else {
    edit.opens = r.fresh;
    if ((r.edits == 0 || edit.opens) && writes(edit)) add_name(at, edit.term);
    r.faults += r.fresh;
    ++r.edits;
    r.fresh = r.due = false;
    r.until = r.shifts = 0;
    r.previous = r.last = {};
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
    if (plan.empty() || plan.front() < x.arms ||
        plan.front() >= x.arms + x.armCount) {
      const auto site = x.site(x.arms);
      // Share only on an interned stack past the search origin, where
      // the held token advances the reading in the full text.
      const bool shared = x.at > m.at && x.tok.end > x.at &&
                          x.node >= _stacks.base() && m.ended == kEndOfInput;
      auto& saved = shared ? _plans[std::uint64_t{x.arms} << 32 | offset(x.at)]
                           : _scratch;
      if (shared && saved.site == site) {
        _work += saved.work;
      } else {
        const auto start = m.split_steps();
        _above.clear();
        std::uint32_t n = x.node;
        for (; n != kNoStack && n >= _stacks.base(); n = _stacks.parent(n))
          _above.push_back(_stacks.state(n));
        std::ranges::reverse(_above);
        saved.arms.clear();
        const auto stack = _stacks.frames(n);
        // A forward search can abandon a shared plan once the document budget
        // is spent. Rewinds verify a refusal and EOF has its own budget.
        ResolveOptions options;
        if (shared && _marked != Marked::back && _endLimit == 0)
          options.limit = before + (_budget > _work ? _budget - _work : 0);
        resolve(m, stack, _above, x.at, x.tok, x.indented, x.arms, x.armCount,
                x.rereads, saved.arms, options);
        const auto cost = (stack.size() + _above.size()) / kWorkBytes;
        _work += cost;
        saved.site = site;
        saved.work = cost + (m.split_steps() - start);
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
  // A reread that dropped the substitute cannot validate its shift.
  if (r.pin == Pin::reread &&
      (exit == Exit::accepted ||
       !((exit == Exit::shifted ? x.taken.head : x.tok.head) & kReplaced)))
    return Exit::refused;
  r.reading() = x.reading();
  r.held = exit == Exit::refused || exit == Exit::split;
  if (r.held) return exit;
  if (taken != nullptr) *taken = x.taken;
  if (exit == Exit::accepted) {
    r.done = true;
  } else if (r.pin == Pin::invented) {
    // An invented token is not the author's: the fault goes on. It is due where
    // the fewest tokens that complete the stack fall below those before it or
    // after the run's last insertion; past a run's first, a due one is free.
    r.pin = Pin::none;
    const auto rest = completion(r.node);
    const std::uint64_t before =
        r.freeInserts != 0 ? r.freeInserts : completion(from);
    r.due = rest < before;
    r.unneeded += r.due ? 0u : 1u;
    const bool goesOn = r.due && r.freeInserts != 0;
    r.cost += goesOn ? 0 : kEditCost;
    r.edits -= goesOn ? 1u : 0u;
    r.freeInserts = r.due ? rest : 0;
  } else {
    // The author's bytes read again are their token, but none past the edit
    // that read them; a reading validates only past an edit, on tokens with
    // text past the refusal, and an indent, made of blanks, validates nothing.
    const std::uint16_t taken = x.taken.terminal();
    if (r.pin == Pin::none && r.edits != 0 && r.shifts < kValidateShifts &&
        taken != t.indentTerminal && x.taken.end != m.src + x.taken.begin(m) &&
        x.taken.begin(m) >= r.past)
      ++r.shifts;
    r.pin = Pin::none;
    ++r.tokens;
    if (r.edits != 0) {
      const auto [it, fresh] = _shifted.try_emplace(x.taken.begin(m), r.cost);
      if (!fresh) it->second = std::min(it->second, r.cost);
    }
    r.fresh = true;
    r.phase = Phase::beforeEdit;
    r.freeInserts = 0;
  }
  return exit;
}

// Reads on to a refusal, a split or a goal; none when its edit was refused
// or the search's share ran out.
Work Repair::read(std::uint32_t at) {
  // An unedited reading keeps how it stood before its last words.
  const bool plain = _backs && _readings[at].edits == 0;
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
      const auto& edit = _links[at];
      // Preserve the span of a word revisited. A multiline token cannot take
      // the rest of the file if the repair must invent its ending too.
      if (edit.word &&
          (exit != Exit::shifted || taken.begin(m) != edit.tok.begin(m) ||
           taken.end != edit.tok.end))
        return Work::none;
      if (exit == Exit::shifted && taken.end == m.end &&
          taken.end > edit.tok.end &&
          m.line_between(m.src + taken.begin(m), taken.end, {}) &&
          completion(r.node) != 0)
        return Work::none;
    }
    if (exit == Exit::refused && r.pin != Pin::none) return Work::none;
    const Token tok = r.held ? r.tok : taken;
    // A shift reads its token and a stop holds it; an acceptance reads none.
    if (plain && !looked.before.held && (r.held || exit == Exit::shifted) &&
        tok.terminal() < t.terminalCount) {
      looked.word = {tok.begin(m), offset(tok.end)};
      looked.index = read;
      looked.term = tok.terminal();
      ++_lookedCount;
    }
    if (!r.held) {
      // On its way to the horizon, it stops where a cheaper reading passed
      // with the same future, and else stands for that future.
      if (r.until != 0) {
        if (!r.done)
          r.previous =
              std::exchange(r.last, Word{taken.begin(m), offset(taken.end)});
        const auto [it, fresh] = _passed.try_emplace(future(r), at);
        auto& kept = it->second;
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
          if (c == 0) {
            tie(kept, at, false);
            r.joined = kept;
            return Work::none;
          }
        }
        kept = at;
      }
      continue;
    }
    if (plain) misread(at, read, exit);
    return exit == Exit::refused ? Work::read : Work::fork;
  }
}

// The span returned to the lexer, including blanks before the displaced
// delimiter. On the way to the horizon only a multiline token warrants a new
// search.
Word Repair::reopened(ModeLexer mode, Word word, std::uint16_t term) {
  if (word.end - word.begin < 2 || m.src[word.begin] != m.src[word.end - 1] ||
      !separator(m.src + word.begin))
    return {};
  const auto end = word.end - 1;
  const auto body = mode.step(1, byte_at(m.src + end));
  if (!t.lexBodies[body] || mode.accepts(body) ||
      (term == kNoToken && mode.step(body, '\n') != body))
    return {};
  const auto next = mode_token(mode.mode, end);
  if (next.terminal() >= t.terminalCount ||
      (term != kNoToken && next.terminal() != term))
    return {};
  auto cut = end;
  while (cut > word.begin + 1 && mode.trivia(m.src + cut - 1)) --cut;
  _work += (end - cut) / kWorkBytes;
  // Leading blanks can belong to a displaced opener before the next line.
  if (cut > word.begin + 1 && mode.trivia(m.src + word.begin + 1)) {
    if (!m.line_between(m.src + word.begin, m.src + word.end, {})) return {};
    cut = word.begin + 1;
  }
  return {cut, offset(next.end)};
}

// Reconsider recent spellings and token boundaries, including shifts
// on a split that only reached the refusal after reading the token.
void Repair::misread(std::uint32_t at, std::uint32_t read, Exit exit) {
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
    const bool opener = distance && word.end - p >= 2 && separator(m.src + p) &&
                        t.lexOpeners[byte_at(m.src + p)];
    if (!insert && !spelling && !opener && !name) continue;
    Candidate& before = looked.before;
    if (!stood(word, before, [&] { return step(before); })) continue;
    before.tok = unread(word);
    before.past = offset(stopped.at);
    _readings[at] = before;
    const auto mode = lexer(before);
    if (insert) {
      insertions(at, choice, false);
      choice += t.terminalCount;
    }
    if (name) delimiters(at, mode, choice);
    if (!spelling) {
      if (!opener) continue;
      const auto attempt = [&](TextOffset pos, Edit::Kind kind = Edit::rep,
                               std::uint32_t cost = kEditCost) {
        return reread(at,
                      {.choice = choice++,
                       .kind = kind,
                       .word = true,
                       .term = looked.term,
                       .end = pos},
                      cost);
      };
      const auto start = p + 1;
      if (m.src[p] == m.src[start]) {
        const auto next = mode_token(mode.mode, start);
        const bool spansSplit =
            m.src + word.end < stopped.at && stopped.at < next.end;
        if ((exit == Exit::refused || spansSplit) &&
            next.terminal() == looked.term &&
            attempt(start, Edit::del, kSpanCost))
          continue;
      }
      // A suffix can follow the closing delimiter in the same token.
      Word part = word;
      const std::string_view text(m.src, m.end - m.src);
      while (part.end > start && word.end - part.end < lex_room()) {
        const auto last = detail::scalar_start(text, part.end - 1);
        if (!m.word_at(m.src + last)) break;
        part.end = static_cast<TextOffset>(last);
      }
      _work += (word.end - part.end) / kWorkBytes;
      const auto [cut, end] = reopened(mode, part, looked.term);
      if (end <= offset(stopped.at)) continue;
      const char* line = m.line_between(m.src + p, m.src + word.end, {});
      const bool extended = line || part.end != word.end;
      if (!insert && !extended) continue;
      if (attempt(cut, cut == start ? Edit::del : Edit::rep)) continue;
      if (line && line > m.src + start && separator(line - 1) &&
          attempt(offset(line) - 1))
        continue;
      if (extended) {
        if (cut > start && separator(m.src + cut - 1) && attempt(cut - 1))
          continue;
        if (cut != start + 1 && !m.word_at(m.src + start)) attempt(start);
      }
      if (word.end == start + 1 || end == word.end + 1)
        attempt(end, Edit::rep, kReplaceCost);
      continue;
    }
    std::vector<std::uint64_t> want = _literals;
    for (std::uint32_t w = 0; w < t.followWords; ++w)
      want[w] &= t.setOf(mode.followSet)[w];
    LexWork work{lex_room()};
    const std::vector<Typo> found =
        typos(mode, std::move(want), word.begin, word.end, work);
    charge(work);
    for (const Typo& typo : found) {
      if (spent()) break;
      if (typo.end == word.end)
        reread(at,
               {.choice = choice++,
                .kind = Edit::rep,
                .word = true,
                .term = typo.terminal,
                .end = typo.end},
               typo.cost);
    }
  }
  _readings[at] = stopped;
}

// The actions the split `r` stands at reads on with, as `followed` narrows
// them, from the first, and how many; none where its state reads its token
// alone.
std::pair<std::uint32_t, std::uint32_t> Repair::split_at(const Candidate& r) {
  Explorer x(m, _stacks, r);
  x.resume = 2 * _stacks.state(r.node) + 1;
  const auto before = m.explored;
  Followed arms{};
  if (x.step() == Exit::split)
    arms = followed(m, _stacks, r, x.arms, x.armCount, x.rereads);
  _work += m.explored - before;
  return {arms.begin, arms.end - arms.begin};
}

// The split's actions rank ahead of a repair of the word they disagree on.
void Repair::forks(std::uint32_t at) {
  const auto [first, count] = split_at(_readings[at]);
  if (!_readings[at].edits && _backs &&
      m.word_at(m.src + _readings[at].tok.begin(m))) {
    std::uint32_t choice = count;
    delimiters(at, lexer(_readings[at]), choice);
  }
  for (std::uint32_t k = 0; k < count && !spent(); ++k) {
    const std::uint32_t e =
        child(at, {.choice = k, .kind = Edit::arm, .resume = first + k});
    admit(e, read(e));
  }
}

// The terminals a state offers a repair to insert, each with its rank: in the
// order of its list where it has one, else by number.
template <class Visit>
void Repair::each_insert(std::uint32_t state, Visit&& visit) const {
  std::uint32_t rank = 0;
  if (const std::uint32_t list = t.insertOf[state]; list != 0) {
    for (std::uint32_t at = t.insertAt[list - 1]; at != t.insertAt[list]; ++at)
      if (!visit(t.insertWord[at], rank++)) return;
    return;
  }
  for (std::uint32_t w = 0; w < t.followWords; ++w)
    for (std::uint64_t bits = t.setOf(t.followOf[state])[w]; bits != 0;
         bits &= bits - 1) {
      const auto term =
          static_cast<std::uint16_t>(w * 64 + std::countr_zero(bits));
      if (term != kEndOfInput && !visit(term, rank++)) return;
    }
}

// The unclosed token at this offset, named from the terminals the state
// expects.
Unclosed Repair::unclosed_at(ModeLexer mode, TextOffset at) {
  if (m.src + at >= m.end || t.lexOpeners[byte_at(m.src + at)] == 0 || spent())
    return {};
  const auto close = mode.followSet != kNoToken && t.sections
                         ? t.sections[mode.mode].close
                         : kNoToken;
  const auto key = std::uint64_t{mode.mode} << 33 |
                   std::uint64_t{close != kNoToken} << 32 | at;
  auto hit = _unclosed.find(key);
  if (hit == _unclosed.end()) {
    Unclosed found;
    if (!walk_unclosed(mode, at, found)) return {};
    if (!found.closed && close != kNoToken) {
      for (TextOffset x = at + 1; x < found.end; ++x) {
        if ((x - at - 1) % kWorkBytes == 0) {
          if (++_work > _limit) return {};
          if (m.src + x >= m.mark) m.watch(m.src + x);
        }
        const auto first = t.transition(1, t.byteClass[byte_at(m.src + x)]);
        if (first == 0 || !t.inSet(t.lexStates[first].reach, close)) continue;
        if (mode_token(mode.mode, x).terminal() == close) {
          found.end = x;
          break;
        }
        if (spent()) return {};
      }
    }
    hit = _unclosed.try_emplace(key, found).first;
  }
  Unclosed found = hit->second;
  if (found.body != 0) found.terminal = mode.leads_to(found.body);
  return found;
}

// The walk of `mode` at `at`: one a mode that reads alike in the states it
// asked about read, or one read now and counted as work. False where the
// search's share ran out.
bool Repair::walk_unclosed(const ModeLexer& mode, TextOffset at,
                           Unclosed& out) {
  std::vector<Walk>& walks = _walks[at];
  for (const Walk& w : walks) {
    const auto states = std::span(_walked).subspan(w.first, w.count);
    if (std::ranges::all_of(
            states, [&](std::uint16_t s) { return mode.alike(w.mode, s); })) {
      out = w.found;
      return true;
    }
  }
  LexWork work{lex_room()};
  out = unclosed(mode, at, work, _visits);
  charge(work);
  if (!work.cut) {
    walks.push_back({mode.mode, out, static_cast<std::uint32_t>(_walked.size()),
                     static_cast<std::uint32_t>(_visits.states.size())});
    _walked.insert(_walked.end(), _visits.states.begin(), _visits.states.end());
  }
  _visits.clear();
  return !work.cut;
}

// The longest token from this state of the mode's automaton.
Token Repair::mode_token(std::uint16_t mode, TextOffset at,
                         std::uint16_t start) {
  const auto key = std::uint64_t{start} << 48 | std::uint64_t{mode} << 32 | at;
  if (const auto hit = _modeTokens.find(key); hit != _modeTokens.end())
    return hit->second;
  const auto read = windowed(at, [&](Machine& x) {
    return x.walk(m.src + at, mode, start, m.src + at);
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
  const TextOffset begin = tok.begin(m);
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
      const std::uint16_t under = t.readMode(_stacks.state(node), at.muted());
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
      run = stop->begin(m);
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
    const auto bound = walk_bound(begin);
    for (; end < bound && !spent(); ++end) {
      const auto b = byte_at(m.src + end);
      if (b == '\n' || b == '\r' || t.skipBytes[b]) break;
      if (fault.step(1, b) || fault.accepts(1)) {
        const Token next = mode_token(fault.mode, end);
        if ((next.terminal() != t.terminalCount && offset(next.end) > end) ||
            unclosed_at(fault, end).terminal != kNoToken)
          break;
      }
      if ((end - begin) % kWorkBytes == 0) {
        ++_work;
        if (m.src + end >= m.mark) m.watch(m.src + end);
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

// The misspellings the text at `at` reads as in `state`, their walk counted
// as work and reading no further than the search's share allows.
const std::vector<Typo>& Repair::typos_at(ModeLexer mode, TextOffset at) {
  const auto key = mode.key(at);
  if (const auto hit = _typos.find(key); hit != _typos.end())
    return hit->second;
  const Token whole = mode_token(mode.fault().mode, at);
  const TextOffset plain =
      whole.terminal() != t.terminalCount ? offset(whole.end) : at;
  LexWork work{lex_room()};
  const auto* follow = t.setOf(mode.followSet);
  auto found = typos(mode, {follow, follow + t.followWords}, at, plain, work);
  // A single literal opener may replace another opener the state expects.
  if (plain - at == 1 && !(m.rank(whole) & 1) &&
      std::ranges::binary_search(t.brackets, byte_at(m.src + at))) {
    for (const auto other : t.brackets) {
      if (other == byte_at(m.src + at)) continue;
      if (!work.spend()) break;
      const auto to = mode.step(1, other);
      if (!to) continue;
      const Ending e = mode.ending(to, plain, work);
      if (e.terminal != kNoToken && e.terminal != whole.terminal() &&
          e.end == plain && !(m.rank(e.terminal, e.literal) & 1) &&
          t.inSet(mode.followSet, e.terminal))
        found.push_back({plain, e.terminal, kEditCost, true});
    }
  }
  charge(work);
  if (!work.cut) return _typos.try_emplace(key, std::move(found)).first->second;
  _cutTypos = std::move(found);
  return _cutTypos;
}

// Whether refused reading `r` may go on by reading its token again.
bool Repair::rereads(const Candidate& r) {
  if (r.tok.terminal() == kEndOfInput) return false;
  const auto mode = lexer(r);
  if (unclosed_at(mode, r.tok.begin(m)).terminal != kNoToken) return true;
  return (r.phase != Phase::discardOnly &&
          !typos_at(mode, r.tok.begin(m)).empty()) ||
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
      how == Reread::adjacent || (edit.word && end != offset(r.tok.end));
  r.cost += cost;
  r.lost += kind == Edit::substitute ||
            (kind == Edit::del && how != Reread::lossless);
  r.unneeded += kind == Edit::substitute;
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

// The next end the unclosed `reading` from `p` may stop at, or false.
bool Repair::more_ends(Ends& ends, TextOffset p, const Unclosed& reading) {
  if (ends.done) return false;
  // A line break starts at its first byte.
  const auto eol = [&](TextOffset i) {
    return m.src[i] == '\r' ||
           (m.src[i] == '\n' && (i == 0 || m.src[i - 1] != '\r'));
  };
  LexWork work{lex_room()};
  const auto until = [&](TextOffset x, auto stop) {
    for (; x < reading.end && work.spend(); ++x) {
      if (m.src + x >= m.mark) m.watch(m.src + x);
      if (stop(x)) break;
    }
    return x;
  };
  auto regime = ends.regime;
  TextOffset x = ends.scanned;
  if (regime == Ends::none) {
    x = until(p, eol);
    regime = x < reading.end                                   ? Ends::lines
             : reading.end < offset(m.end) && eol(reading.end) ? Ends::line
                                                               : Ends::last;
    if (regime == Ends::line) x = p + 1;
  } else if (regime == Ends::lines) {
    std::uint64_t skip = (std::uint64_t{1} << (ends.found.size() - 1)) - 1;
    x = until(x, [&](TextOffset i) { return eol(i) && skip-- == 0; });
  }
  if (regime == Ends::line)
    x = until(x, [&](TextOffset i) { return !cuts(i); });
  charge(work);
  if (work.cut) return false;
  ends.regime = regime;
  ends.found.push_back(x);
  ends.scanned = x + 1;
  ends.done = x >= reading.end;
  return true;
}

// A repeated delimiter can be dropped on its own. For a missing opener,
// start in its body and require the matching closer on the same line.
void Repair::delimiters(std::uint32_t at, ModeLexer mode,
                        std::uint32_t& choice) {
  const Token tok = _readings[at].tok;
  const auto p = tok.begin(m);
  if (mode.mode == kNoToken || p >= offset(m.end) ||
      (t.sections && t.sections[mode.mode].mode != kNoToken))
    return;
  const bool word = choice >= kBackChoice;
  if (!word && p && m.src[p] == m.src[p - 1] && separator(m.src + p)) {
    const auto fault = mode.fault();
    const auto body = fault.step(1, byte_at(m.src + p));
    if (t.lexBodies[body] && !fault.accepts(body))
      reread(at,
             {.choice = choice++,
              .kind = Edit::del,
              .term = tok.terminal(),
              .end = p + 1},
             kEditCost);
  }
  if (tok.end == m.end) return;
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
           cost, adjacent ? Reread::adjacent : Reread::plain);
  }
}

// An unclosed trivia already has its opener. Otherwise try a missing
// or doubled delimiter before the possible ends of an unclosed token.
void Repair::lexical(std::uint32_t at, ModeLexer mode, std::uint32_t& choice) {
  const TextOffset p = _readings[at].tok.begin(m);
  const Unclosed reading = unclosed_at(mode, p);
  const bool trivia = reading.terminal != kNoToken &&
                      t.terminalTrivia[reading.terminal] != Trivia::none;
  if (!trivia && !_readings[at].edits && _backs) delimiters(at, mode, choice);
  if (reading.terminal == kNoToken) return;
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
  const std::uint64_t key = std::uint64_t{reading.end} << 32 | p;
  for (std::size_t k = 0; !spent(); ++k) {
    Ends& ends = _ends[key];
    if (k == ends.found.size() && !more_ends(ends, p, reading)) return;
    const TextOffset end = ends.found[k];
    const bool lines = ends.regime == Ends::lines;
    if (one(end) && lines) return;
  }
}

// The word in hand read as the one keyword its state acts on, over the span
// its deletion takes: one edit at the cost of both.
void Repair::replacement(std::uint32_t from, std::uint32_t rank) {
  const Candidate& r = _readings[from];
  const Token tok = r.tok;
  const std::uint16_t term = t.forced[_stacks.state(r.node)];
  const auto mode = lexer(r);
  const TextOffset end = offset(deleted(mode, r.indented, tok, r.node).tok.end);
  for (const Typo& typo : typos_at(mode, tok.begin(m)))
    if (typo.end == end && typo.terminal == term) return;
  if (spent() || (m.src + end < m.end && m.word_at(m.src + end))) return;
  reread(from, {.choice = rank, .kind = Edit::rep, .term = term, .end = end},
         kReplaceCost);
}

// The insertions of refused reading `from` whose run its state may require,
// or the others: whether any was passed over. A required one not due ranks
// behind every edit of its token.
bool Repair::insertions(std::uint32_t from, std::uint32_t rank, bool required) {
  const std::uint32_t state = _stacks.state(_readings[from].node);
  const bool back = rank >= kBackChoice;
  bool passed = false;
  each_insert(state, [&](std::uint16_t term, std::uint32_t k) {
    if (spent()) return false;
    if (back && (t.terminalRank[term] & 1)) return true;
    if (!back && t.inSet(t.mayCloseOf[state], term) != required) {
      passed = true;
      return true;
    }
    const std::uint32_t made = invent(from, term, rank + k);
    _links[made].word = back;
    const Work work = read(made);
    const auto& r = _readings[made];
    if (required && !r.due) _links[made].choice += t.terminalCount;
    admit(made, back && (!r.goal() || !r.shifts) ? Work::none : work);
    return true;
  });
  return passed;
}

// Try lexical repairs before a forced keyword, insertions and deletion.
// A spelling repair cannot extend a literal the lexer read whole.
void Repair::expand(std::uint32_t at) {
  const Candidate b = _readings[at];
  const std::uint32_t state = _stacks.state(b.node);
  const bool atEnd = b.tok.terminal() == kEndOfInput;
  const bool replaces = b.phase != Phase::discardOnly && !atEnd;
  std::uint32_t choice = 0;
  const auto mode = lexer(b);
  if (!atEnd) lexical(at, mode, choice);
  const bool spelt =
      b.tok.terminal() < t.terminalCount && (m.rank(b.tok) & 1) == 0;
  if (replaces)
    for (const Typo& typo : typos_at(mode, b.tok.begin(m))) {
      if (spent()) break;
      if (spelt && m.src + typo.end > b.tok.end) continue;
      ++_work;
      reread(at,
             {.choice = choice++,
              .kind = typo.substitutes ? Edit::substitute : Edit::rep,
              .term = typo.terminal,
              .end = typo.end},
             typo.cost);
    }
  // What the fault mode reads where the state's own read no token.
  const bool unread =
      !atEnd && b.tok.terminal() == t.terminalCount &&
      mode_token(mode.fault().mode, b.tok.begin(m)).terminal() ==
          t.terminalCount;
  // A word in place of the one keyword its state acts on stands for it,
  // whatever it resembles: behind one entry, at the cost of both edits.
  if (replaces && !unread && t.forced[state] != kNoToken &&
      m.word_at(m.src + b.tok.begin(m)))
    queue(b.cost + kReplaceCost, b, at, Work::replacement, choice);
  ++choice;
  // Bytes no terminal reads refuse every reading alike: insertions before
  // them are told apart only past them, so one is made there, never a run.
  const bool garbage =
      unread && unclosed_at(mode, b.tok.begin(m)).terminal == kNoToken;
  if (b.phase == Phase::beforeEdit ||
      (b.phase == Phase::inserting && !garbage)) {
    const std::uint32_t rank = choice;
    choice += 2u * t.terminalCount;
    // The insertions its state may not require wait behind one entry, at the
    // least the next of a run can cost.
    if (insertions(at, rank, true))
      queue(b.cost + (b.freeInserts != 0 ? 0 : kEditCost), b, at,
            Work::insertions, rank + t.terminalCount);
  }
  if (!atEnd) {
    const auto [dropped, lossless] = deleted(mode, b.indented, b.tok, b.node);
    const bool trivia = t.terminalTrivia[dropped.terminal()] != Trivia::none;
    const auto cost = lossless || (spans(at) && (trivia || !meant(mode, b.tok)))
                          ? kSpanCost
                          : kEditCost;
    reread(at,
           {.choice = choice,
            .kind = Edit::del,
            .term = dropped.terminal(),
            .end = offset(dropped.end)},
           cost, lossless ? Reread::lossless : Reread::plain);
  }
}

// Whether `word` is a word that reads as a literal misspelt, in the mode the
// text of a fault is read in: one a literal spells whole does not, read in the
// word's own bytes. Asked once a place, the text past the word deciding guards.
bool Repair::misspelt(Word word) {
  if (word.begin == word.end || !m.word_at(m.src + word.begin)) return false;
  if (_literals.empty()) {
    _literals.assign(t.followWords, 0);
    for (std::uint32_t term = 1; term < t.terminalCount; ++term)
      if ((t.terminalRank[term] & 1) == 0)
        _literals[term / 64] |= std::uint64_t{1} << (term % 64);
  }
  const auto mode = ModeLexer(m, m.under(), m.indented).fault();
  const std::tuple key{mode.mode, word.begin, word.end};
  if (const auto known = _misspelt.find(key); known != _misspelt.end())
    return known->second;
  Machine own(t, {m.src, word.end}, m.tape, m.stop);
  own.matchTies = m.matchTies;
  own.ended = t.terminalCount;
  bool misspells = false;
  if (const Token whole =
          own.walk(m.src + word.begin, mode.mode, 1, m.src + word.begin);
      whole.end != own.end || whole.terminal() >= t.terminalCount ||
      (m.rank(whole) & 1) != 0) {
    LexWork work{lex_room()};
    const std::vector<Typo> found =
        typos(mode, _literals, word.begin, word.end, work);
    charge(work);
    misspells = std::ranges::any_of(
        found, [&](const Typo& typo) { return typo.end == word.end; });
  }
  if (!spent()) _misspelt.emplace(key, misspells);
  return misspells;
}

// The machine read on up to `word` and stood before it, the word in hand.
// False where it does not stand there.
bool Repair::stand(Word word) {
  const bool stands = stood(word, m, [&] {
    // A token it holds past the cut is none of the text cut there: the state
    // on top reads again.
    if (m.tok.end > m.end) {
      m.forget(m.at);
      m.resume = 2 * m.under();
    }
    return engine::run(m);
  });
  m.tok = unread(word);
  return stands;
}

// Revisit a possible misspelling or the words just before an unexpected token.
bool Repair::back() {
  if (_marked != Marked::fresh) return false;
  std::uint64_t scanned = 0;
  unsigned tokens = 0;
  // The token in hand first: the states reduced on it as on the name it reads
  // as.
  Word word{m.tok.begin(m), offset(m.tok.end)};
  const auto term = m.tok.terminal();
  const bool unexpected =
      term >= t.terminalCount || !t.inSet(t.followOf[m.under()], term);
  bool found = term < t.terminalCount && misspelt(word);
  for (NodeCount i = m.tape.records();
       i > _mark.records && tokens != kBackTokens && !spent();) {
    const CstNode& n = m.tape.at(--i);
    ++scanned;
    if (n.subtreeSize != 1 || n.isHidden() || n.isRecovered() ||
        n.begin == n.end)
      continue;
    ++tokens;
    if ((unexpected && term != kEndOfInput && tokens < kValidateShifts) ||
        misspelt({n.begin, n.end})) {
      word = {n.begin, n.end};
      found = true;
    }
  }
  _work += scanned / kWorkBytes;
  if (spent()) return false;
  if (!found) {
    if (word.begin == word.end || term >= t.terminalCount || !unexpected)
      return false;
    word.end = word.begin;
  }
  _marked = Marked::back;
  _refused = m.tok;
  _refusedIn = m.indented;
  _refusedOn.clear();
  for (const Frame* f = m.frames; f != m.top; ++f)
    _refusedOn.push_back(f->state);
  _work += _refusedOn.size() / kWorkBytes;
  m.rewind(_mark);
  return stand(word);
}

// The machine set out again from where it last did, up to the token it was
// refused.
void Repair::forth() {
  m.rewind(_mark);
  [[maybe_unused]] const Exit exit = engine::run(m);
  assert(exit == Exit::refused && m.tok.head == _refused.head &&
         m.tok.end == _refused.end);
  _marked = Marked::used;
}

// The machine's stack as the root of a search, queued as refused. The root
// of a machine set back reads on to the token refused; false where the text
// does not read from there as it did.
bool Repair::start() {
  // The search stands on the machine's stack, which only its plan changes.
  _stacks.clear({m.frames, static_cast<std::size_t>(m.top - m.frames)});
  _readings.clear();
  _links.clear();
  _heap.clear();
  if (!_plans.empty()) _plans = decltype(_plans){};
  if (!_seen.empty()) _seen = decltype(_seen){};
  if (!_passed.empty()) _passed = decltype(_passed){};
  if (!_shifted.empty()) _shifted = decltype(_shifted){};
  _stackCosts.clear();
  if (!_completions.empty()) _completions = decltype(_completions){};
  _goals.clear();
  if (!_under.empty()) _under = decltype(_under){};
  if (!_alsoOf.empty()) _alsoOf = decltype(_alsoOf){};
  if (!_named.empty()) _named = decltype(_named){};
  _also.clear();
  _plan.clear();
  _seq = 0;
  _costBase = _cost;
  Candidate root;
  root.node = static_cast<std::uint32_t>(m.top - m.frames) - 1;
  root.at = m.at;
  root.tok = m.tok;
  root.indented = m.indented;
  _links.emplace_back();
  root.past = offset(m.at);
  // A fault a path left open goes on.
  root.fresh = !_fault.open;
  if (_marked != Marked::back) {
    root.resume = 2 * m.under() + 1;
    root.held = true;
    // A machine stopped at a split the text left undecided: its actions are
    // read on before any edit.
    const Work work = split_at(root).second != 0 ? Work::fork : Work::read;
    _readings.push_back(root);
    queue(work == Work::fork ? 0 : kRereadCost, root, 0, work);
    return true;
  }
  root.resume = 2 * m.under();
  _readings.push_back(root);
  // Verify the same refusal and stack. From a token boundary only reductions
  // may intervene. From a misspelt word the search also tries its spellings.
  const bool boundary = root.tok.end == m.src + root.tok.begin(m);
  if (boundary) {
    // Reconsider the reduction only if the prefix completed competing
    // productions.
    const auto kernel = t.kernelOf[m.under()];
    unsigned complete = 0;
    for (auto k = t.kernelAt[kernel];
         k < t.kernelAt[kernel + 1] && complete < 2; ++k) {
      const auto item = KernelCost::of(t.kernels[k]);
      complete += item.symbol == KernelCost::kNone && item.tail == 0;
    }
    if (complete < 2 || step(_readings[0]) != Exit::refused) return false;
  }
  const Work stopped = boundary ? Work::read : read(0);
  const Candidate& stood = _readings[0];
  if (stopped == Work::none || !stood.held || stood.tok.head != _refused.head ||
      stood.tok.end != _refused.end || stood.indented != _refusedIn)
    return false;
  std::uint32_t node = stood.node;
  for (std::size_t i = _refusedOn.size(); i-- != 0; node = _stacks.parent(node))
    if (node == kNoStack || _stacks.state(node) != _refusedOn[i]) return false;
  _work += _refusedOn.size() / kWorkBytes;
  if (node != kNoStack) return false;
  if (boundary && stood.node != root.node) {
    // An edit changes the lookahead that made these reductions.
    root.held = true;
    root.resume = 2 * m.under() + 1;
    _readings[0] = root;
    _marked = Marked::used;
  }
  queue(stopped == Work::fork ? 0 : kRereadCost, _readings[0], 0, stopped);
  return true;
}

// The reading elected: a goal of the least cost, or with none before the
// work ran out, the one that went past the most of the author's tokens.
std::uint32_t Repair::run(bool& exhausted) {
  std::uint32_t furthest = kNoReading;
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
      // At equal cost a goal that owes nothing can prune the queue. Token
      // loss comes first in both the heap and the election.
      if (first.cost == least && first.owed == 0) {
        if (e.lost > first.lost) break;
        if (e.unneeded >= first.unneeded &&
            cost_order(e.f, e, least, first) > 0)
          continue;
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
      insertions(e.at, e.rank, false);
      continue;
    }
    if (e.work == Work::replacement) {
      replacement(e.at, e.rank);
      continue;
    }
    const Candidate& x = _readings[e.at];
    if (const std::uint64_t went = std::uint64_t{x.tokens} + x.lost;
        furthest == kNoReading ||
        std::pair{went, x.at} > std::pair{most, _readings[furthest].at}) {
      furthest = e.at;
      most = went;
    }
    // A validated reading continues to the horizon. A refusal after a possible
    // typo or a displaced multiline delimiter needs a search that can look
    // back.
    const bool horizon = x.held && x.edits != 0 && x.tokens >= kHorizon;
    const bool stopped = x.held && x.goal() && !horizon;
    const bool typo = stopped && misspelt(x.last);
    const bool delimiter = stopped && !typo && _backs &&
                           (reopened(lexer(x), x.last).end > offset(x.at) ||
                            reopened(lexer(x), x.previous).end > offset(x.at));
    if (horizon || (x.goal() && !x.held) || typo || delimiter) {
      if (!x.done && !x.held && x.tokens < kHorizon) {
        _readings[e.at].until = kHorizon;
        admit(e.at, read(e.at));
        continue;
      }
      Candidate& g = _readings[e.at];
      if (g.held) g.owed = delimiter || rereads(g) ? kRereadCost : kEditCost;
      least = std::min(least, g.cost + g.owed);
      _goals.push_back(e.at);
      continue;
    }
    // Refused at a token a reading two edits cheaper read past an edit.
    if (const auto it = _shifted.find(x.tok.begin(m));
        it != _shifted.end() && it->second + 2 * kEditCost <= x.cost)
      continue;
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
    if (const std::uint32_t closed = close_greedily(); closed != kNoReading)
      return closed;
  return furthest;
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
    if (work == Work::read) return fits(e) ? e : kNoReading;
    if (work == Work::fork) {
      const auto [first, count] = split_at(_readings[e]);
      for (std::uint32_t a = 0; a < count; ++a) {
        const std::uint32_t arm =
            child(e, {.choice = a, .kind = Edit::arm, .resume = first + a});
        if (read(arm) == Work::read && fits(arm)) return arm;
        discard(arm);
      }
    }
    return kNoReading;
  };
  std::uint32_t at = 0;
  std::uint32_t kept = _readings[0].node + 1;
  while (at != kNoReading && !_readings[at].done) {
    throwIfCancelled(m.stop);
    const std::uint64_t here = completion(_readings[at].node);
    const auto lowers = [&](std::uint32_t e) {
      return _readings[e].done || completion(_readings[e].node) < here;
    };
    std::uint32_t next = kNoReading;
    each_insert(_stacks.state(_readings[at].node),
                [&](std::uint16_t term, std::uint32_t rank) {
                  const std::uint32_t made = invent(at, term, rank);
                  next = settled(made, lowers);
                  if (next != kNoReading) return false;
                  discard(made);
                  return true;
                });
    // Down to the deepest frame the search stood on whose state takes the
    // end, fewer than the last time.
    if (next == kNoReading) {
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

// The goal of the least cost with what it owes, then of the least key, then
// of the first rank; `bounded` where the horizon decided between two as cheap.
std::uint32_t Repair::elect(bool& bounded) {
  std::size_t won = 0;
  for (std::size_t g = 1; g < _goals.size(); ++g) {
    const Candidate& a = _readings[_goals[g]];
    const Candidate& b = _readings[_goals[won]];
    if (a.cost + a.owed != b.cost + b.owed || a.owed != b.owed) {
      if (a.cost + a.owed != b.cost + b.owed ? a.cost + a.owed < b.cost + b.owed
                                             : a.owed < b.owed)
        won = g;
      continue;
    }
    const auto k = key_order(a.cost, a, b.cost, b);
    if (k != 0 ? k < 0 : before(part(_goals[g], _goals[won]))) won = g;
  }
  // What reads as cheaply as the winner names what its first written
  // terminal could have been.
  for (std::size_t g = 0; g < _goals.size(); ++g) {
    const Candidate& a = _readings[_goals[g]];
    const Candidate& b = _readings[_goals[won]];
    if (a.owed == b.owed && cost_order(a.cost, a, b.cost, b) == 0) {
      name(_goals[g]);
      // Two as cheap that never met: the horizon decided between them.
      bounded = bounded || (g != won && !b.done && b.owed == 0);
    }
  }
  return _goals[won];
}

// The path of `reading` as steps, one an edit.
void Repair::plan_path(std::uint32_t reading) {
  // Walk back from the goal. An edit closes the fault if the next edit
  // opens one; a split action carries only the cost to the next step.
  bool closes = _readings[reading].goal();
  auto cost = _readings[reading].cost;
  ElementId first = kNoElement;
  _plan.clear();
  for (; _links[reading].parent != kNoLink; reading = _links[reading].parent) {
    const Edit& edit = _links[reading];
    _plan.push_back({edit, closes, cost - edit.cost});
    cost = edit.cost;
    if (edit.kind == Edit::arm) continue;
    first = writes(edit) ? edit.term : kNoElement;
    closes = edit.opens;
    if (const auto fault = _alsoOf.find(reading); fault != _alsoOf.end()) {
      std::erase(fault->second, first);
      std::ranges::sort(fault->second, {},
                        [&](ElementId term) { return t.terminalOrder[term]; });
      fault->second.erase(std::ranges::unique(fault->second).begin(),
                          fault->second.end());
    }
  }
  // What its first written terminal could as cheaply have been, in the
  // grammar's order.
  if (first != kNoElement)
    std::erase(_also, first);
  else
    _also.clear();
  std::ranges::sort(_also, {},
                    [&](ElementId term) { return t.terminalOrder[term]; });
}

void Repair::open_span(TextOffset from, std::uint64_t least) {
  if (least < _spanLeast) _spanLeast = least;
  if (_spanOpen) return;
  _spanOpen = true;
  _spanBegin = _spanEnd = from;
}

void Repair::note_span() {
  if (!_spanOpen || _cost < _spanLeast) return;
  _spanOpen = false;
  _spanLeast = ~std::uint64_t{0};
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
  if (_spanOpen && n.begin < _spanBegin) _spanBegin = n.begin;
  _notes.push_back(std::move(n));
  f = Fault{};
}

Exit Repair::shift(bool repairs) {
  Repairer reader(m, repairs);
  for (;;) {
    const Exit exit = t.repair(reader);
    if (exit != Exit::split) return exit;
    m.resume = split_arm();
  }
}

// `token` written in place of the one in hand, with the reductions it makes.
// False where the states refuse it: the token in hand is back.
bool Repair::write_token(Token token) {
  const Token held = m.tok;
  m.tok = token;
  m.resume = 2 * m.under() + 1;
  if (shift(true) == Exit::shifted) return true;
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

// The action a split met while a step is written goes on from: the path's,
// where its next step is taken there; else the text read ahead's, else the
// first.
std::uint32_t Repair::split_arm() {
  if (arm_here()) {
    const auto resume = _plan.back().edit.resume;
    _cost += _plan.back().cost;
    _plan.pop_back();
    return resume;
  }
  const std::uint32_t next = arm(m);
  return next != kNoStack ? next : m.arms;
}

// The token insertion `edit` writes, before the token in hand, which the
// states then read again.
bool Repair::write_insert(const Edit& edit) {
  // The trivia read past the point is read again with the token in hand.
  // What stands before the point is written first: text a repair skipped,
  // and before the first token the comments in front of the text.
  std::vector<Machine::Hidden> later;
  if (m.at != m.src) {
    const auto from = m.pending_from(offset(m.at));
    later.assign(from, m.pending.end());
    m.pending.erase(from, m.pending.end());
  }
  if (!write_token(edit.written(m))) {
    m.pending.insert(m.pending.end(), later.begin(), later.end());
    return false;
  }
  m.pending.clear();
  m.keptPending = 0;
  return true;
}

// Advance past deleted text or repaired trivia and return where its hidden
// record begins: for trivia deleted past another edit of its fault, where the
// fault began.
TextOffset Repair::skip(const Edit& edit) {
  TextOffset begin = std::max(m.tok.begin(m), offset(m.at));
  TextOffset end = edit.end;
  if (edit.kind == Edit::del) {
    indentation_dropped(m.indented, m.tok);
    if (!end)
      end = offset(deleted(ModeLexer(m, m.under(), m.indented), m.indented,
                           m.tok, kNoStack)
                       .tok.end);
    if (t.terminalTrivia[edit.term] != Trivia::none && !edit.opens)
      begin = std::min(begin, _fault.point);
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
    f.point = m.at != m.src ? offset(m.at) : m.tok.begin(m);
    f.begin = f.end = m.tok.begin(m);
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
    const TextOffset begin = m.tok.begin(m);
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
      f.begin = m.tok.begin(m);
      f.mixedIndent = (m.tok.head & kMixedIndent) != 0;
    }
    f.del = true;
    f.begin = std::min(f.begin, skip(st.edit));
    f.end = offset(m.at);
    const std::uint16_t mode = t.readMode(m.under(), m.indented.muted());
    f.resume = t.modes[mode].read(m, m.at, mode).terminal();
  }
  _cost += st.cost;
  if (st.closes) note();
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
  open_span(m.tok.begin(m), _cost + kRereadCost);
  if (m.tok.terminal() != kEndOfInput) {
    const Edit deletion{.kind = Edit::del};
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
    each_insert(m.under(), [&](std::uint16_t term, std::uint32_t) {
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
    m.triviaEnd = std::min(m.triviaEnd, skipped.begin);
    m.keptPending = 0;
    // Skipped text waiting first follows it: the two are one leaf.
    if (!m.pending.empty() && m.pending.front().entry == kSkippedElement)
      m.pending.front() = {skipped.begin,
                           std::max(skipped.end, m.pending.front().end),
                           kSkippedElement};
    else
      m.pending.insert(m.pending.begin(), skipped);
  }
  // The copies a left recursion wrote there go with them.
  if (m.prefixes)
    std::erase_if(m.prefixes->recalls,
                  [&](const auto& recall) { return recall.from >= from; });
  m.tape.truncate(from);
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
  if (_spanOpen) {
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
  const TextOffset from = (back ? _refused : m.tok).begin(m);
  if (bound) open_span(from, _costBase + kRereadCost);
  _degraded = _work > _budget;
  if (elected != kNoReading)
    plan_path(elected);
  else
    _plan.clear();
  // A machine set back reads on: to the word the path edits first, or to
  // the token it was refused.
  if (back) {
    m.forget(m.at);
    m.resume = 2 * m.under();
    return true;
  }
  if (!_plan.empty()) {
    if (apply()) return true;
    _degraded = true;
  }
  open_span(from, _costBase + kRereadCost);
  return degrade();
}

bool Repair::pause() {
  throwIfCancelled(m.stop);
  // What was read ahead of the token refused says nothing past an edit.
  m.plan.clear();
  m.planned = 0;
  // The plan's next step is taken where it was made; elsewhere the plan is
  // dropped.
  if (!_plan.empty()) {
    const Edit& edit = _plan.back().edit;
    if (edit.matches(m) && _cost == _costBase + edit.cost && apply())
      return true;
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
  if (end)
    _limit = _endLimit;
  else
    _limit = _work < _budget ? _work + std::min(kWorkPerSearch, _budget - _work)
                             : _budget;
  // A repair may start before the word the machine refused.
  if (!back() || !start()) {
    if (_marked == Marked::back) forth();
    start();
  }
  // Nor does what a machine set back read ahead on its way.
  m.plan.clear();
  m.planned = 0;
  bool exhausted = false;
  const std::uint32_t elected = run(exhausted);
  return take(elected, exhausted);
}

// The states read on. Text skipped is written before the next token, which
// only the states of a language that hides trivia see to: for another, that
// token is read here.
Exit Repair::onward() {
  if (!t.hides && !m.pending.empty()) {
    const Exit exit = shift(false);
    if (exit != Exit::shifted) return exit;
  }
  const bool word = !_plan.empty() && _plan.back().edit.word;
  if (_backs && _marked == Marked::stale && (_plan.empty() || word)) {
    m.checkpoint(_mark);
    _marked = Marked::fresh;
  }
  // The next step edits a word the states read: the machine is stood before
  // it in the state the step was made in, or else reads on without the plan.
  if (word) {
    const Edit& edit = _plan.back().edit;
    if (_marked != Marked::stale &&
        stand({edit.tok.begin(m), offset(edit.tok.end)}) && edit.matches(m))
      return Exit::refused;
    _plan.clear();
    if (_marked != Marked::stale) m.rewind(_mark);
  }
  // The states stop at a split where the path's next step takes an action,
  // which the next pause writes, unless they read only up to a caret.
  const Exit exit = engine::run(
      m, nullptr, [&] { return m.ended == kEndOfInput && arm_here(); });
  return exit == Exit::split ? Exit::refused : exit;
}

void Repair::finish(CstBuilder& builder) {
  note();
  note_span();
  for (ParseDiagnostic& n : _notes)
    builder.noteRepair(n.kind, n.element, n.begin, n.end, std::move(n.also),
                       n.mixedIndent);
}

}  // namespace

bool repair(Machine& machine, CstBuilder& builder, const char* whole) {
  Repair search(machine, whole == nullptr);
  const char* const caret = machine.end;
  const std::uint16_t ended = machine.ended;
  Exit exit = Exit::refused;
  while (
      exit == Exit::refused &&
      (whole == nullptr || machine.src + machine.tok.begin(machine) < caret)) {
    // A search reads the text past a caret; the states read on up to it.
    if (whole != nullptr) {
      machine.read_to(whole, kEndOfInput);
    }
    const bool edited = search.pause();
    if (whole != nullptr) {
      machine.read_to(caret, ended);
      machine.at = std::min(machine.at, caret);
      if (machine.src + machine.tok.begin(machine) >= caret)
        machine.tok =
            token(static_cast<TextOffset>(caret - machine.src), caret, ended);
    }
    if (!edited) break;
    exit = search.onward();
  }
  search.finish(builder);
  return exit == Exit::accepted;
}

}  // namespace cursiv::engine
