#include "cursiv/engine/parser/Lr1.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/Optimize.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/Pack.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "engine/ConformanceGrammars.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::Block;
using support::stages::lexer_of;
using support::stages::lowered;
using support::stages::no_rivals;
using support::stages::plain_tables;
using support::stages::Postfix;
using support::stages::refused;

struct ScopedPass : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Root : rule<tight(lit<"a"> + option(lit<"k">) + lit<"x">) |
                     (lit<"a"> + lit<"x"> + lit<"v">) |
                     (lit<"b"> + option(lit<"y">) + lit<"z">)> {};
  using entry = Root;
  using ignored = WS;
};

void only_the_optional_prefix_of_a_mixed_shift_needs_a_frame() {
  auto [image, cfg] = lowered<ScopedPass>();
  (void)plain_tables(image, cfg);
  // Passing 'k' would let 'x' shift with two trivia settings.
  const auto passes = [&](std::string_view text) {
    for (const auto& p : cfg.productions)
      if (p.rhs.size() == 1 && is_terminal(p.rhs[0]) &&
          cfg.terminals[p.rhs[0]].text == text)
        return cfg.passes(nonterminal(p.lhs));
    CHECK(false);
    return false;
  };
  CHECK(!passes("k"));
  CHECK(passes("y"));
}

// A pair of scopes a level over a shared tight body, each ending on its own
// token, with the next level's choice at the body's end.
template <int Levels>
struct ScopeLevels : tconformance::Nested {
  template <int K>
  static constexpr auto mark = [] {
    const char name[] = {static_cast<char>('G' + K), '\0'};
    return cursiv::str(name);
  }();
  template <int K>
  struct Mark : terminal<lit<mark<K>>> {};
  template <int J>
  struct Choice;
  struct Last : rule<option(lit<"E">) + option(lit<"F">)> {};
  template <int J>
  struct Tail
      : rule<lit<"S"> + option(ref<std::conditional_t<J + 1 < Levels,
                                                      Choice<J + 1>, Last>>)> {
  };
  template <int J>
  struct Body : rule<tight(lit<"T"> + ref<Tail<J>>)> {};
  template <int J>
  struct Plain : rule<ref<Body<J>>> {};
  template <int J>
  struct InA
      : rule<skip(ignore<WS, Mark<2 * J>>, hide<>, ref<Body<J>> + lit<"X">)> {};
  template <int J>
  struct InB : rule<skip(ignore<WS, Mark<2 * J + 1>>, hide<>,
                         ref<Body<J>> + lit<"Y">)> {};
  template <int J>
  struct Choice : rule<(lit<"A"> + (ref<Plain<J>> | ref<InA<J>>)) |
                       (lit<"B"> + (ref<Plain<J>> | ref<InB<J>>))> {};
  struct Root : rule<ref<Name> + lit<":"> + ref<Choice<0>>> {};
  using entry = Root;
};

template <int Levels>
std::size_t scope_level_states() {
  auto [image, cfg] = lowered<ScopeLevels<Levels>>();
  optimize(cfg);
  return build_lr1(cfg, no_rivals(cfg)).states.size();
}

// The states of nested scopes grow with the levels, not with the ways
// through them.
void scope_levels_grow_linearly() {
  const std::size_t three = scope_level_states<3>(),
                    six = scope_level_states<6>();
  if (six >= 3 * three)
    std::printf("six levels of scopes take %zu states, three %zu\n", six,
                three);
  CHECK(six < 3 * three);
}

struct LedTurns : cursiv::GrammarSpec {
  static constexpr auto semi = implied(lit<";">, gap::none);
  struct Direct : rule<lit<"a"> | (semi + ref<Direct> + lit<"b">)> {};
  struct Indirect;
  struct Middle : rule<lit<"a"> | (gap::none + ref<Indirect> + lit<"c">)> {};
  struct Indirect : rule<semi + ref<Middle> + lit<"b">> {};
  struct Trailing : rule<lit<"a"> | (ref<Trailing> + lit<"b"> + semi)> {};
  struct Tested : rule<lit<"a"> | (!lit<"x"> + ref<Tested> + lit<"b">)> {};
  struct Marked : rule<create<Postfix>> {};
  struct Written
      : rule<create<Postfix>(lit<"a">) |
             (ref<Marked> + assign<&Postfix::child>(ref<Written>) + lit<"b">)> {
  };
  struct Second;
  struct First : rule<(&ref<Second> + lit<"x">) | lit<"y">> {};
  struct Second : rule<option(lit<"z">) + &(ref<First> + eof) + lit<"x">> {};
  struct Later : rule<lit<"y"> | (lit<"x"> + &(ref<Later> + eof) + lit<"y">)> {
  };
};

