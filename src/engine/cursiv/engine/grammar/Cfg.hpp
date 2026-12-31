// A grammar lowered to productions: what the automaton is built from, and
// what each production's record carries.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/GrammarWord.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/grammar/RowDesc.hpp"
#include "cursiv/engine/parser/Tables.hpp"

namespace cursiv::engine::gen {

inline constexpr std::uint32_t kNone = ~std::uint32_t{0};

// A terminal below `kNonterminal`, a nonterminal's index above it.
using Symbol = std::uint32_t;
inline constexpr Symbol kNonterminal = 0x80000000u;
constexpr bool is_terminal(Symbol s) { return s < kNonterminal; }
constexpr Symbol nonterminal(std::uint32_t index) {
  return kNonterminal | index;
}
constexpr std::uint32_t index_of(Symbol s) { return s & ~kNonterminal; }

struct Terminal {
  // The rule's name, or the literal between quotes.
  std::string name;
  // Whether a rule names it, and the comment written on it.
  bool named = false;
  std::string_view doc{};
  // What the lexer reads; none for the end of input.
  ImageId body = kNoImage;
  // A literal's spelling; empty for any other terminal.
  std::string_view text{};
  // The alternatives of a terminal made of words, in declaration order.
  std::vector<GrammarWord> words{};
  bool folded = false;
  // Whether a literal is read only where no word goes on past it.
  bool word = false;
  Trivia trivia = Trivia::none;
  // Where a trivia scope passes a terminal otherwise than the grammar: the
  // terminal this copy reads as; 0 for a terminal of the grammar's own.
  std::uint16_t twin = 0;
  // Its layout role, which a copy keeps: an indentation token or a bracket,
  // the terminal `indent_newline` names, or trivia `indent_newline_in` names.
  Nesting nesting = Nesting::none;
  bool newline = false, newlineIn = false;
  // What its leaf carries: a named terminal's conversion, nothing for a
  // literal.
  std::uint32_t entry = kNone;
  // Its place among the terminals as the grammar gives them.
  std::uint16_t place = 0;

