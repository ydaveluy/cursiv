#include "cursiv/engine/grammar/Lower.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/grammar/RowDesc.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::Binary;
using support::stages::lowered;
using support::stages::Postfix;
using support::stages::refused;

struct SharedGroup : cursiv::GrammarSpec {
  static constexpr auto modifiers =
      unordered(kw<"public">, kw<"static">, kw<"final">);
  struct Once : rule<create<Postfix>(modifiers)> {};
  struct Twice : rule<create<Postfix>(modifiers + lit<";"> + modifiers)> {};
};

template <class R>
struct ModifierGrammar : SharedGroup {
  using entry = R;
};

template <class R>
auto modifier_counts() {
  using G = ModifierGrammar<R>;
  auto [image, cfg] = lowered<G>();
  return std::pair{cfg.nonterminals, cfg.productions.size()};
}

void a_shared_group_is_lowered_once() {
  CHECK(modifier_counts<SharedGroup::Once>() ==
        modifier_counts<SharedGroup::Twice>());
}

struct MixedGapCondition : cursiv::GrammarSpec {
  static constexpr auto digit = [](std::string_view text) -> std::size_t {
    return text.starts_with('1');
  };
  static constexpr auto gate = &(lit<"z"> | gap::line | (lit<"a"> + lit<"b">) |
                                 scan<digit> | lit<"a"> | lit<"z">);
  struct Root : rule<create<Postfix>(gate + lit<"z">)> {};
  using entry = Root;
};

void token_alternatives_keep_their_first_place_among_other_tests() {
  auto [image, cfg] = lowered<MixedGapCondition>();
  CHECK(std::ranges::any_of(cfg.productions, [](const Production& p) {
    const auto& t = p.tests;
    return t.size() == 3 && t[0].ahead.size() == 3 &&
           t[0].ahead[0] < t[0].ahead[1] && t[0].ahead[1] < t[0].ahead[2] &&
           t[1].gap == Test::Gap::line && t[2].condition != 0;
  }));
}

void shared_bracket_choices_keep_each_terminal_once() {
  auto image = grammar_image<View<MixedGapCondition>>();
  const ImageDesc paren{.kind = ImageKind::lit, .text = "("},
      brace{.kind = ImageKind::lit, .text = "{"};
  ImageId choices = image.group(
      ImageKind::choice, std::array{image.node(paren), image.node(brace)});
  for (int level = 0; level < 8; ++level)
    choices = image.group(ImageKind::choice, std::array{choices, choices});
  image.indentOpen = choices;
  const auto cfg = lower(image);
  std::vector<std::string_view> opens;
  for (const Terminal& t : cfg.terminals)
    if (t.nesting == cursiv::engine::Nesting::open) opens.push_back(t.text);
  CHECK(opens == std::vector<std::string_view>{"{", "("});
}

// Each word terminal calls the one below through two aliases: the words of a
// choice that several calls reach are listed once, not once per path.
struct DoubledWords : cursiv::GrammarSpec {
  struct Base : terminal<lit<"a"> | lit<"b">> {};
  template <int K>
  struct Word;
  template <int K>
  using Below = std::conditional_t<K == 1, Base, Word<K - 1>>;
  template <int K>
  struct Left : terminal<ref<Below<K>>> {};
  template <int K>
  struct Right : terminal<ref<Below<K>>> {};
  template <int K>
  struct Word : terminal<ref<Left<K>> | ref<Right<K>>> {};
  struct Root : rule<create<Postfix>(ref<Word<16>>)> {};
  using entry = Root;
};

void shared_words_are_listed_once() {
  auto [image, cfg] = lowered<DoubledWords>();
  std::size_t most = 0;
  for (const Terminal& t : cfg.terminals) most = std::max(most, t.words.size());
  if (most != 2)
    std::printf("a terminal of the words a and b lists %zu words\n", most);
  CHECK(most == 2);
}

struct Misdeclared : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Line : rule<lit<"a"> + ref<WS>> {};
  struct Counted : rule<repeat<0, 5000>(lit<"a">)> {};
  struct Plain : rule<lit<"a">> {};
};

template <class R>
struct MisdeclaredGrammar : Misdeclared {
  using entry = R;
};

struct LineIndent : MisdeclaredGrammar<Misdeclared::Plain> {
  using indent_newline = Line;
};