template <class R>
struct LedTurnsGrammar : LedTurns {
  using entry = R;
};

void a_turn_starts_with_no_test_and_no_write() {
  constexpr auto kLed = "stands before a call that starts its rule again";
  CHECK(refused<LedTurnsGrammar<LedTurns::Direct>>(kLed));
  CHECK(refused<LedTurnsGrammar<LedTurns::Indirect>>(kLed));
  CHECK(refused<LedTurnsGrammar<LedTurns::Tested>>(kLed));
  CHECK(refused<LedTurnsGrammar<LedTurns::Written>>(kLed));
  CHECK(!refused<LedTurnsGrammar<LedTurns::Trailing>>(kLed));
}

void a_condition_reads_a_token_before_it_asks_for_itself() {
  constexpr auto kAsked = "asks for itself before it reads a token";
  CHECK(refused<LedTurnsGrammar<LedTurns::First>>(kAsked));
  CHECK(refused<LedTurnsGrammar<LedTurns::Second>>(kAsked));
  CHECK(!refused<LedTurnsGrammar<LedTurns::Later>>(kAsked));
}

// The rules only a condition names.
struct Tested : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Close : rule<create<Block>(lit<"}">)> {};
  struct Ahead : rule<ref<ID> + &ref<Close>> {};
  struct Implied
      : rule<create<Postfix>(ref<ID>) + implied(lit<";">, &ref<Close>)> {};
  struct Nested : rule<&ref<Ahead> + create<Postfix>(ref<ID>)> {};
  struct AtEnd
      : rule<create<Postfix>(lit<"x">) + option(lit<"y">) + &(lit<"z"> | eof)> {
  };
};

template <class R>
struct TestedGrammar : Tested {
  using entry = R;
};

void a_rule_only_a_condition_names_is_built() {
  CHECK(!refused<TestedGrammar<Tested::Implied>>(""));
  CHECK(!refused<TestedGrammar<Tested::Nested>>(""));
}

// No state lists the end of input among the tokens its conditions name.
void a_condition_names_only_tokens() {
  using G = TestedGrammar<Tested::AtEnd>;
  auto [image, cfg] = lowered<G>();
  optimize(cfg);
  const auto dfa = lexer_of(image, cfg);
  const auto rivals = lex_rivals(image, cfg, dfa);
  const auto lr = build_lr1(cfg, rivals);
  bool names = false;
  for (const auto& state : lr.states) {
    names |= !state.named.empty();
    CHECK(std::ranges::find(state.named, cursiv::engine::kEndOfInput) ==
          state.named.end());
  }
  CHECK(names);
}

// Independent LR(1) choices sharing a core: aAd | bAe | aBe | bBd,
// A -> c, B -> c. Each copy needs its own context split.
Cfg choices(unsigned copies) {
  Cfg cfg;
  cfg.nonterminals = 2 + 3 * copies;
  cfg.terminals.resize(2 + 5 * copies);
  cfg.regions.emplace_back();
  const auto add = [&](std::uint32_t lhs, std::vector<Symbol> rhs) {
    Production p;
    p.lhs = lhs;
    p.rhs = std::move(rhs);
    cfg.productions.push_back(std::move(p));
  };
  add(0, {nonterminal(1)});
  for (unsigned i = 0; i < copies; ++i) {
    const Symbol a = 2 + 5 * i, b = a + 1, c = a + 2, d = a + 3, e = a + 4;
    const auto s = 2 + 3 * i, x = s + 1, y = s + 2;
    add(1, {nonterminal(s)});
    add(s, {a, nonterminal(x), d});
    add(s, {b, nonterminal(x), e});
    add(s, {a, nonterminal(y), e});
    add(s, {b, nonterminal(y), d});
    add(x, {c});
    add(y, {c});
  }
  cfg.productionsOf.resize(cfg.nonterminals);
  for (std::uint32_t p = 0; p < cfg.productions.size(); ++p)
    cfg.productionsOf[cfg.productions[p].lhs].push_back(p);
  return cfg;
}

