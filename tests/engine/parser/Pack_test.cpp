#include "cursiv/engine/parser/Pack.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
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
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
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
using support::stages::UnitChains;

struct RepeatedChains : UnitChains {
  struct Root : rule<lit<"("> + ref<Outer> + lit<","> + ref<Outer> + lit<")">> {
  };
  using entry = Root;
};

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
  for (std::size_t mode = 0; mode < tables.modeCount(); ++mode) {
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

// A blank tells that a name is not the reserved word.
struct ReservedNames : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Name : terminal<!kw<"in"> + some(cr<"a-z">)> {};
  struct Root : rule<many(ref<Name> + lit<";">)> {};
  using entry = Root;
  using ignored = WS;
};

// A quoted text may be read as ended or as gone on with after `\"`; a line, a
// query and a note, even closed, hold blanks.
struct QuotedTexts : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Quoted
      : terminal<lit<"\""> + many(lit<"\\\""> | cr<"^\"\n">) + lit<"\"">> {};
  struct Line : terminal<cr<"A-Z"> + many(cr<"^\n">) + &lit<"\n">> {};
  struct Group : terminal<lit<"("> + many(ref<Group> | cr<"^()">) + lit<")">> {
  };
  struct Query : terminal<cr<"a-z"> + many(ref<Group> | cr<"^();">)> {};
  struct Note : terminal<lit<"{"> + many(cr<"^}">) + option(lit<"}">)> {};
  struct Root : rule<many((ref<Quoted> | ref<Note> | (lit<"@"> + ref<Line>) |
                           (lit<"?"> + ref<Query>)) +
                          lit<";">)> {};
  using entry = Root;
  using ignored = WS;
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
  CHECK(read_in_a_fault<ReservedNames>("Name"));
  CHECK(read_in_a_fault<QuotedTexts>("Quoted"));
  CHECK(!read_in_a_fault<QuotedTexts>("Line"));
  CHECK(!read_in_a_fault<QuotedTexts>("Query"));
  CHECK(!read_in_a_fault<QuotedTexts>("Note"));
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
  const auto lr = build_lr1(cfg, no_rivals(cfg));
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
  CHECK(lower(image).regions.size() == regions);
  (void)plain_tables<G>();
}

// `k` or `b` may read nothing. Passed without a state, it puts the token behind
// it under two settings, there or further on.
template <int Form>
struct PassedOver : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<" ">)> {};
  struct NL : terminal<lit<"\n">> {};
  static constexpr auto dropping =
      lit<"a"> + option(lit<"k">) +
      skip(ignore<WS, NL>, hide<>, lit<"x"> + lit<"y">);
  static constexpr auto read = [] {
    if constexpr (Form == 0)
      return tight(lit<"a"> + option(lit<"b">)) + lit<"b">;
    else if constexpr (Form == 1)
      return (lit<"a"> + option(lit<"k">) + tight(lit<"x"> + lit<"y">)) |
             (lit<"a"> + lit<"x"> + lit<"y"> + lit<"v">);
    else if constexpr (Form == 2)
      return dropping | (lit<"a"> + lit<"x"> + ref<NL>);
    else
      return dropping | (lit<"a"> + (lit<"x"> | lit<"w">)+ref<NL>);
  }();
  struct Root : rule<read> {};
  using entry = Root;
  using ignored = WS;
};

void a_shared_shift_requires_one_trivia_setting() {
  (void)plain_tables<PassedOver<0>>();
  (void)plain_tables<PassedOver<1>>();
  (void)plain_tables<PassedOver<2>>();
  (void)plain_tables<PassedOver<3>>();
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

// A rule that ends with a condition has one state per place on a stack,
// whatever follows it.
void a_trailing_condition_keeps_one_state_per_place() {
  const auto added = []<bool Rivals>() {
    return plain_tables<TrailingCondition<true, Rivals>>().rests.size() -
           plain_tables<TrailingCondition<false, Rivals>>().rests.size();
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
  // A second place shares them.
  CHECK(plain_tables<RepeatedChains>().hops.size() == 7);
  // No kept state completes a link of the chain.
  CHECK(chains.corners.empty());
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
  return cursiv::test::report("Pack_test");
}