struct TwiceTrivia : MisdeclaredGrammar<Misdeclared::Plain> {
  using ignored = WS;
  using hidden = WS;
};

// A grammar with a wrong entry, group or class.
struct Misbuilt : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Eleven : rule<unordered(lit<"a">, lit<"b">, lit<"c">, lit<"d">,
                                 lit<"e">, lit<"f">, lit<"g">, lit<"h">,
                                 lit<"i">, lit<"j">, lit<"k">)> {};
  struct Twelve : rule<unordered(lit<"a">, lit<"b">, lit<"c">, lit<"d">,
                                 lit<"e">, lit<"f">, lit<"g">, lit<"h">,
                                 lit<"i">, lit<"j">, lit<"k">, lit<"l">)> {};
  struct CountedItem : rule<unordered(repeat<0, 3>(lit<"a">), lit<"b">)> {};
};

template <class R>
struct MisbuiltGrammar : Misbuilt {
  using entry = R;
  using ignored = WS;
};

enum class Sign : std::uint8_t { none, plus, minus };

struct Holder : cursiv::Extends<cursiv::AstNode> {
  std::string_view text;
  std::vector<std::string_view> texts;
  std::variant<std::string_view, bool> either;
  std::variant<std::string_view, Postfix*> any;
  cursiv::reference<Postfix> link;
  Postfix* node;
};

template <class Op>
struct Signed : cursiv::Extends<Postfix> {
  Postfix* left;
  Op op;
  Postfix* right;
};

// A write whose operand gives its member no value.
struct Miswritten : Misbuilt {
  struct Node : rule<create<Postfix>(lit<"node">)> {};
  struct Group : rule<unordered(ref<ID>, lit<"!">)> {};
  struct NodeAsText : rule<assign<&Holder::text>(ref<Node>)> {};
  struct NodeAsItem : rule<some(append<&Holder::texts>(ref<Node>))> {};
  struct NodeAsEither : rule<assign<&Holder::either>(ref<Node>)> {};
  struct NodeAsAny : rule<assign<&Holder::any>(ref<Node>)> {};
  struct NodeAsLink : rule<assign<&Holder::link>(ref<Node>)> {};
  struct OptionalPair
      : rule<assign<&Holder::text>(option(ref<ID> + lit<"!">))> {};
  struct SeparatedItems
      : rule<append<&Holder::texts>(many(ref<ID>, lit<",">))> {};
  struct GroupAsText
      : rule<assign<&Holder::text>(unordered(ref<ID>, lit<"!">))> {};
  struct RuleAsText : rule<assign<&Holder::text>(ref<Group>)> {};
  struct TextAsNode : rule<assign<&Holder::node>(ref<Node> | ref<ID>)> {};
  struct GroupAsAny : rule<assign<&Holder::any>(unordered(ref<ID>, lit<"!">))> {
  };
  struct MaybeNode
      : rule<assign<&Holder::node>(lit<"("> + option(ref<Node>) + lit<")">)> {};
  struct OptionalNode
      : rule<lit<"("> + assign<&Holder::node>(option(ref<Node>))> {};
  static constexpr auto pair = ref<ID> + lit<"."> + ref<ID>;
  struct GuardedPair
      : rule<assign<&Holder::text>(!lit<"%"> + (pair | lit<"!">))> {};
  struct TightPair : rule<assign<&Holder::any>(tight(pair | ref<Node>))> {};
  static constexpr auto signs =
      as<Sign::plus>(lit<"+">) | as<Sign::minus>(lit<"-">);
  struct Sum : infix<Node, Signed<Sign>, left(signs)> {};
  struct GuardedSum : infix<Node, Signed<Sign>, left(!lit<"%"> + (signs))> {};
  struct TightShift : infix<Node, Signed<std::string_view>,
                            left(tight((lit<"<"> + lit<"<">) | lit<"+">))> {};
  struct OptionalSum
      : infix<Node, Signed<std::string_view>, left(option(lit<"+">))> {};
};

template <class R>
struct MiswrittenGrammar : Miswritten {
  using entry = R;
  using ignored = WS;
};