std::size_t conflicts(const LrAutomaton& lr, std::size_t terminals) {
  std::size_t n = 0;
  std::vector<unsigned> actions(terminals);
  for (const auto& state : lr.states) {
    std::ranges::fill(actions, 0);
    for (const auto& [t, target] : state.shifts) ++actions[t];
    for (const auto& [production, on] : state.reduces)
      on.each([&](std::size_t t) { ++actions[t]; });
    for (const auto count : actions) n += count > 1;
  }
  return n;
}

void lalr_keeps_one_state_per_core() {
  constexpr unsigned copies = 8;
  Cfg cfg = choices(copies);
  const LexRivals rivals = no_rivals(cfg);
  const auto lr = build_lr1(cfg, rivals);
  CHECK(conflicts(lr, cfg.terminals.size()) == 0);
  const auto lalr = build_lr1(cfg, rivals, true);
  CHECK(lalr.states.size() == lr.states.size() - copies);
  CHECK(conflicts(lalr, cfg.terminals.size()) == 2 * copies);
}

// `S -> 1 W ID | 2 W ;`, `W -> w A`, `A -> E C | ID`, `E -> | e`, and `C`
// tests for an `x` an ID may spell. Past `2 w`, no ID may follow `C`: there
// the state, which passes `E`, reduces it on `x` alone.
void a_gated_token_splits_the_contexts_it_follows_in() {
  enum : Symbol { kOne = 1, kTwo, kW, kId, kX, kE, kSemicolon };
  Cfg cfg;
  cfg.terminals.resize(8);
  cfg.regions.emplace_back();
  cfg.nonterminals = 6;
  const auto add = [&](std::uint32_t lhs,
                       std::vector<Symbol> rhs) -> Production& {
    Production& p = cfg.productions.emplace_back();
    p.lhs = lhs;
    p.rhs = std::move(rhs);
    return p;
  };
  add(0, {nonterminal(1)});
  add(1, {kOne, nonterminal(2), kId});
  add(1, {kTwo, nonterminal(2), kSemicolon});
  add(2, {kW, nonterminal(3)});
  add(3, {nonterminal(4), nonterminal(5)});
  add(3, {kId});
  add(4, {});
  add(4, {kE});
  const auto tested = static_cast<std::uint32_t>(cfg.productions.size());
  Test& test = add(5, {}).tests.emplace_back();
  test.ahead = {kX};
  test.shadows = {kId};
  cfg.productionsOf.resize(cfg.nonterminals);
  for (std::uint32_t p = 0; p < cfg.productions.size(); ++p)
    cfg.productionsOf[cfg.productions[p].lhs].push_back(p);
  const LexRivals rivals = no_rivals(cfg);
  const auto lr = build_lr1(cfg, rivals);
  std::size_t states = 0, gated = 0;
  for (const auto& state : lr.states) {
    if (state.kernel != std::vector<LrState::Item>{{3, 1, 1}}) continue;
    ++states;
    const auto* on = find_key(state.reduces, tested);
    gated += on != nullptr && on->test(kId);
  }
  CHECK(states == 2 && gated == 1);

  // The paths through optional prefixes converge before the gate.
  std::vector<Symbol> prefix;
  for (unsigned i = 0; i < 32; ++i) {
    const auto nt = cfg.nonterminals++;
    const auto token = static_cast<Symbol>(cfg.terminals.size());
    cfg.terminals.emplace_back();
    const auto p = static_cast<std::uint32_t>(cfg.productions.size());
    add(nt, {});
    add(nt, {token});
    cfg.productionsOf.push_back({p, p + 1});
    prefix.push_back(nonterminal(nt));
  }
  prefix.push_back(nonterminal(5));
  cfg.productions[4].rhs = std::move(prefix);
  const auto wide = build_lr1(cfg, no_rivals(cfg));
  CHECK(wide.states.size() > lr.states.size());
}

