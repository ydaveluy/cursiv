#include "cursiv/engine/parser/Pack.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/Lower.hpp"
#include "cursiv/engine/grammar/Optimize.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/EmitDrive.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "engine/ConformanceGrammars.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::Block;
using support::stages::emitted;
using support::stages::lexer_of;
using support::stages::lowered;
using support::stages::plain_tables;
using support::stages::Postfix;
using support::stages::refused;
using support::stages::UnitChains;

struct ReservedWords : cursiv::GrammarSpec {
  struct WS : terminal<some(lit<" ">)> {};
  using ignored = WS;
  struct Name : terminal<!(kw<"perform"> | kw<"procedure">)+some(cr<"a-z">)> {};
  struct Root : rule<some(kw<"perform"> | kw<"procedure"> | ref<Name>)> {};
  using entry = Root;
};

// A scope is told two bytes past its end, a label ends one byte past it.
struct LateEnds : cursiv::GrammarSpec {
  struct WS : terminal<some(lit<" ">)> {};
  using ignored = WS;
  struct Scope : terminal<some(cr<"a-z">) + &lit<"::">> {};
  struct Label : terminal<some(cr<"a-z">) + lit<":">> {};
  struct Root : rule<some((ref<Scope> + lit<"::">) | ref<Label>)> {};
  using entry = Root;
};

struct MixedWordClass : cursiv::GrammarSpec {
  struct Long : terminal<lit<"if"> + cr<"0-?">> {};
  struct Root : rule<kw<"if"> | ref<Long>> {};
  using entry = Root;
};

// Words past ASCII: a name goes on past `if` with a letter only, a price with a
// sign that shares the letters' first byte, a raw token with that byte alone.
struct WideWordClass : cursiv::GrammarSpec {
  static constexpr auto word_boundary = cr<"a-z\u00C0-\u00D6">;
  struct Name : terminal<some(word_boundary)> {};
  struct Price : terminal<lit<"if"> + cr<"\u00D7">> {};
  struct Raw : terminal<lit<"if\xC3">> {};
  struct Root : rule<kw<"if"> | ref<Name> | ref<Price> | ref<Raw>> {};
  using entry = Root;
};

// The terminals whose token may stand where terminal `name` reads.
template <class G>
std::vector<std::string> taken_where(std::string_view name) {
  auto [image, cfg] = lowered<G>();
  const auto dfa = lexer_of(image, cfg);
  const auto rivals = lex_rivals(image, cfg, dfa);
  std::vector<std::string> out;
  for (std::size_t t = 1; t < cfg.terminals.size(); ++t)
    if (cfg.terminals[t].name == name)
      for (const auto& [block, bits] : rivals.takes[t])
        for (auto left = bits; left; left &= left - 1)
          out.push_back(
              cfg.terminals[block * 64u + std::countr_zero(left)].name);
  return out;
}

// A name that reads no keyword stands nowhere a keyword could be read on; a
// token told past its end stands where what ends on the way there reads on.
void a_token_is_taken_only_by_what_can_read_on_past_it() {
  CHECK(taken_where<ReservedWords>("Name").empty());
  CHECK((taken_where<MixedWordClass>("'if'") ==
         std::vector<std::string>{"Long"}));
  CHECK((taken_where<WideWordClass>("'if'") ==
         std::vector<std::string>{"Price", "Raw"}));
  CHECK((taken_where<LateEnds>("Scope") == std::vector<std::string>{"Label"}));
}

// A blank may also begin the text of a string, which reads it in its own scope.
// Two trivia read a directive, where that text may end on a `$` before no `{`.
struct Quoted : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<" \n"> | lit<"\r\n">)> {};
  struct Define : terminal<lit<"#define"> + many(cr<"^\n">)> {};
  struct Directive : terminal<lit<"#"> + many(cr<"^\n">)> {};
  struct Name : terminal<some(cr<"a-z">)> {};
  struct Text : terminal<some(cr<"^\"$">) + option(lit<"$", !lit<"{">>)> {};
  struct Root : rule<many(ref<Name> |
                          tight(lit<"\""> + option(ref<Text>) + lit<"\"">))> {};
  using entry = Root;
  using ignored = list<WS, Define, Directive>;
};

// A mode drops the bytes that begin only trivia among what it reads, and few
// bytes go on what it dropped.
void a_mode_drops_what_none_of_its_tokens_begins_with() {
  auto [image, cfg] = lowered<Quoted>();
  const auto tables = plain_tables(image, cfg);
  const auto text =
      std::ranges::find(cfg.terminals, "Text",
                        &std::decay_t<decltype(cfg.terminals[0])>::name) -
      cfg.terminals.begin();
  std::size_t drops = 0;
  for (std::size_t mode = 0; mode < tables.modeCount; ++mode) {
    const auto& skipped = tables.skipped[mode];
    if (tables.modeTerminals[mode].test(text))
      CHECK(!skipped.has(' '));
    else
      drops += skipped.has(' ') && skipped.has('\n') && !skipped.has('a');
    CHECK(!skipped.has('#'));
  }
  CHECK(drops != 0);
  CHECK(!tables.resumed.has('a'));
}