void a_write_needs_a_value_its_member_holds() {
  constexpr auto kText = "writes no value into the member 'text'";
  constexpr auto kTexts = "no value into the member 'texts'";
  CHECK(refused<MiswrittenGrammar<Miswritten::NodeAsText>>(
      "rule NodeAsText writes no value into the member 'text'"));
  CHECK(refused<MiswrittenGrammar<Miswritten::NodeAsItem>>(kTexts));
  CHECK(refused<MiswrittenGrammar<Miswritten::NodeAsEither>>(
      "no value into the member 'either'"));
  CHECK(refused<MiswrittenGrammar<Miswritten::NodeAsLink>>(
      "read the name of the target"));
  CHECK(refused<MiswrittenGrammar<Miswritten::OptionalPair>>(kText));
  CHECK(refused<MiswrittenGrammar<Miswritten::SeparatedItems>>(kTexts));
  CHECK(refused<MiswrittenGrammar<Miswritten::GroupAsText>>(kText));
  CHECK(!refused<MiswrittenGrammar<Miswritten::NodeAsAny>>(""));
  CHECK(!refused<MiswrittenGrammar<Miswritten::RuleAsText>>(""));
  CHECK(refused<MiswrittenGrammar<Miswritten::TextAsNode>>(
      "'node' of Holder: read a rule that builds its class on every path"));
  CHECK(refused<MiswrittenGrammar<Miswritten::MaybeNode>>("'node'"));
  CHECK(refused<MiswrittenGrammar<Miswritten::GroupAsAny>>("'any'"));
  CHECK(!refused<MiswrittenGrammar<Miswritten::OptionalNode>>(""));
  CHECK(!refused<MiswrittenGrammar<Miswritten::GuardedPair>>(""));
  CHECK(!refused<MiswrittenGrammar<Miswritten::TightPair>>(""));
  CHECK(!refused<MiswrittenGrammar<Miswritten::Sum>>(""));
  CHECK(refused<MiswrittenGrammar<Miswritten::GuardedSum>>("'op' of Signed"));
  CHECK(!refused<MiswrittenGrammar<Miswritten::TightShift>>(""));
  CHECK(!refused<MiswrittenGrammar<Miswritten::OptionalSum>>(""));
}

template <auto Condition>
struct ImpliedOn : cursiv::GrammarSpec {
  struct Root : rule<lit<"a"> + implied(lit<";">, Condition)> {};
  using entry = Root;
};

// A grammar whose indentation names a wrong token.
struct Bracketed : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<" \t">)> {};
  struct NL : terminal<eol> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Root : rule<lit<"("> + ref<ID> + lit<")">> {};
  using entry = Root;
  using ignored = WS;
};

struct TwoTokenBracket : Bracketed {
  static constexpr auto indent_open = lit<"("> + lit<"[">;
};

struct TwiceNamedBracket : Bracketed {
  static constexpr auto indent_open = lit<"(">;
  static constexpr auto indent_close = lit<"(">;
};

struct ImpliedBracket : Bracketed {
  struct Root : rule<lit<"("> + ref<ID> + implied(lit<")">, eof)> {};
  using entry = Root;
  static constexpr auto indent_close = lit<")">;
};

struct NewlineInWithoutNewline : Bracketed {
  static constexpr auto indent_newline_in = ref<WS>;
};

struct NewlineInAToken : Bracketed {
  using indent_newline = NL;
  static constexpr auto indent_newline_in = ref<ID>;
};

// The grammar's own scope passes the line's terminal, which its rule reads
// under another.
struct ScopedLine : Bracketed {
  struct Root : rule<skip(ignore<WS>, hide<>, ref<ID> + ref<NL> + eof)> {};
  using entry = Root;
  using ignored = NL;
  using indent_newline = NL;
};

void the_line_terminal_is_the_token_rules_read() {
  auto [image, cfg] = lowered<ScopedLine>();
  std::size_t ends = 0;
  for (const auto& production : cfg.productions)
    for (const auto symbol : production.rhs)
      if (is_terminal(symbol) && cfg.terminals[symbol].endsLine()) {
        CHECK(symbol == cfg.newline);
        ++ends;
      }
  CHECK(ends == 1);
}