// `S -> B C word`, `B -> key | key short`, a word reads over a `short`, and
// `C`, which reads nothing, in one production per test: how many tokens are
// read again where these tests refuse them. Unless `told`, no word is the text
// of a `short`.
std::size_t read_again(std::vector<Test> tests, bool told = true) {
  enum : Symbol { kKey = 1, kShort, kWord };
  Cfg cfg;
  cfg.terminals.resize(4);
  cfg.regions.emplace_back();
  cfg.nonterminals = 4;
  const auto add = [&](std::uint32_t lhs,
                       std::vector<Symbol> rhs) -> Production& {
    Production& p = cfg.productions.emplace_back();
    p.lhs = lhs;
    p.rhs = std::move(rhs);
    return p;
  };
  add(0, {nonterminal(1)});
  add(1, {nonterminal(2), nonterminal(3), kWord});
  add(2, {kKey});
  add(2, {kKey, kShort});
  for (const Test& test : tests) add(3, {}).tests.push_back(test);
  cfg.productionsOf.resize(cfg.nonterminals);
  for (std::uint32_t p = 0; p < cfg.productions.size(); ++p)
    cfg.productionsOf[cfg.productions[p].lhs].push_back(p);
  LexRivals rivals = no_rivals(cfg);
  rivals.takes[kShort].emplace_back(0, std::uint64_t{1} << kWord);
  rivals.reads = rivals.takes;
  if (told) rivals.tells = rivals.takes;
  std::size_t found = 0;
  for (const auto& state : build_lr1(cfg, rivals).states)
    found += state.rests.size();
  return found;
}

// A gap reads one way for all the tests: one of two that ask the contrary
// holds. No other test comes after theirs.
void a_token_that_contrary_tests_let_through_is_not_doubted() {
  const auto asks = [](Test::Gap gap, bool unless, std::uint16_t monitor = 0) {
    Test test;
    test.gap = gap;
    test.gapUnless = unless;
    test.gapMonitor = monitor;
    return test;
  };
  using enum Test::Gap;
  CHECK(read_again({asks(line, false)}) == 1);
  CHECK(read_again({asks(line, true)}) == 1);
  CHECK(read_again({asks(line, false), asks(line, true)}) == 0);
  // Neither may hold where they ask two questions.
  CHECK(read_again({asks(line, false), asks(empty, true)}) == 1);
  CHECK(read_again({asks(has, false, 0), asks(has, true, 1)}) == 1);
}

// Refused for the text of a token the state reads first, it never has it.
void a_token_never_told_with_a_refused_text_is_not_doubted() {
  Test test;
  test.unless = true;
  test.ahead = {2};
  test.shadows = {3};
  CHECK(read_again({test}) == 1);
  CHECK(read_again({test}, false) == 0);
}

// An optional prefix crosses from its caller's trivia scope into a tight rule.
std::size_t split_size(unsigned length) {
  Cfg cfg;
  cfg.terminals.resize(3);
  cfg.regions.resize(2);
  cfg.nonterminals = 3;
  cfg.productionsOf = {{0}, {1}, {2, 3}};
  cfg.productions.resize(4);
  cfg.productions[0].rhs = {nonterminal(1)};
  auto& body = cfg.productions[1];
  body.lhs = 1;
  body.region = 1;
  body.rhs.assign(length, nonterminal(2));
  body.rhs.push_back(2);
  cfg.productions[2].lhs = cfg.productions[3].lhs = 2;
  cfg.productions[2].rhs = {1};
  split_leads(cfg);
  std::size_t symbols = 0;
  for (const Production& p : cfg.productions) symbols += p.rhs.size();
  return symbols;
}

void split_leads_grow_linearly() {
  CHECK(split_size(128) <= 2 * split_size(64));
}