// A value goes on past a blank.
struct Settings : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<" \t\n">)> {};
  struct Name : terminal<some(cr<"a-z">)> {};
  struct Value : terminal<cr<"^ \t\n"> + many(cr<"^\n">)> {};
  struct Root : rule<many(ref<Name> + lit<"="> + ref<Value>)> {};
  using entry = Root;
  using ignored = WS;
};

// A name may begin with the first byte of a character that is trivia.
struct AccentedNames : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Other : terminal<~cr<R"(\x00-\x7F)">> {};
  struct Name : terminal<some(cr<"a-z\u00E9">)> {};
  struct Root : rule<many(ref<Name> + lit<";">)> {};
  using entry = Root;
  using ignored = list<WS, Other>;
};

// Whether terminal `name` may begin where a fault is read.
template <class G>
bool read_in_a_fault(std::string_view name) {
  auto [image, cfg] = lowered<G>();
  const auto tables = plain_tables(image, cfg);
  const auto t =
      std::ranges::find(cfg.terminals, name,
                        &std::decay_t<decltype(cfg.terminals[0])>::name) -
      cfg.terminals.begin();
  return tables.modeTerminals[tables.modeFault[0]].test(t);
}

void a_fault_reads_no_text_that_goes_on_past_a_blank() {
  CHECK(!read_in_a_fault<Settings>("Value"));
  CHECK(read_in_a_fault<Settings>("Name"));
  CHECK(read_in_a_fault<AccentedNames>("Name"));
}

template <bool Shared>
struct ScopedShift : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Root : rule<tight(lit<"a"> + lit<"b">) |
                     (lit<"a"> + tight(lit < Shared ? "b" : "c" > +lit<"d">)) |
                     skip(ignore<WS, WS>, hide<>, lit<"x"> + lit<"y">) |
                     (lit<"x"> + lit<"y"> + lit<"z">)> {};
  using entry = Root;
  using ignored = WS;
};

// Nests in a scope whose first token may come after nothing read in it. Where
// the token after that could follow either trivia, the grammar is refused.
template <int Form>
struct ScopedHead : tconformance::Nested {
  using Call = tconformance::ast::Call;
  static constexpr auto read = [] {
    constexpr auto called = nest<Call, &Call::callee>(lit<"?">);
    if constexpr (Form == 0)
      return tight(many(called));
    else if constexpr (Form == 1)
      return tight(option(called) + lit<"!">);
    else if constexpr (Form == 2)
      return tight((called | option(lit<".">)) + lit<"!">);
    else if constexpr (Form == 3)
      return tight(gap::none + option(called) + lit<"!">);
    else if constexpr (Form == 4)
      return tight(option(lit<"$">) +
                   skip(ignore<WS>, hide<>, lit<"#"> + many(called)));
    else if constexpr (Form == 5)
      return tight(gap::none + called);
    else if constexpr (Form == 6)
      return tight(some(called) + option(lit<".">)) + lit<"!">;
    else if constexpr (Form == 7)
      return tight(lit<"."> + skip(ignore<WS>, hide<>, option(called))) +
             lit<"!">;
    else if constexpr (Form == 8)
      return tight(!lit<"."> + option(called));
    else if constexpr (Form == 9)
      return tight(!lit<"."> + lit<"$"> + called);
    else if constexpr (Form == 10)
      return tight(skip(ignore<WS>, hide<>, option(called)) + lit<"!">);
    else if constexpr (Form == 11)
      return tight(skip(ignore<WS>, hide<>, called) + lit<"!">);
    else if constexpr (Form == 12)
      return tight(!lit<"."> + skip(ignore<WS>, hide<>, option(called)) +
                   lit<"!">);
    else if constexpr (Form == 13)
      return tight(option(lit<"#">) + skip(ignore<WS>, hide<>, option(called)) +
                   lit<"!">);
    else
      return tight(lit<"$"> +
                   skip(ignore<WS>, hide<>, tight(option(called)) + lit<"!">));
  }();
  struct Head : rule<ref<Name> + lit<":"> + read> {};
  using entry = Head;
};

// A scope that may read nothing as the whole text.
struct BlankEntry : tconformance::Nested {
  struct Root : rule<skip(ignore<>, hide<WS>, tight(!lit<"!">))> {};
  using entry = Root;
};

// A scope whose head reads nothing leaves the gap after it to the caller:
// `G` reads `token`, or the end of the text where it is empty, under the
// root's scope alone.
template <class G>
void read_in_root(std::string_view token) {
  auto [image, cfg] = lowered<G>();
  optimize(cfg);
  const auto lr = build_lr1(cfg, std::vector<RivalRow>(cfg.terminals.size()));
  std::size_t reads = 0;
  const auto root = [&](const Bits& scopes) {
    ++reads;
    CHECK(scopes.test(0) && !scopes.any_but(0));
  };
  for (const auto& state : lr.states) {
    for (const auto& [terminal, scopes] : state.governs)
      if (!token.empty() && cfg.terminals[terminal].text == token) root(scopes);
    if (token.empty())
      for (const auto& [production, scopes] : state.behind) root(scopes);
  }
  CHECK(reads > 0);
}

// Rules called again in the scopes that wrap their nests, and a scope that
// wraps a nest in one alike: a scope that reads as the one it is written in
// is that scope.
using tconformance::ast::Call;