void a_misdeclared_grammar_is_refused() {
  CHECK(refused<LineIndent>("Line is not a terminal"));
  CHECK(refused<TwiceTrivia>("WS is both ignored and hidden"));
  CHECK(refused<MisdeclaredGrammar<Misdeclared::Counted>>("too many times"));
  CHECK(refused<MisbuiltGrammar<Misbuilt::ID>>("the entry is a terminal"));
  CHECK(!refused<MisbuiltGrammar<Misbuilt::Eleven>>("too many items"));
  CHECK(refused<MisbuiltGrammar<Misbuilt::Twelve>>(
      "an unordered group has too many items"));
  CHECK(refused<MisbuiltGrammar<Misbuilt::CountedItem>>(
      "a counted repetition in an unordered group"));
  using G = cursiv::GrammarSpec;
  constexpr auto kTwoThings =
      "a condition of an implied token that asks two things of one text";
  CHECK(refused<ImpliedOn<&G::lit<"b"> + !G::lit<"c">>>(kTwoThings));
  CHECK(refused<ImpliedOn<G::gap::line + G::gap::none>>(kTwoThings));
  CHECK(refused<ImpliedOn<G::lit<"b">>>("this condition of an implied token"));
  CHECK(!refused<Bracketed>("an indentation bracket"));
  CHECK(refused<TwoTokenBracket>("an indentation bracket is not one token"));
  CHECK(refused<TwiceNamedBracket>("a bracket is named by more than one of"));
  CHECK(refused<ImpliedBracket>("an implied token cannot be a bracket"));
  CHECK(refused<NewlineInWithoutNewline>(
      "indent_newline_in names trivia, but indent_newline names no line "
      "terminal"));
  CHECK(refused<NewlineInAToken>(
      "indent_newline_in names a token that is not trivia"));
}

template <auto Loose>
struct IndentedLevels : cursiv::GrammarSpec {
  struct Primary : rule<create<Binary>(lit<"x">)> {};
  struct E : infix<Primary, Binary,
                   levels(left(indent + lit<"a"> + dedent), left(Loose)),
                   &Binary::child, &Binary::op, &Binary::child> {};
  using entry = E;
};

void a_level_opens_with_an_indentation_token_once() {
  using G = cursiv::GrammarSpec;
  CHECK(refused<IndentedLevels<G::indent + G::lit<"b"> + G::dedent>>(
      "the same indentation token"));
  CHECK(!refused<IndentedLevels<G::dedent + G::lit<"b"> + G::indent>>(
      "the same indentation token"));
  CHECK(!refused<IndentedLevels<G::lit<"b">>>("the same indentation token"));
}

struct Spelled : cursiv::GrammarSpec {
  struct Root : rule<create<Postfix>(lit<"go">)> {};
  using entry = Root;
};

struct SpelledFolded : cursiv::GrammarSpec {
  struct Root : rule<create<Postfix>(ikw<"go">)> {};
  using entry = Root;
};

// Whether lowering `G` with its rows padded to `rows` refuses for its actions.
template <class G>
bool refuses_too_many_actions(std::size_t rows) {
  auto image = grammar_image<View<G>>();
  std::vector<const cursiv::engine::RowDesc*> padded(image.rows.begin(),
                                                     image.rows.end());
  padded.resize(std::max(rows, padded.size()), padded.front());
  image.rows = padded;
  try {
    (void)lower(image);
    return false;
  } catch (const Refused& error) {
    CHECK(std::string_view(error.what()).find("too many actions") !=
          std::string_view::npos);
    return true;
  }
}

void too_many_actions_are_refused() {
  CHECK(refuses_too_many_actions<Spelled>(kActionLimit + 1));
  CHECK(!refuses_too_many_actions<Spelled>(kActionLimit));
  CHECK(!refuses_too_many_actions<SpelledFolded>(kActionLimit - 1));
  CHECK(refuses_too_many_actions<SpelledFolded>(kActionLimit));
}

}  // namespace

int main() {
  a_shared_group_is_lowered_once();
  token_alternatives_keep_their_first_place_among_other_tests();
  shared_bracket_choices_keep_each_terminal_once();
  shared_words_are_listed_once();
  a_write_needs_a_value_its_member_holds();
  the_line_terminal_is_the_token_rules_read();
  a_misdeclared_grammar_is_refused();
  a_level_opens_with_an_indentation_token_once();
  too_many_actions_are_refused();
  return cursiv::test::report("Lower_test");
}