// `S -> A | B`, `A -> E y` in a tight rule, `B -> E z` and `E -> | x`: the two
// copies of `E` that `A` asks for are the ones `B` reads.
void productions_share_the_copies_of_their_prefix() {
  enum : Symbol { kX = 1, kY, kZ };
  Cfg cfg;
  cfg.terminals.resize(4);
  cfg.regions.resize(2);
  cfg.nonterminals = 4;
  const auto add = [&](std::uint32_t lhs,
                       std::vector<Symbol> rhs) -> Production& {
    Production& p = cfg.productions.emplace_back();
    p.lhs = lhs;
    p.rhs = std::move(rhs);
    return p;
  };
  add(0, {nonterminal(1)});
  add(0, {nonterminal(2)});
  add(1, {nonterminal(3), kY}).region = 1;
  add(2, {nonterminal(3), kZ});
  add(3, {});
  add(3, {kX});
  cfg.index_productions();
  split_leads(cfg);
  std::vector<Symbol> tight, loose;
  for (const Production& p : cfg.productions)
    if (p.rhs.size() == 2) (p.rhs[1] == kY ? tight : loose).push_back(p.rhs[0]);
  std::ranges::sort(tight);
  std::ranges::sort(loose);
  CHECK(tight.size() == 2 && tight == loose);
}

void check_rebuilding(Cfg& cfg, const LexRivals& rivals) {
  const auto copy_of = [](const Cfg& from) {
    Cfg copy;
    copy.terminals = from.terminals;
    copy.regions = from.regions;
    copy.nonterminals = from.nonterminals;
    copy.productions = from.productions;
    copy.productionsOf = from.productionsOf;
    copy.conditions = from.conditions;
    copy.infixes = from.infixes;
    copy.entries = from.entries;
    copy.rows = from.rows;
    return copy;
  };
  const auto first = build_lr1(cfg, rivals);
  const auto normalized = cfg.productions.size();
  auto copy = copy_of(cfg);
  const auto row = [](const LrState& state) {
    return std::tie(state.shifts, state.reduces, state.gotos, state.kernel,
                    state.named, state.barred, state.scopes, state.governs,
                    state.behind, state.waits, state.rests);
  };
  for (auto* prepared : {&cfg, &copy}) {
    const auto again = build_lr1(*prepared, rivals);
    CHECK(prepared->productions.size() == normalized);
    CHECK(first.conditions == again.conditions);
    CHECK(first.states.size() == again.states.size());
    for (std::size_t s = 0;
         s < std::min(first.states.size(), again.states.size()); ++s)
      CHECK(row(first.states[s]) == row(again.states[s]));
  }
}

// The generator builds a grammar again when its tables do not fit: the tests
// it already made bars stay bars.
void rebuilding_changes_nothing() {
  Cfg cfg;
  cfg.nonterminals = 3;
  cfg.terminals.resize(5);
  for (auto& t : cfg.terminals) t.body = 0;
  cfg.regions.emplace_back();
  const auto add = [&](std::uint32_t lhs, std::vector<Symbol> rhs) {
    auto& p = cfg.productions.emplace_back();
    p.lhs = lhs;
    p.rhs = std::move(rhs);
  };
  add(0, {nonterminal(1)});
  add(1, {3, nonterminal(2), 1});
  add(1, {3, 1, 2});
  add(2, {});
  auto& test = cfg.productions.back().tests.emplace_back();
  test.ahead = {4};
  test.unless = true;
  cfg.index_productions();
  check_rebuilding(cfg, no_rivals(cfg));
  const auto& barred = cfg.productions[1];
  CHECK((barred.rhs == std::vector<Symbol>{3, 1}));
  CHECK(barred.bars.size() == 1 && barred.bars.front().first == 1);
}

}  // namespace

int main() {
  only_the_optional_prefix_of_a_mixed_shift_needs_a_frame();
  scope_levels_grow_linearly();
  a_turn_starts_with_no_test_and_no_write();
  a_condition_reads_a_token_before_it_asks_for_itself();
  a_rule_only_a_condition_names_is_built();
  a_condition_names_only_tokens();
  lalr_keeps_one_state_per_core();
  a_gated_token_splits_the_contexts_it_follows_in();
  a_token_that_contrary_tests_let_through_is_not_doubted();
  a_token_never_told_with_a_refused_text_is_not_doubted();
  split_leads_grow_linearly();
  productions_share_the_copies_of_their_prefix();
  rebuilding_changes_nothing();
  return cursiv::test::report("Lr1_test");
}