  [[nodiscard]] bool literal() const { return !text.empty(); }
  // Whether its token ends a statement: as trivia it ends none.
  [[nodiscard]] bool endsLine() const {
    return newline && trivia == Trivia::none;
  }
  void each_word(auto&& visit) const {
    if (literal()) visit(GrammarWord{text, folded, doc});
    for (const GrammarWord& word : words) visit(word);
  }
};

// What must hold where a production is reduced, each part that is given.
struct Test {
  // What the token that comes must be: one of `ahead`, or with `unless`
  // none of them.
  std::vector<std::uint16_t> ahead;
  // One more than the condition of `Cfg::conditions` the text that comes
  // must read, or with `unless` must not; 0 for none, as beside `ahead`.
  std::uint32_t condition = 0;
  bool unless = false;
  // A commit's exit tests the token as the lexer elected it, not its text.
  bool elected = false;
  // The text between the last token and the next must (with `gapUnless` must
  // not) be empty, hold a line end, or hold (`has`) or be (`is`) the pattern
  // `gapPattern`, which lexer monitor `gapMonitor` reads.
  enum class Gap : std::uint8_t { any, empty, line, has, is };
  Gap gap = Gap::any;
  bool gapUnless = false;
  ImageId gapPattern = kNoImage;
  std::uint32_t gapMonitor = 0;
  // The terminals whose tokens may stand where this test reads trivia or a
  // token it names: where one comes, the text is read again in mode
  // `alphabet`.
  std::vector<std::uint16_t> shadows;
  std::uint16_t alphabet = 0;
  // Whether it names a token that has to come: once it holds, the text is read
  // again.
  [[nodiscard]] bool rereads() const {
    return !unless && std::ranges::any_of(ahead, [](std::uint16_t t) {
      return t != kEndOfInput;
    });
  }
  // Whether it asks only for the token that comes, and `t` is one it names.
  [[nodiscard]] bool names(std::uint16_t t) const {
    return condition == 0 && gap == Gap::any &&
           std::ranges::find(ahead, t) != ahead.end();
  }
  // Whether it names the end of input.
  [[nodiscard]] bool namesEnd() const {
    return std::ranges::count(ahead, kEndOfInput) != 0;
  }
  // Makes the test hold where it failed: a gap test negates its gap, any other
  // its token or condition.
  void negate() {
    if (gap == Gap::any)
      unless = !unless;
    else
      gapUnless = !gapUnless;
  }
  friend bool operator==(const Test&, const Test&) = default;
};

struct Production {
  std::uint32_t lhs = 0;
  // The declaring rule and innermost written alternative, for generator
  // diagnostics.
  std::uint32_t rule = kNone;
  std::uint32_t alternative = 0;
  std::vector<Symbol> rhs;
  // The record it closes: an entry of `Cfg::entries`, none for a production
  // that writes nothing.
  std::uint32_t entry = kNone;
  // The tests one of which must hold for it to be reduced; none where it is
  // reduced wherever its symbols are read. The end of input written after a
  // production is such a test.
  std::vector<Test> tests;
  // Per place before a symbol or at the end, ascending, the terminals the
  // token that comes there may not be: what is reduced there, nothing read
  // since, is not reduced on them.
  std::vector<std::pair<std::uint32_t, std::vector<std::uint16_t>>> bars;
  // What a condition reads: whole once its symbols are read, whatever
  // follows.
  bool start = false;
  // An implied token left out: reduced only where its state has nothing
  // else to do with the token that comes.
  bool implied = false;
  [[nodiscard]] bool tested() const { return !tests.empty(); }
  // Whether it only reads its symbols: it writes, tests, bars and marks
  // nothing, and has no place of its own in an election.
  [[nodiscard]] bool mute() const {
    return entry == kNone && takes.empty() && !tested() && bars.empty() &&
           !start && !implied && prefixTurn == PrefixTurn::none &&
           copyOf == kNone;
  }
  // Whether it is reduced only on what tests of the token that comes name, or
  // on tokens they read again: the parse reads none of them there.
  [[nodiscard]] bool testedOnly() const {
    return !tests.empty() && std::ranges::all_of(tests, [](const Test& test) {
      return !test.unless && !test.ahead.empty();
    });
  }
  // Whether conditions alone test it: they read the text in their own mode,
  // not as the state reads the token in hand.
  [[nodiscard]] bool conditionedOnly() const {
    return !tests.empty() && std::ranges::all_of(tests, [](const Test& test) {
      return test.condition != 0 && test.gap == Test::Gap::any;
    });
  }
  // Whether its test `test` reads the text of the token in hand, not only
  // its terminal: another test may hold instead, or a shadow may come.
  [[nodiscard]] bool readsText(const Test& test) const {
    return !test.ahead.empty() && (tests.size() > 1 || !test.shadows.empty());
  }
  // Whether the token in hand may fail its tests: each asks more than the
  // state's actions do, the token's text, its gap or a condition.
  [[nodiscard]] bool checks() const {
    return !tests.empty() && std::ranges::all_of(tests, [&](const Test& test) {
      return readsText(test) || test.gap != Test::Gap::any ||
             test.condition != 0;
    });
  }
  // The trivia scope it was written in: what stands between its symbols;
  // per symbol, the scope of the gap before it, where they differ.
  std::uint16_t region = 0;
  std::vector<std::uint16_t> scopes;
  [[nodiscard]] std::uint16_t scope_at(std::size_t at) const {
    return scopes.empty() ? region : scopes[at];
  }
  // First position of the suffix made entirely of the given nonterminals.
  [[nodiscard]] std::uint32_t nullableSuffix(
      const std::vector<bool>& nullable) const {
    auto at = rhs.size();
    while (at && !is_terminal(rhs[at - 1]) && nullable[index_of(rhs[at - 1])])
      --at;
    return static_cast<std::uint32_t>(at);
  }
  // Its place among the productions of its nonterminal, or of its fold, where
  // two of them read one text: the lowest is preferred.
  std::uint32_t rank = 0;
  // An unordered item, a bounded nest or a nesting choice built over the prefix
  // to its left is elected from there like a left-recursive turn; `reads` where
  // it reads that prefix, the base of the fold.
  enum class PrefixTurn : std::uint8_t { none, led, reads };
  PrefixTurn prefixTurn = PrefixTurn::none;
  // Per symbol, the entry its one record takes over, none where the record
  // keeps its own; may be empty where no symbol's does.
  std::vector<std::uint32_t> takes;
  // The infix node this guarded reduction copies; none for an ordinary
  // alternative of its nonterminal.
  std::uint32_t copyOf = kNone;
  // Its symbols from `at` on, `count` of them, gone with their scopes and
  // the entries their records take.
  void erase(std::size_t at, std::size_t count) {
    const auto cut = [&](auto& per) {
      if (per.empty()) return;
      const auto from = per.begin() + static_cast<std::ptrdiff_t>(at);
      per.erase(from, from + static_cast<std::ptrdiff_t>(count));
    };
    cut(rhs);
    cut(scopes);
    cut(takes);
  }
};

// A trivia scope: the terminals dropped between the tokens read in it, and
// those kept beside the tree; each list ascending.
struct Region {
  std::vector<std::uint16_t> ignored;
  std::vector<std::uint16_t> hidden;
  [[nodiscard]] auto trivia() const { return std::tie(ignored, hidden); }
  // For a scope that wraps a nest, what keeps it apart from the gaps it wraps:
  // the first scope read as the one it is written in, or the scope of its
  // first gap where that one would be it; else kNoToken.
  std::uint16_t apart = kNoToken;
  // The tokens that may read the text of one of its trivia; ascending.
  std::vector<std::uint16_t> shadows;
  friend auto operator<=>(const Region&, const Region&) = default;
};

// More entries than the records of a grammar can need: one whose rules wrap
// one another in ever more ways stops here.
inline constexpr std::uint32_t kEntryLimit = 1u << 24;
// More symbols than a production written by hand holds: repetitions with a
// count, written out one inside the other, stop here.
inline constexpr std::size_t kProductionLimit = std::size_t{1} << 12;
// The most actions a grammar publishes: a completion word holds an action's
// number in 14 bits.
inline constexpr std::size_t kActionLimit = std::size_t{1} << 14;

// The levels of an infix rule. An operand that is whole when an operator
// comes is the left one of that operator or the right one of the operator
// before it: the levels say which holds.
struct Infix {
  struct Level {
    Association group = Association::Left;
    // The production that builds a node of this level, and the nonterminal
    // of its operators.
    std::uint32_t node = 0;
    std::uint32_t operators = 0;
    // Per operator token, a guarded copy of `node` that may finish before
    // it even where a tighter level can read on; ascending.
    std::vector<std::pair<std::uint16_t, std::uint32_t>> past;
  };
  // The tightest first.
  std::vector<Level> levels;
  // A node against the ascending levels a token begins: whether it reduces
  // before an operator, and whether one may follow. A postfix keeps both.
  [[nodiscard]] std::pair<bool, bool> order(std::uint32_t l,
                                            const auto& met) const {
    const Association group = levels[l].group;
    if (group == Association::Postfix) return {true, true};
    if (std::ranges::empty(met)) return {false, false};
    const std::uint32_t first = *std::ranges::begin(met);
    const std::uint32_t last = *std::prev(std::ranges::end(met));
    return {l < last || (l == last && group == Association::Left),
            first < l || (l == first && group == Association::Right)};
  }
};

struct Cfg {
  // What one record carries: the numbers of the actions fused into it,
  // innermost first, kept as the entry it extends and its last action, so
  // entries that begin alike share their beginning.
  struct Entry {
    std::uint32_t before = kNone;
    std::uint16_t action = 0;
    // Whether a node is in hand past it, and the last entry up to it whose
    // action runs on the tree: a close with a node in hand does not.
    bool held = false;
    std::uint32_t step = kNone;
  };