struct Generic : tconformance::Nested {
  struct Type : rule<tight(ref<Name> +
                           option(nest<Call, &Call::callee>(
                               lit<"<"> + assign<&Call::argument>(ref<Type>) +
                               lit<">">)))> {};
  using entry = Type;
};

struct Calls : tconformance::Nested {
  struct Expr
      : rule<tight(ref<Name> +
                   many(nest<Call, &Call::callee>(
                       lit<"("> + option(assign<&Call::argument>(ref<Expr>)) +
                       lit<")">)))> {};
  using entry = Expr;
};

struct Alternate : tconformance::Nested {
  struct Head
      : rule<ref<Name> +
             tight(nest<Call, &Call::callee>(
                 lit<"?"> + skip(ignore<WS>, hide<>,
                                 nest<Call, &Call::callee>(
                                     lit<"!"> + option(assign<&Call::argument>(
                                                    ref<Head>))))))> {};
  using entry = Head;
};

struct Twice : tconformance::Nested {
  struct Head
      : rule<ref<Name> + tight(lit<"$"> + nest<Call, &Call::callee>(lit<"?">) +
                               tight(nest<Call, &Call::callee>(lit<"!">)))> {};
  using entry = Head;
};

// `G` makes `regions` trivia scopes, the root's among them.
template <class G>
void wrapped_once(std::size_t regions) {
  auto image = grammar_image<View<G>>();
  CHECK(lower(image, kLowerDesc<G>).regions.size() == regions);
  (void)plain_tables<G>();
}

void a_shared_shift_requires_one_trivia_setting() {
  (void)plain_tables<ScopedShift<false>>();
  CHECK(refused<ScopedShift<true>>(
      "the trivia before 'b' could follow either setting"));
  CHECK(refused<ScopedHead<0>>(
      "the trivia before '?' could follow either setting"));
  CHECK(refused<ScopedHead<1>>(
      "the trivia before '!' could follow either setting"));
  CHECK(refused<ScopedHead<2>>(
      "the trivia before '!' could follow either setting"));
  CHECK(refused<ScopedHead<3>>(
      "the trivia before '!' could follow either setting"));
  CHECK(refused<ScopedHead<4>>(
      "the trivia before '#' could follow either setting"));
  CHECK(refused<ScopedHead<10>>(
      "the trivia before '!' could follow either setting"));
  CHECK(refused<ScopedHead<12>>(
      "the trivia before '!' could follow either setting"));
  CHECK(refused<ScopedHead<13>>(
      "the trivia before '?' could follow either setting"));
  CHECK(refused<ScopedHead<14>>(
      "the trivia before '!' could follow either setting"));
  (void)plain_tables<ScopedHead<5>>();
  (void)plain_tables<ScopedHead<6>>();
  (void)plain_tables<ScopedHead<7>>();
  (void)plain_tables<ScopedHead<11>>();
  read_in_root<ScopedHead<8>>("?");
  read_in_root<ScopedHead<9>>("$");
  read_in_root<BlankEntry>("");
  wrapped_once<Generic>(2);
  wrapped_once<Calls>(2);
  wrapped_once<Alternate>(3);
  wrapped_once<Twice>(2);
}

// More trivia scopes than a word of bits holds: arm `m` drops, between its
// tokens, the digits of the bits set in `m`.
struct ManyScopes : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct D0 : terminal<lit<"0">> {};
  struct D1 : terminal<lit<"1">> {};
  struct D2 : terminal<lit<"2">> {};
  struct D3 : terminal<lit<"3">> {};
  struct D4 : terminal<lit<"4">> {};
  struct D5 : terminal<lit<"5">> {};
  struct D6 : terminal<lit<"6">> {};
  static constexpr std::size_t kArms = 65;
  template <std::size_t M>
  static constexpr auto arm = []<std::size_t... B>(std::index_sequence<B...>) {
    constexpr auto word = [] {
      const char name[] = {static_cast<char>('A' + M / 26),
                           static_cast<char>('A' + M % 26), '\0'};
      return cursiv::str(name);
    }();
    using Digits = std::tuple<D0, D1, D2, D3, D4, D5, D6>;
    return skip(
        ignore<WS, std::conditional_t<((M >> B) & 1) != 0,
                                      std::tuple_element_t<B, Digits>, WS>...>,
        hide<>, lit<word> + lit<"(">);
  }(std::make_index_sequence<7>{});
  static constexpr auto arms = []<std::size_t... M>(std::index_sequence<M...>) {
    return (arm<M + 1> | ...);
  }(std::make_index_sequence<kArms>{});
  struct Root : rule<arms> {};
  using entry = Root;
  using ignored = WS;
};

// Each scope, those numbered past a word of bits too, reads its own trivia
// in its gaps.
void every_scope_reads_its_own_trivia() {
  auto [image, cfg] = lowered<ManyScopes>();
  CHECK(cfg.regions.size() > 64);
  const auto tables = plain_tables(image, cfg);
  std::vector<std::size_t> masks, expected;
  for (const auto& state : tables.states)
    for (const auto& a : state.actions)
      if (a.kind == PackedAction::Kind::shift &&
          cfg.terminals[a.terminal].text == "(") {
        std::size_t mask = 0;
        tables.modeTerminals[state.mode].each([&](std::size_t t) {
          const auto& name = cfg.terminals[t].name;
          if (name.size() == 2 && name[0] == 'D')
            mask |= std::size_t{1} << (name[1] - '0');
        });
        masks.push_back(mask);
      }
  std::ranges::sort(masks);
  for (std::size_t m = 1; m <= ManyScopes::kArms; ++m) expected.push_back(m);
  CHECK(masks == expected);
}

// `Name` ends with a condition. Its callers are followed by the word `is`
// or, with `Rivals`, one by `is` and one by an `ID` that may spell it.
template <bool Condition, bool Rivals>
struct TrailingCondition : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto close = [] {
    if constexpr (Condition)
      return lit<">"> + !(lit<"("> + ref<ID>);
    else
      return lit<">">;
  }();
  struct Name : rule<lit<"<"> + ref<ID> + lit<","> + ref<ID> + close> {};
  static constexpr auto second = [] {
    if constexpr (Rivals)
      return ref<ID>;
    else
      return kw<"is">;
  }();
  struct Root : rule<many((lit<"a:"> + ref<Name> + kw<"is">) |
                          (lit<"b:"> + ref<Name> + second))> {};
  using entry = Root;
  using ignored = WS;
};

// A rule that ends with a condition has one state per place whatever follows
// it.
void a_trailing_condition_keeps_one_state_per_place() {
  const auto added = []<bool Rivals>() {
    return plain_tables<TrailingCondition<true, Rivals>>().states.size() -
           plain_tables<TrailingCondition<false, Rivals>>().states.size();
  };
  CHECK(added.template operator()<true>() ==
        added.template operator()<false>());
}

struct NestedLookahead : cursiv::GrammarSpec {
  struct Text : terminal<some(~cr<"`">)> {};
  static constexpr auto head = &(kw<"using"> + lit<"(">);
  struct Root : rule<(!head + kw<"this">) | (lit<"`"> + ref<Text> + lit<"`">)> {
  };
  using entry = Root;
};

void a_nested_lookahead_adds_no_condition() {
  // An extra condition would read every possible follower, including Text.
  CHECK(plain_tables<NestedLookahead>().conditions.size() == 1);
}

struct Cycles : cursiv::GrammarSpec {
  struct Node : rule<create<Postfix>(option(lit<"a">))> {};
  struct Solid : rule<create<Postfix>(lit<"a">)> {};
  struct SilentList : rule<create<Block>(many(option(lit<"a">)))> {};
  struct NodeList
      : rule<create<Block>(many(append<&Block::items>(ref<Node>)))> {};
  struct SolidList
      : rule<create<Block>(many(append<&Block::items>(ref<Solid>)))> {};
  struct NodeOnce
      : rule<create<Block>(append<&Block::items>(ref<Node>) + lit<";">)> {};
  struct Back;
  struct Unit : rule<ref<Back>> {};
  struct Back : rule<ref<Unit> | lit<"x">> {};
};

template <class R>
struct CyclesGrammar : Cycles {
  using entry = R;
};

void a_cycle_that_reads_no_input_is_refused() {
  CHECK(refused<CyclesGrammar<Cycles::SilentList>>(
      "a cycle of rules reads no input"));
  CHECK(refused<CyclesGrammar<Cycles::NodeList>>(
      "a cycle of rules reads no input"));
  CHECK(!refused<CyclesGrammar<Cycles::SolidList>>(
      "a cycle of rules reads no input"));
  CHECK(!refused<CyclesGrammar<Cycles::NodeOnce>>(
      "a cycle of rules reads no input"));
  CHECK(
      refused<CyclesGrammar<Cycles::Unit>>("a cycle of rules reads no input"));
}

void long_unit_chains_share_blocks_and_read_in_order() {
  Packed p;
  for (std::uint32_t i = 1; i <= 256; ++i) p.hops.push_back({i - 1, i});
  for (std::uint32_t i = 257; i <= 512; ++i) p.hops.push_back({256, i});
  auto& sites = p.gotos.emplace_back();
  for (const auto i : {15u, 16u, 17u, 255u, 256u})
    sites.push_back({0, 0, kNone, i});
  for (std::uint32_t i = 257; i <= 512; ++i) sites.push_back({0, 0, kNone, i});
  std::vector<std::uint32_t> lists;
  const auto words = p.unitWords(lists);
  cursiv::engine::Tables tables{};
  tables.unitWord = words.data();
  CHECK(words.size() < 8 * p.hops.size());
  for (const auto& site : sites) {
    const auto list = lists[site.hops], depth = std::min(site.hops, 257u);
    CHECK(words[list] == depth);
    for (std::uint32_t i = 0; i < depth; ++i)
      CHECK(tables.unitProduction(list, i) == (i == 256 ? site.hops : i + 1));
  }
}

void unit_chains_keep_one_hop_a_link() {
  const auto chains = plain_tables<UnitChains>();
  // The empty chain, two outer rules and four base alternatives.
  CHECK(chains.hops.size() == 7);
  // No kept state completes a link of the chain.
  CHECK(chains.corners.empty());
}

using cursiv::engine::PrefixPlan;

PrefixPlan plan_over(const PrefixPredictions::Decision& decision,
                     std::uint32_t state) {
  const auto at = std::ranges::find(decision.contexts, state,
                                    [](const auto& c) { return c.first; });
  return at == decision.contexts.end() ? decision.fallback : at->second;
}