  // Terminal 0 is the end of input.
  std::vector<Terminal> terminals;
  // Dense table index, with nonterminals following the terminals.
  [[nodiscard]] std::uint32_t symbolNumber(Symbol s) const {
    return is_terminal(s)
               ? s
               : static_cast<std::uint32_t>(terminals.size()) + index_of(s);
  }

  // The trivia scopes; scope 0 is the grammar's own.
  std::vector<Region> regions;
  // Whether one of `tests` reads the end of the text, and with it trivia that
  // another scope may not pass.
  [[nodiscard]] bool settlesEnd(const std::vector<Test>& tests) const {
    return regions.size() > 1 &&
           std::ranges::any_of(tests, [](const Test& test) {
             return !test.unless && test.namesEnd();
           });
  }
  // The indentation terminals and the token that ends a line, 0 where none.
  std::uint16_t indent = 0;
  std::uint16_t dedent = 0;
  std::uint16_t newline = 0;
  // Whether a token other than the end of input may follow a production.
  [[nodiscard]] static bool allowsFollowingToken(const Production& q) {
    return q.tests.empty() ||
           std::ranges::any_of(q.tests, [&](const Test& test) {
             return test.unless || test.ahead.size() != 1 ||
                    test.ahead.front() != kEndOfInput;
           });
  }
  // Visit each production whose symbols can all read nothing. A first
  // accepted production of a nonterminal releases its users.
  template <class Accept>
  void eachNullable(Accept accept) const {
    const auto users = productionUsers();
    std::vector<std::uint32_t> waits, work;
    waits.reserve(productions.size());
    for (std::uint32_t p = 0; p < productions.size(); ++p) {
      waits.push_back(static_cast<std::uint32_t>(productions[p].rhs.size()));
      if (!waits.back()) work.push_back(p);
    }
    while (!work.empty()) {
      const auto p = work.back();
      work.pop_back();
      if (accept(p))
        for (const auto user : users[productions[p].lhs])
          if (--waits[user] == 0) work.push_back(user);
    }
  }

  // Nonterminals that can read nothing, optionally before a following token.
  [[nodiscard]] std::vector<bool> nullable(bool beforeToken = false) const {
    std::vector<bool> blank(nonterminals);
    eachNullable([&](std::uint32_t p) {
      const Production& q = productions[p];
      if (blank[q.lhs] || (beforeToken && !allowsFollowingToken(q)))
        return false;
      blank[q.lhs] = true;
      return true;
    });
    return blank;
  }

  // How many nonterminals there are. Nonterminal 0 is the start; production
  // 0 reads the entry rule.
  std::uint32_t nonterminals = 0;
  struct RuleSite {
    std::uint32_t rule;
    std::uint32_t nt;
    std::uint16_t region;
  };
  std::vector<RuleSite> rules;
  // Each distinct flag expression and a rule that contains it.
  std::vector<std::pair<ImageId, std::uint32_t>> flags;
  std::vector<Production> productions;
  // Per nonterminal, its productions in order, the copies of infix nodes left
  // out.
  std::vector<std::vector<std::uint32_t>> productionsOf;
  void index_productions() {
    productionsOf.assign(nonterminals, {});
    for (std::uint32_t p = 0; p < productions.size(); ++p)
      if (productions[p].copyOf == kNone)
        productionsOf[productions[p].lhs].push_back(p);
  }
  // Per nonterminal, the productions that read it, once per occurrence.
  std::vector<std::vector<std::uint32_t>> productionUsers() const {
    std::vector<std::vector<std::uint32_t>> users(nonterminals);
    for (std::uint32_t p = 0; p < productions.size(); ++p)
      for (const Symbol s : productions[p].rhs)
        if (!is_terminal(s)) users[index_of(s)].push_back(p);
    return users;
  }
  // Per nonterminal the parse passes with no reduction where it reads
  // nothing: the production it stands for then, none for the others.
  std::vector<std::uint32_t> passed;
  [[nodiscard]] bool passes(Symbol s) const {
    return !is_terminal(s) && !passed.empty() && passed[index_of(s)] != kNone;
  }
  // The productions that read what a condition over several tokens tests.
  std::vector<std::uint32_t> conditions;
  // The nonterminal that reads what the condition of `test` asks.
  [[nodiscard]] std::uint32_t asked(const Test& test) const {
    return productions[conditions[test.condition - 1]].lhs;
  }
  std::vector<Infix> infixes;
  // Per data rule, the action that converts what it read and its nonterminal.
  std::vector<std::pair<std::uint16_t, std::uint32_t>> dataRules;
  std::vector<Entry> entries;
  // The actions an entry names: those the grammar publishes, then the texts
  // of the uses of words documented several ways, which `texts` holds.
  std::vector<const RowDesc*> rows;
  std::vector<std::unique_ptr<const RowDesc>> texts;

  // `entry`, which may be none, then `action`.
  std::uint32_t extended(std::uint32_t entry, std::uint16_t action) {
    const auto [it, fresh] =
        _entries.try_emplace(std::uint64_t{entry} << 16 | action,
                             static_cast<std::uint32_t>(entries.size()));
    if (!fresh) return it->second;
    try {
      if (entries.size() >= kEntryLimit)
        throw Refused("the grammar has too many records");
      const RowDesc& row = *rows[action];
      Entry made = entry == kNone ? Entry{} : entries[entry];
      made.before = entry;
      made.action = action;
      if (const bool closes = row.kind == WriteKind::close;
          runs(row.kind) && !(closes && made.held)) {
        made.held |= closes || creates_node(row.kind) || row.node;
        made.step = it->second;
      }
      entries.push_back(made);
    } catch (...) {
      _entries.erase(it);
      throw;
    }
    return it->second;
  }
  // The step before `step`, the step of some entry.
  [[nodiscard]] std::uint32_t stepBefore(std::uint32_t step) const {
    const std::uint32_t before = entries[step].before;
    return before == kNone ? kNone : entries[before].step;
  }
  // `inner`'s actions, then `outer`'s: the record of a lone child taken over
  // by the record around it. Either may be none.
  std::uint32_t fuse(std::uint32_t inner, std::uint32_t outer) {
    if (outer == kNone) return inner;
    if (inner == kNone) return outer;
    _outer.clear();
    for (; outer != kNone; outer = entries[outer].before)
      _outer.push_back(entries[outer].action);
    for (std::size_t i = _outer.size(); i-- > 0;)
      inner = extended(inner, _outer[i]);
    return inner;
  }

 private:
  // `before << 16 | action`, the entry.
  std::unordered_map<std::uint64_t, std::uint32_t> _entries;
  std::vector<std::uint16_t> _outer;
};

}  // namespace cursiv::engine::gen