// What the row of shifts of `arm` tells of `terminal`.
unsigned shift_of(const PrefixPredictions& out,
                  const cursiv::engine::PrefixArm& arm, std::size_t terminal) {
  const auto width = out.cache.shifts.begin()->first.size();
  return out.shifts[arm.shifts * width + terminal];
}

PrefixPredictions::Decision decision_of(const PrefixPredictions& out,
                                        std::uint32_t cell) {
  const auto way = out.cells.at(cell);
  return std::ranges::find(out.ways, way,
                           [](const auto& w) { return w.second; })
      ->first;
}

// The arm of a cell's first look that may take any token, none where its arms
// are all known.
std::optional<std::uint32_t> open_arm(const PrefixPredictions& out) {
  if (out.looks.empty()) return {};
  const auto& last = out.looks.front().arms.back();
  if (last.mode != cursiv::engine::kSameMode) return {};
  return last.arm;
}

// Where its condition fails, the token of an arm may be read again: the arm can
// be told, never ruled out.
void a_doubted_condition_refuses_no_token() {
  Cfg cfg;
  cfg.terminals.resize(4);
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(4);
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {1, shift, 2}};
  p.states[0].actions[0].gap = cursiv::engine::kNoGap;
  p.states[1].actions = {{2, shift, 3}};
  p.states[2].actions = {{3, shift, 3}};
  const auto predict = [&] {
    PrefixPredictions out(cfg, p);
    prefix_predictions(out, cfg, p, 0, 8, p.states[0].actions, false);
    return out;
  };
  CHECK(!open_arm(predict()));
  p.states[0].tested = {1};
  CHECK(!open_arm(predict()));
  p.states[0].again = 0;
  const auto out = predict();
  CHECK(open_arm(out) == 0u);
  const auto& arms = out.looks.front().arms;
  CHECK(arms.size() == 2 && shift_of(out, arms[0], 2) == 0 &&
        shift_of(out, arms[1], 2) == 2 && shift_of(out, arms[1], 3) == 2);
  // Two arms that may take any token leave nothing to tell.
  p.states[0].actions[1].gap = cursiv::engine::kNoGap;
  CHECK(predict().cells.empty());
}

void a_refused_arm_leaves_the_split() {
  Cfg cfg;
  cfg.terminals.resize(4);
  cfg.productions.resize(1);
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(6);
  p.gotos = {{{4, 2}, {5, 3}}};
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {1, reduce, 0}};
  p.states[0].actions[1].frames = 1;
  p.states[1].actions = p.states[2].actions = {{1, shift, 1}};
  p.states[3].actions = {{2, shift, 1}};
  p.states[4].actions = p.states[5].actions = {{3, shift, 0}};
  PrefixPredictions out(cfg, p);
  prefix_predictions(out, cfg, p, 0, 8, p.states[0].actions, false);
  // Over state 5 the reduction leads where the held token is refused.
  const auto choice = decision_of(out, 8);
  CHECK(plan_over(choice, 5) == PrefixPlan{0, cursiv::engine::kPlanArm});
  CHECK(plan_over(choice, 4) == PrefixPlan{});
}

void a_shared_reader_needs_a_terminal_that_separates_its_arms() {
  Cfg cfg;
  cfg.terminals.resize(5);
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(4);
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {1, shift, 2}};
  p.states[1].actions = {{3, shift, 3}};
  p.states[2].actions = {{2, shift, 3}, {3, shift, 3}};
  const auto predict = [&] {
    PrefixPredictions out(cfg, p);
    prefix_predictions(out, cfg, p, 0, 8, p.states[0].actions, false);
    return out;
  };
  CHECK(decision_of(predict(), 8).fallback.kind == cursiv::engine::kPlanLook);
  p.states[2].actions[0].gap = cursiv::engine::kNoGap;
  const auto guarded = predict();
  CHECK(guarded.looks.size() == 1 &&
        decision_of(guarded, 8).fallback.kind == cursiv::engine::kPlanLook);
  cfg.newline = 2;
  const auto tied = predict();
  CHECK(tied.cells.empty() && tied.looks.empty() && tied.shifts.empty());
  p.states[1].actions.push_back({4, shift, 3});
  const auto apart = predict();
  CHECK(apart.looks.size() == 1 &&
        apart.shifts.size() == 2 * (cfg.terminals.size() + 1));
  for (std::size_t i = cfg.newline; i < apart.shifts.size();
       i += cfg.terminals.size() + 1)
    CHECK(apart.shifts[i] == 1);

  cfg.productions.emplace_back();
  p.gotos.resize(1);
  for (auto state : {1, 2})
    for (auto& a : p.states[state].actions) a = {a.terminal, reduce, 0};
  CHECK(predict().cells.empty());
  cfg.newline = 0;
  CHECK(decision_of(predict(), 8).fallback.kind == cursiv::engine::kPlanLook);
}

struct LayoutEndings : cursiv::GrammarSpec {
  static constexpr auto payload = [](std::string_view text) -> std::size_t {
    return text.starts_with('!') ? 1u : 0u;
  };
  struct Mixed : terminal<lit<"ab"> | (lit<"@"> + scan<payload>)> {};
  struct Guarded : terminal<lit<"q\n"> + &lit<"!">> {};
  static constexpr auto indent_open = lit<"<"> | lit<"(">;
  struct Root : rule<lit<"a\r"> | lit<"b\n"> | lit<"x\ny"> | ref<Guarded> |
                     ref<Mixed> | indent_open | (indent + dedent)> {};
  using entry = Root;
};

void indentation_depends_on_the_shift_and_the_next_reader() {
  auto [image, grammar] = lowered<LayoutEndings>();
  const auto tables = plain_tables(image, grammar);
  CHECK(tables.endsLine.test(grammar.dedent));
  CHECK(!tables.endsLine.test(grammar.indent));
  for (std::size_t t = 1; t < grammar.terminals.size(); ++t) {
    const auto& term = grammar.terminals[t];
    if (term.literal())
      CHECK(tables.endsLine.test(t) ==
            (term.text.back() == '\r' || term.text.back() == '\n'));
    if (term.name == "Mixed" || term.name == "Guarded")
      CHECK(tables.endsLine.test(t));
  }

  Cfg cfg;
  cfg.terminals.resize(9);
  cfg.indent = 4;
  cfg.dedent = 5;
  cfg.newline = 3;
  cfg.lines = {3, 7};
  cfg.newlineIn = {8};
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(4);
  p.endsLine = Bits(cfg.terminals.size());
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {1, shift, 2}};
  p.states[1].actions = {{2, shift, 3}, {5, shift, 3}};
  p.states[2].actions = {{6, shift, 3}};
  const auto predict = [&] {
    PrefixPredictions out(cfg, p);
    prefix_predictions(out, cfg, p, 0, 8, p.states[0].actions, false);
    return out;
  };
  p.states[1].indents = true;
  const auto safe = predict();
  CHECK(safe.cells.contains(8));
  CHECK(shift_of(safe, safe.looks.front().arms.front(), 0) == 1);
  for (auto& action : p.states[0].actions) action.terminal = cfg.dedent;
  CHECK(predict().cells.empty());
  for (auto& action : p.states[0].actions) action.terminal = 1;
  p.endsLine.set(1);
  CHECK(open_arm(predict()) == 0u);
  p.states[1].indents = false;
  CHECK(!open_arm(predict()) && predict().cells.contains(8));
  p.states[2].actions.push_back({7, shift, 3});
  CHECK(open_arm(predict()) == 1u);
}

void a_uniform_goto_can_predict_below_the_known_stack() {
  Cfg cfg;
  cfg.terminals.resize(5);
  auto& rule = cfg.productions.emplace_back();
  rule.lhs = 0;
  rule.rhs = {4, 4};
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(9);
  p.gotos = {{{6, 2}, {7, 2}}};
  using enum PackedAction::Kind;
  p.states[4].actions = {{1, shift, 1}, {1, reduce, 0}};
  p.states[4].actions[1].frames = 2;
  p.states[1].actions = {{2, shift, 8}};
  p.states[2].actions = {{1, shift, 3}};
  p.states[3].actions = {{3, shift, 8}};
  p.states[5].actions = {{4, shift, 4}};
  for (auto from : {6, 7}) p.states[from].actions = {{4, shift, 5}};
  const auto decision = [&](bool tied = false) {
    PrefixPredictions out(cfg, p);
    prefix_predictions(out, cfg, p, 4, 12, p.states[4].actions, tied);
    out.share();
    return decision_of(out, 12);
  };
  CHECK(decision().depth == 0);
  p.states[4].actions[1].terminal = 4;
  p.states[2].actions.push_back({4, shift, 3});
  // States that decide alike are not read.
  CHECK(decision(true).depth == 0 &&
        decision(true).fallback.kind == cursiv::engine::kPlanLook);
  p.states[4].actions[1].terminal = 1;
  // A condition leaves the arm in play: the next token still separates it.
  rule.tests.emplace_back();
  p.states[4].actions[0].gap = cursiv::engine::kNoGap;
  CHECK(decision().fallback.kind == cursiv::engine::kPlanLook);
  rule.tests.clear();
  p.states[4].actions[0].gap = cursiv::engine::kAnyGap;
  p.gotos[0].back().target = 8;
  const auto contextual = decision();
  CHECK(contextual.depth == 2 && contextual.contexts.size() == 1);

  // The first item and later items reduce to the same list at different
  // heights.
  auto& list = cfg.productions.emplace_back();
  list.lhs = 1;
  list.rhs = {nonterminal(1), nonterminal(0)};
  p.gotos = {{{2, 10}, {6, 9}}, {{6, 2}}};
  p.states[2].actions.back().value = 5;
  p.states[7].actions.clear();
  p.states.resize(11);
  p.states[9].reduce = p.states[10].reduce = 1;
  p.states[9].height = 1;
  p.states[10].height = 2;
  CHECK(decision().depth == 0);
  p.states[10].named = {1};
  CHECK(decision().depth == 2);
}

void a_prediction_reads_each_state_its_reductions_uncover() {
  Cfg cfg;
  cfg.terminals.resize(5);
  cfg.productions.resize(2);
  cfg.productions[1].lhs = 1;
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(13);
  p.gotos = {{{5, 2}, {6, 3}}, {{7, 9}, {8, 10}}};
  using enum PackedAction::Kind;
  p.states[7].actions = {{4, shift, 5}, {3, shift, 6}};
  p.states[8].actions = {{4, shift, 5}};
  p.states[5].actions = p.states[6].actions = {{4, shift, 4}};
  p.states[4].actions = {{1, shift, 1}, {1, reduce, 0}};
  p.states[4].actions[1].frames = 1;
  p.states[2].actions = {{1, reduce, 1}};
  p.states[2].actions[0].frames = 2;
  for (auto from : {3, 9}) p.states[from].actions = {{1, shift, 11}};
  p.states[10].actions = {{1, shift, 12}};
  p.states[11].actions = {{3, shift, 0}};
  p.states[1].actions = p.states[12].actions = {{2, shift, 0}};
  PrefixPredictions out(cfg, p);
  prefix_predictions(out, cfg, p, 4, 7, p.states[4].actions, false);
  out.share();
  const auto first = decision_of(out, 7);
  CHECK(first.depth == 1 && out.ways.size() == 2);
  // Under state 5, the state below decides; under state 6, the next token.
  const auto way = std::ranges::find_if(
      out.ways, [](const auto& w) { return w.first.depth == 2; });
  CHECK(way != out.ways.end());
  const PrefixPlan told{0, cursiv::engine::kPlanLook};
  const PrefixPlan further{way->second, cursiv::engine::kPlanWay};
  CHECK(first.fallback == further && first.contexts.size() == 1 &&
        first.contexts[0] == std::pair{6u, told});
  CHECK(way->first.fallback == PrefixPlan{} &&
        way->first.contexts.size() == 1 &&
        way->first.contexts[0] == std::pair{7u, told});
}

void nested_choices_keep_their_outer_arm() {
  Cfg cfg;
  cfg.terminals.resize(7);
  cfg.productions.resize(4);
  for (std::uint32_t i = 0; i < 4; ++i) cfg.productions[i].lhs = i;
  cfg.productions[3].tests.emplace_back().ahead = {5};
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(9);
  p.gotos = {{{0, 1}}, {{1, 4}}, {{2, 7}}, {{5, 3}}};
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, reduce, 0}, {1, shift, 3}};
  p.states[1].actions = {{1, shift, 2}, {1, reduce, 1}};
  p.states[2].actions = {{2, shift, 8}, {4, shift, 8}, {6, reduce, 2}};
  p.states[3].actions = {{4, shift, 8}, {5, shift, 8}, {6, shift, 8}};
  p.states[4].actions = {{1, shift, 5}};
  p.states[5].actions = {{3, shift, 8}, {4, shift, 8}, {5, reduce, 3}};
  const auto predict = [&] {
    PrefixPredictions out(cfg, p);
    prefix_predictions(out, cfg, p, 0, 10, p.states[0].actions, false);
    return out;
  };
  const auto out = predict();
  CHECK(decision_of(out, 10).fallback.code == 0);
  const auto& readers = out.looks.front().arms;
  CHECK(readers.size() == 3 && readers[0].arm == 0 && readers[1].arm == 0 &&
        readers[2].arm == 1);
  const auto takes = [&](std::size_t reader, std::size_t terminal) {
    return shift_of(out, readers[reader], terminal) == 2;
  };
  CHECK(takes(0, 2) && !takes(0, 3) && takes(0, 4) && !takes(0, 6));
  CHECK(!takes(1, 2) && takes(1, 3) && takes(1, 4) && takes(1, 5));
  CHECK(!takes(2, 2) && !takes(2, 3) && takes(2, 5) && takes(2, 6));
  auto& actions = p.states[0].actions;
  actions.insert(actions.begin() + 1, 64, {1, shift, 8});
  const auto wide = predict();
  CHECK(decision_of(wide, 10).fallback.code == 0);
  CHECK(decision_of(wide, 10).fallback.kind == cursiv::engine::kPlanLook);
  const auto& distant = wide.looks.front().arms;
  CHECK(distant.back().arm == 65 && shift_of(wide, distant.back(), 6) == 2);
  actions.insert(actions.end() - 1, 65535 - distant.back().arm, {1, shift, 8});
  CHECK(predict().looks.front().arms.back().arm == 65535);
  actions.insert(actions.end() - 1, {1, shift, 8});
  try {
    (void)predict();
    CHECK(false);
  } catch (const Refused& error) {
    CHECK(std::string_view(error.what()) ==
          "too many arms in a prediction cell");
  }
  actions.erase(actions.begin() + 1, actions.end() - 1);
  // The state under the cell's leads to the nested choice or away from it.
  auto under = p;
  under.states.resize(11);
  under.states[9].actions = under.states[10].actions = {{2, shift, 0}};
  under.states[0].actions[0].frames = 1;
  under.gotos[0] = {{9, 1}, {10, 8}};
  under.gotos[1] = {{1, 4}};
  PrefixPredictions beneath(cfg, under);
  prefix_predictions(beneath, cfg, under, 0, 10, under.states[0].actions,
                     false);
  const auto choice = decision_of(beneath, 10);
  CHECK(choice.depth == 1 &&
        plan_over(choice, 9).kind == cursiv::engine::kPlanLook &&
        plan_over(choice, 10) == PrefixPlan{1, cursiv::engine::kPlanArm});
  CHECK(!open_arm(predict()));
  p.states[1].actions.push_back({1, reread, 0});
  CHECK(open_arm(predict()) == 0u);
  p.states[1].actions.pop_back();
  p.gotos[1][0].target = 1;
  CHECK(open_arm(predict()) == 0u);
  p.gotos[1][0].target = 4;
  p.modeCount = 2;
  p.modeTies.resize(p.modeCount);
  p.states[5].mode = 1;
  p.states[3].actions = p.states[2].actions;
  p.gotos[2].push_back({3, 7});
  const auto apart = predict();
  CHECK(apart.looks.size() == 1);
  const auto& modes = apart.looks.front().arms;
  CHECK(modes.size() == 3 && modes[0].mode == 0 && modes[1].mode == 0 &&
        modes[2].mode == 1);
  CHECK(shift_of(apart, modes[0], 2) == 2 &&
        shift_of(apart, modes[1], 2) == 2 && shift_of(apart, modes[2], 3) == 2);
  // One mode can nominate a token another mode must defer.
  p.states[2].actions = p.states[3].actions =
      p.states[5].actions = {{2, shift, 8}};
  const auto local = predict();
  CHECK(decision_of(local, 10).fallback.kind == cursiv::engine::kPlanLook);
  cfg.productions[1].rhs = {1, 1, 1};
  p.states[4].named = {1};
  CHECK(open_arm(predict()) == 0u);

  std::ranges::reverse(actions);
  CHECK(open_arm(predict()) == 1u);
  p.states[1].named = {1};
  CHECK(open_arm(predict()) == 1u);
  p.states[3].whole = true;
  CHECK(predict().cells.empty());
}

void a_look_steps_past_the_tokens_its_arms_share() {
  Cfg cfg;
  cfg.terminals.resize(5);
  Packed p;
  p.modeCount = 1;
  p.modeTies.resize(1);
  p.states.resize(10);
  p.gotos.resize(3);
  using enum PackedAction::Kind;
  using Steps = PrefixPredictions::Steps;
  p.states[0].actions = {{1, shift, 1}, {1, shift, 2}};
  p.states[1].actions = {{2, shift, 3}, {3, shift, 4}};
  p.states[2].actions = {{3, shift, 5}, {4, shift, 3}};
  for (unsigned arm : {1u, 2u}) {
    p.states[3 + arm].reduce =
        static_cast<std::uint32_t>(cfg.productions.size());
    p.states[3 + arm].height = 2;
    auto& run = cfg.productions.emplace_back();
    run.lhs = arm;
    run.rhs = {nonterminal(arm), 3};
    p.gotos[arm].push_back({0, arm});
  }
  const auto predict = [&] {
    PrefixPredictions out(cfg, p);
    prefix_predictions(out, cfg, p, 0, 8, p.states[0].actions, false);
    return out;
  };
  // A list both arms read leads back to the same look, conditions or not.
  const auto loop = predict();
  CHECK(loop.looks.size() == 1 && loop.looks[0].steps == Steps{{3, 0}});
  cfg.productions.back().tests.emplace_back().ahead = {1};
  CHECK(predict().looks.front().steps == loop.looks.front().steps);

  // The token after the shared one tells the arms, until it is shared too.
  p.states[4].reduce = p.states[5].reduce = kNone;
  p.states[4].actions = {{2, shift, 3}};
  p.states[5].actions = {{4, shift, 3}};
  p.states[1].actions.erase(p.states[1].actions.begin());
  p.states[2].actions.pop_back();
  const auto later = predict();
  CHECK(later.looks.size() == 2 && later.looks[0].steps == Steps{{3, 1}} &&
        later.looks[1].steps.empty());
  // Another cell whose stacks read alike shares its looks.
  p.states[6] = p.states[0];
  p.states[6].actions[0].value = 7;
  p.states[7] = p.states[1];
  auto shared = predict();
  prefix_predictions(shared, cfg, p, 6, 9, p.states[6].actions, false);
  CHECK(shared.looks.size() == 4 && shared.ways.size() == 2);
  shared.share();
  CHECK(shared.looks.size() == 2 && shared.ways.size() == 1 &&
        shared.cells.at(8) == shared.cells.at(9));
  p.states[5].actions = p.states[4].actions;
  CHECK(predict().cells.empty());
}

}  // namespace

int main() {
  a_token_is_taken_only_by_what_can_read_on_past_it();
  a_mode_drops_what_none_of_its_tokens_begins_with();
  a_fault_reads_no_text_that_goes_on_past_a_blank();
  a_shared_shift_requires_one_trivia_setting();
  every_scope_reads_its_own_trivia();
  a_trailing_condition_keeps_one_state_per_place();
  a_nested_lookahead_adds_no_condition();
  a_cycle_that_reads_no_input_is_refused();
  long_unit_chains_share_blocks_and_read_in_order();
  unit_chains_keep_one_hop_a_link();
  a_doubted_condition_refuses_no_token();
  a_refused_arm_leaves_the_split();
  a_shared_reader_needs_a_terminal_that_separates_its_arms();
  indentation_depends_on_the_shift_and_the_next_reader();
  a_uniform_goto_can_predict_below_the_known_stack();
  a_prediction_reads_each_state_its_reductions_uncover();
  nested_choices_keep_their_outer_arm();
  a_look_steps_past_the_tokens_its_arms_share();
  return cursiv::test::report("Pack_test");
}
