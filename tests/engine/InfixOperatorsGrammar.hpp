#pragma once

#include <cstdint>

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
// Operators of a precedence table written in place as sequences: each reads as
// an unnamed data rule, and its value is what a data rule's would be.

namespace tinfixop {

enum class Op : std::uint8_t { equal, NOTEQUAL };
enum class Vis : std::uint8_t { Public, Protected, Private };
// No operator gives `unset`: a member left at it was never written.
enum class Mark : std::uint8_t {
  unset,
  power,
  slash,
  divide,
  plus,
  minus,
  le,
  ge,
  less,
  more,
  MOD,
  REM,
  neg,
  inv,
  bang,
  query
};

namespace ast {
struct Expr : cursiv::Extends<cursiv::AstNode> {};
struct Name : cursiv::Extends<Expr> {
  string_view name;
};
struct Text : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  string_view op;
  Expr* right = nullptr;
};
struct Coded : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  Op op = Op::equal;
  Expr* right = nullptr;
};
// Declares no member of its own: its base declares the three an infix writes.
struct Recoded : cursiv::Extends<Coded> {};
struct Listed : cursiv::Extends<Expr> {
  vector<Expr*> items;
  string_view op;
};
struct Doc : cursiv::Extends<cursiv::AstNode> {
  Expr* value = nullptr;
};
struct Decl : cursiv::Extends<cursiv::AstNode> {
  Vis vis = Vis::Private;
  string_view name;
  boolean seen = false;
};
struct Marked : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  Mark op = Mark::unset;
  Expr* right = nullptr;
};
struct MarkedPrefix : cursiv::Extends<Expr> {
  Mark op = Mark::unset;
  Expr* operand = nullptr;
};
struct MarkedPostfix : cursiv::Extends<Expr> {
  Expr* operand = nullptr;
  Mark op = Mark::unset;
};
struct MarkedDoc : cursiv::Extends<cursiv::AstNode> {
  Mark direct = Mark::unset;
  Expr* value = nullptr;
};
}  // namespace ast

struct Base : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct EQ : terminal<as<Op::equal>(lit<"=">)> {};
  using ignored = WS;

  template <class Expression>
  using NameOrParen =
      rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
           (lit<"("> + ref<Expression> + lit<")">)>;
  template <class Expression>
  using Document =
      rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<Expression>)) + eof>;
};

struct Joined : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Text,
                   (left(kw<"NOT">.doc<"Infix negation.">() + kw<"EQUAL">))> {};
  struct Root : Document<E> {};
};

struct Collected : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Listed, left(lit<"+">), &ast::Listed::items,
                   &ast::Listed::op, &ast::Listed::items> {};
  struct Root : Document<E> {};
};

struct Enumerated : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Coded, (left(kw<"NOT"> + kw<"EQUAL">))> {};
  struct Root : Document<E> {};
};

struct Terminal : Base {
  struct E;
  struct NE : terminal<as<Op::NOTEQUAL>(lit<"!=">)> {};
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Coded, (left(ref<EQ> | tight(ref<NE>)))> {};
  struct Root : Document<E> {};
};

struct Guarded : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Coded, (left(ref<EQ> + &lit<"(">))> {};
  struct Root : Document<E> {};
};

struct Adjacent : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E
      : infix<Primary, ast::Text, (left(lit<">"> + gap::none + lit<">">))> {};
  struct Root : Document<E> {};
};

struct Tight : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Text, (left(tight(lit<">"> + lit<">">)))> {};
  struct Root : Document<E> {};
};

struct Shared : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Text,
                   levels(left(kw<"IS"> + kw<"EQUAL">),
                          left(kw<"IS"> + kw<"LIKE">))> {};
  struct Root : Document<E> {};
};

struct Arm : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Text,
                   (left(lit<"+"> | (kw<"NOT"> + kw<"EQUAL">)))> {};
  struct Root : Document<E> {};
};

struct Grouped : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Text,
                   levels(left(kw<"A"> + kw<"B">), right(kw<"C"> + kw<"D">),
                          nonassoc(kw<"E"> + kw<"F">))> {};
  struct Root : Document<E> {};
};

struct Between : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Text,
                   (left(kw<"NOT"> + !gap::line + kw<"EQUAL">))> {};
  struct Root : Document<E> {};
};

// A sign a gap makes an operator, where the next column may open with the same
// sign and an operand opens with a guard: past its own condition, the
// operator's reading joins the column's at that guard, and it is the better of
// the two.
struct Rowed : Base {
  struct E;
  struct Named : NameOrParen<E> {};
  static constexpr auto head = ref<ID> + &lit<"(">;
  struct Atom : rule<!head + ref<Named>> {};
  struct Primary : rule<(lit<"-"> + ref<Atom>) | ref<Atom>> {};
  struct E : infix<Primary, ast::Text,
                   (left((gap::none + lit<"-">) | (lit<"-"> + !gap::none)))> {};
  struct Row
      : rule<create<ast::Listed>(some(append<&ast::Listed::items>(ref<E>)))> {};
  struct Array
      : rule<create<ast::Listed>(
            lit<"["> +
            many(append<&ast::Listed::items>(ref<Row>) + some(lit<";">)) +
            option(append<&ast::Listed::items>(ref<Row>)) + lit<"]">)> {};
  struct Root
      : rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<Array>)) + eof> {};
};

struct Lead : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Coded, (left(!gap::line + ref<EQ>))> {};
  struct Root : Document<E> {};
};

// `as<V>` names in place the constant an operator denotes: one token is a
// terminal of its own, a phrase a value rule with trivia between its words.
struct Valued : Base {
  struct E;
  struct NE : terminal<lit<"<>">> {};
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Coded,
                   left(as<Op::equal>(lit<"==">) |
                        as<Op::NOTEQUAL>(kw<"IS"> + kw<"NOT">) |
                        as<Op::NOTEQUAL>(ref<NE>) |
                        as<Op::NOTEQUAL>(ref<terminal<lit<"~=">>>))> {};
  struct Root : Document<E> {};
};

// `as<V>` as the payload of an assignment: the member takes the constant,
// whether one word or two spelled it.
struct Stated : Base {
  struct Root
      : rule<create<ast::Doc>(assign<&ast::Doc::value>(
                 create<ast::Coded>(assign<&ast::Coded::op>(
                     as<Op::equal>(kw<"SAME">) |
                     as<Op::NOTEQUAL>(kw<"NOT">.doc<"Prefix negation.">() +
                                      kw<"SAME">))))) +
             eof> {};
};

// A data rule passes the value of the alternative it took, called directly,
// through another rule, in place, or inside a region with conditions. Two
// words may spell one value.
struct Visible : Base {
  struct NOTE : terminal<lit<"#">> {};
  struct Pub : terminal<as<Vis::Public>(kw<"public">)> {};
  struct Priv : terminal<as<Vis::Private>(kw<"private">)> {};
  struct Visibility : rule<as<Vis::Public>(kw<"public">) |
                           as<Vis::Protected>(kw<"protected">) |
                           as<Vis::Private>(kw<"private">)> {};
  struct Wordy : rule<as<Vis::Public>(kw<"is"> + kw<"public">) |
                      as<Vis::Protected>(kw<"is"> + kw<"protected">)> {};
  struct Access : rule<ref<Visibility>> {};
  struct Tight : rule<tight(ref<Visibility> + &ref<ID>)> {};
  struct Region
      : rule<skip(ignore<WS>, hide<>, ref<Visibility> + &ref<ID>) + &ref<ID>> {
  };
  struct Root
      : rule<create<ast::Decl>(
                 (kw<"called"> + assign<&ast::Decl::vis>(ref<Visibility>)) |
                 (kw<"lone"> + assign<&ast::Decl::vis>(ref<Access>)) |
                 (kw<"wordy"> + assign<&ast::Decl::vis>(ref<Wordy>)) |
                 (kw<"region"> + assign<&ast::Decl::vis>(ref<Region>)) |
                 (kw<"tight"> + assign<&ast::Decl::vis>(ref<Tight>)) |
                 (kw<"regioned"> +
                  assign<&ast::Decl::vis>(
                      skip(ignore<WS>, hide<>, ref<Visibility> + &ref<ID>) +
                      &ref<ID>)) |
                 (kw<"tightened"> +
                  assign<&ast::Decl::vis>(tight(ref<Visibility> + &ref<ID>))) |
                 (kw<"tightenedrepeated"> +
                  assign<&ast::Decl::vis>(
                      tight(ref<Visibility> + repeat<1>(&ref<ID>)))) |
                 (kw<"regionedtail"> +
                  assign<&ast::Decl::vis>(ref<Visibility> +
                                          skip(ignore<WS>, hide<>, &ref<ID>))) |
                 (kw<"tightbefore"> +
                  assign<&ast::Decl::vis>(tight(ref<Visibility>) + &ref<ID>)) |
                 (kw<"flagged"> +
                  tight(assign<&ast::Decl::vis>(ref<Visibility>) +
                        flag<&ast::Decl::seen>(&ref<ID>))) |
                 (kw<"repeated"> +
                  tight(assign<&ast::Decl::vis>(ref<Visibility>) +
                        repeat<1>(&ref<ID>))) |
                 (kw<"flaggedrepeated"> +
                  tight(assign<&ast::Decl::vis>(ref<Visibility>) +
                        flag<&ast::Decl::seen>(repeat<1>(&ref<ID>)))) |
                 (kw<"scopedchoice"> +
                  assign<&ast::Decl::vis>(tight(tight(ref<Pub> | ref<Priv>)))) |
                 (kw<"guardedchoice"> +
                  assign<&ast::Decl::vis>((ref<Pub> | ref<Priv>)+&ref<ID>)) |
                 (kw<"optionalvalue"> +
                  assign<&ast::Decl::vis>(option(ref<Pub> | ref<Priv>))) |
                 (kw<"inline"> +
                  assign<&ast::Decl::vis>(as<Vis::Public>(kw<"public">) |
                                          as<Vis::Protected>(kw<"protected">) |
                                          as<Vis::Private>(kw<"private">)))) +
             assign<&ast::Decl::name>(ref<ID>) + eof> {};
};

// `infix<>` builds the class it names, though a base declares the members.
struct Derived : Base {
  struct E;
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Recoded,
                   levels(left(as<Op::NOTEQUAL>(lit<"!=">)),
                          right(as<Op::equal>(lit<":=">)))> {};
  struct Root : Document<E> {};
};

// An operator a recursive data rule spells: any number of `!`, then `+`.
struct Recursive : Base {
  struct E;
  struct Bang : rule<lit<"+"> | (lit<"!"> + ref<Bang>)> {};
  struct Primary : NameOrParen<E> {};
  struct E
      : infix<Primary, ast::Text, levels(left(ref<Bang>), left(lit<"-">))> {};
  struct Root : Document<E> {};
};

// A condition in an operator reads the token its first terminals lengthen,
// in front of the operator's token and behind it.
struct Lengthened : Base {
  struct E;
  struct Primary : rule<create<ast::Name>(many(lit<">">) +
                                          assign<&ast::Name::name>(ref<ID>)) |
                        (lit<"("> + ref<E> + lit<")">)> {};
  struct E : infix<Primary, ast::Text,
                   levels(left(lit<"+">), left(!lit<"->"> + lit<"-">),
                          left(lit<"*"> + !lit<">>">))> {};
  struct Root : Document<E> {};
};

// An operator a data rule spells takes the constant of the alternative it
// read, at every kind of level, beside operators that name their value
// themselves.
struct Marking : Base {
  struct E;
  struct SLASH : rule<as<Mark::slash>(lit<"/">) | as<Mark::divide>(lit<"÷">)> {
  };
  struct NEG : rule<as<Mark::neg>(lit<"~">) | as<Mark::inv>(lit<"¬">)> {};
  struct BANG : rule<as<Mark::bang>(lit<"!">) | as<Mark::query>(lit<"?">)> {};
  struct Plus : rule<as<Mark::plus>(lit<"+">)> {};
  struct Minus : rule<as<Mark::minus>(lit<"-">)> {};
  struct Sign : rule<ref<Plus> | ref<Minus>> {};
  struct LessEqual : rule<as<Mark::le>(lit<"<"> + lit<"=">)> {};
  struct MoreEqual : rule<as<Mark::ge>(lit<">"> + lit<"=">)> {};
  struct Bound : rule<ref<LessEqual> | ref<MoreEqual>> {};
  struct Order : rule<as<Mark::less>(kw<"IS"> + kw<"LESS">) |
                      as<Mark::more>(kw<"IS"> + kw<"MORE">)> {};
  struct POWER : terminal<as<Mark::power>(lit<"^"> | lit<"**">)> {};
  struct Primary : NameOrParen<E> {};
  struct E : infix<Primary, ast::Marked,
                   levels(postfix<&ast::MarkedPostfix::operand,
                                  &ast::MarkedPostfix::op>(ref<BANG>),
                          prefix<&ast::MarkedPrefix::op,
                                 &ast::MarkedPrefix::operand>(ref<NEG>),
                          right(ref<POWER>), left(ref<SLASH>), left(ref<Sign>),
                          left(kw<"MOD"> | as<Mark::REM>(lit<"%">)),
                          nonassoc(ref<Bound> | ref<Order>))> {};
  struct Root : rule<create<ast::MarkedDoc>(
                         assign<&ast::MarkedDoc::direct>(ref<SLASH>) +
                         lit<";"> + assign<&ast::MarkedDoc::value>(ref<E>)) +
                     eof> {};
};

// Two tables give `+` a level and a grouping each. A table whose operand ends
// with the other's expression leaves `+` to that expression.
struct Tables : Base {
  struct Sum;
  struct Type;
  struct Primary : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
                        (lit<"("> + ref<Sum> + lit<")">)> {};
  struct Sum
      : infix<Primary, ast::Text, levels(left(lit<"*">), left(lit<"+">))> {};
  struct Atom
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
             (lit<"["> + ref<Type> + lit<"]">) | (lit<"@"> + ref<Sum>)> {};
  struct Type
      : infix<Atom, ast::Text, levels(right(lit<"+">), left(lit<"|">))> {};
  struct Root : rule<create<ast::Doc>(
                         (lit<"sum:"> + assign<&ast::Doc::value>(ref<Sum>)) |
                         (lit<"type:"> + assign<&ast::Doc::value>(ref<Type>))) +
                     eof> {};
};

struct Suite : Base {
  struct Root : rule<(lit<"joined:"> + ref<Joined::Root>) |
                     (lit<"collected:"> + ref<Collected::Root>) |
                     (lit<"enumerated:"> + ref<Enumerated::Root>) |
                     (lit<"terminal:"> + ref<Terminal::Root>) |
                     (lit<"guarded:"> + ref<Guarded::Root>) |
                     (lit<"adjacent:"> + ref<Adjacent::Root>) |
                     (lit<"tight:"> + ref<Tight::Root>) |
                     (lit<"arm:"> + ref<Arm::Root>) |
                     (lit<"grouped:"> + ref<Grouped::Root>) |
                     (lit<"between:"> + ref<Between::Root>) |
                     (lit<"lead:"> + ref<Lead::Root>) |
                     (lit<"rowed:"> + ref<Rowed::Root>) |
                     (lit<"valued:"> + ref<Valued::Root>) |
                     (lit<"stated:"> + ref<Stated::Root>) |
                     (lit<"visible:"> + ref<Visible::Root>) |
                     (lit<"noted:"> + skip(ignore<WS, Visible::NOTE>, hide<>,
                                           ref<Visible::Root>)) |
                     (lit<"derived:"> + ref<Derived::Root>) |
                     (lit<"recursive:"> + ref<Recursive::Root>) |
                     (lit<"lengthened:"> + ref<Lengthened::Root>) |
                     (lit<"tables:"> + ref<Tables::Root>) |
                     (lit<"marking:"> + ref<Marking::Root>)> {};
  using entry = Root;
};

}  // namespace tinfixop

// A level that groups nothing: two of its operators in a row, with nothing
// that groups between them, are no expression.

namespace tnonassoc {

namespace ast {
struct Expr : cursiv::Extends<cursiv::AstNode> {};
struct Atom : cursiv::Extends<Expr> {
  string_view name;
};
struct Binary : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  string_view op;
  Expr* right = nullptr;
};
struct Unary : cursiv::Extends<Expr> {
  string op;
  Expr* operand = nullptr;
};
struct Document : cursiv::Extends<cursiv::AstNode> {
  Expr* value = nullptr;
  Expr* next = nullptr;
};
}  // namespace ast

struct Base : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct E;
  struct Primary : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>)) |
                        (lit<"("> + ref<E> + lit<")">)> {};
  struct E : infix<Primary, ast::Binary,
                   levels(left(lit<"*~">), left(lit<"+~">),
                          nonassoc(lit<"<~"> | lit<">~">), left(lit<"&~">))> {};
  struct Root
      : rule<create<ast::Document>(assign<&ast::Document::value>(ref<E>)) +
             eof> {};
  using entry = Root;
  using ignored = WS;
};

// A rule of one level that groups nothing: behind its operand comes only the
// operator it refuses.
struct Alone : Base {
  struct Operand : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>))> {
  };
  struct E : infix<Operand, ast::Binary, nonassoc(lit<"<~">)> {};
  struct Root
      : rule<create<ast::Document>(assign<&ast::Document::value>(ref<E>)) +
             eof> {};
  using entry = Root;
};

// An operator that begins with what may read nothing.
struct Led : Base {
  struct Operand : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>))> {
  };
  struct E : infix<Operand, ast::Binary, left(many(lit<"!~">) + lit<"-~">)> {};
  struct Root
      : rule<create<ast::Document>(assign<&ast::Document::value>(ref<E>)) +
             eof> {};
  using entry = Root;
};

// An operator spelled as a keyword that another rule reads behind the
// expression.
struct Twin : Base {
  struct OVER : terminal<lit<"%~">> {};
  struct Operand : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>))> {
  };
  struct E : infix<Operand, ast::Binary, nonassoc(ref<OVER>)> {};
  struct Root : rule<create<ast::Document>(
                         (lit<"@~"> + assign<&ast::Document::value>(ref<E>) +
                          lit<"%~"> + lit<"@~">) |
                         assign<&ast::Document::value>(ref<E>)) +
                     eof> {};
  using entry = Root;
};

// The same with an operator the matcher reads.
struct Matched : Base {
  struct OVER : terminal<!(lit<"Q"> + many(d) + !cr<"A-Z">)+some(cr<"A-Z">)> {};
  struct WORD : terminal<some(cr<"A-Z">)> {};
  struct Operand : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>))> {
  };
  struct E : infix<Operand, ast::Binary, nonassoc(ref<OVER>)> {};
  struct Root : rule<create<ast::Document>(
                         (lit<"@~"> + assign<&ast::Document::value>(ref<E>) +
                          ref<WORD> + lit<"@~">) |
                         assign<&ast::Document::value>(ref<E>)) +
                     eof> {};
  using entry = Root;
};

// Operators of one level that read the same text: of two and of three tokens,
// in both orders, then a token, the same behind a rule, and two of it.
template <auto... Levels>
struct Ranked : Base {
  struct Operand : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>))> {
  };
  struct E : infix<Operand, ast::Binary, levels(Levels...)> {};
  struct Root
      : rule<create<ast::Document>(assign<&ast::Document::value>(ref<E>)) +
             eof> {};
  using entry = Root;
};
struct Tildes : cursiv::GrammarSpec {
  struct One : rule<lit<"~">> {};
  struct Run : rule<some(lit<"~">)> {};
  static constexpr auto two = lit<"~"> + lit<"~">;
  static constexpr auto three = lit<"~"> + lit<"~"> + lit<"~">;
  struct TwoFirst : Ranked<prefix<ast::Unary>(two | three)> {};
  struct ThreeFirst : Ranked<prefix<ast::Unary>(three | two)> {};
  struct Copies : Ranked<prefix<ast::Unary>(ref<One> | lit<"~"> |
                                            (ref<One> + ref<One>))> {};
  struct RunFirst
      : Ranked<prefix<ast::Unary>(ref<Run>), prefix<ast::Unary>(lit<"~">)> {};
};

// Levels that share a spelling, and two expressions side by side.
template <auto... Levels>
struct Dashed : Base {
  struct E;
  struct Operand : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>)) |
                        (lit<"("> + ref<E> + lit<")">)> {};
  struct E : infix<Operand, ast::Binary, levels(Levels...)> {};
  struct Root : rule<create<ast::Document>(
                         assign<&ast::Document::value>(ref<E>) +
                         option(assign<&ast::Document::next>(ref<E>))) +
                     eof> {};
  using entry = Root;
};
struct Dashes : cursiv::GrammarSpec {
  struct Shared : Dashed<left(lit<"*~">), prefix<ast::Unary>(lit<"-~">),
                         left(lit<"-~"> + lit<"<">), left(lit<"-~">)> {};
  struct Spaced : Dashed<nonassoc(!gap::none + lit<"-~">),
                         prefix<ast::Unary>(gap::none + lit<"-~">)> {};
  struct EitherGap : Dashed<nonassoc(gap::none + lit<"-~">),
                            nonassoc(!gap::none + lit<"-~">)> {};
  struct Touching
      : Dashed<left(gap::none + lit<"-~"> + lit<"<">), nonassoc(lit<"-~">)> {};
};

// An operator that a rule outside the table reads too.
struct Reread : Base {
  struct Dash : rule<lit<"-~">> {};
  struct Operand
      : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>)) |
             create<ast::Unary>(assign<&ast::Unary::op>(ref<Dash>) +
                                assign<&ast::Unary::operand>(ref<Operand>))> {};
  struct E : infix<Operand, ast::Binary,
                   levels(left(gap::none + ref<Dash>),
                          left(lit<"-~"> + lit<"<">), left(lit<"+~">))> {};
  struct Root : rule<create<ast::Document>(
                         assign<&ast::Document::value>(ref<E>) +
                         option(assign<&ast::Document::next>(ref<E>))) +
                     eof> {};
  using entry = Root;
};

// A quote, which may only begin a line, begins with an operator.
struct Quoting : Base {
  struct QUOTE : terminal<lit<"%~"> + some(cr<"a-z ">) + lit<"%~">> {};
  struct Operand : rule<create<ast::Atom>(
                       assign<&ast::Atom::name>(ref<ID> | ref<QUOTE>))> {};
  struct E
      : infix<Operand, ast::Binary, levels(left(lit<"%~">), left(lit<"-~">))> {
  };
  struct Root : rule<create<ast::Document>(
                         assign<&ast::Document::value>(ref<E>) +
                         implied(lit<";">, gap::line | eof) +
                         option(assign<&ast::Document::next>(ref<E>))) +
                     eof> {};
  using entry = Root;
};

// Two rules with the same operators, which begin with one token.
struct Doubled : Base {
  struct Operand : rule<create<ast::Atom>(assign<&ast::Atom::name>(ref<ID>))> {
  };
  static constexpr auto table =
      levels(left(lit<"<~"> + lit<"<~">), left(lit<"<~"> + lit<">~">),
             nonassoc((lit<">~"> + lit<"<~">) | (lit<">~"> + lit<">~">)));
  struct E : infix<Operand, ast::Binary, table> {};
  struct F : infix<Operand, ast::Binary, table> {};
  struct Root : rule<create<ast::Document>(
                         (lit<"@~"> + assign<&ast::Document::value>(ref<F>)) |
                         assign<&ast::Document::value>(ref<E>)) +
                     eof> {};
  using entry = Root;
};

}  // namespace tnonassoc

namespace telectionloop {

struct Expression : cursiv::Extends<cursiv::AstNode> {};
struct Atom : cursiv::Extends<Expression> {};
struct Binary : cursiv::Extends<Expression> {
  Expression* left{};
  string_view op;
  Expression* right{};
};
struct Function : cursiv::Extends<Expression> {
  Expression* body{};
};
struct Include : cursiv::Extends<Expression> {
  Expression* body{};
};
struct Cast : cursiv::Extends<Expression> {
  Expression* body{};
};
struct Rc : cursiv::Extends<Expression> {
  boolean extra{};
};
struct Ns : cursiv::Extends<Expression> {
  Rc* child{};
};
struct Wild : cursiv::Extends<Expression> {
  boolean star{};
};
struct ExpressionDocument : cursiv::Extends<cursiv::AstNode> {
  Expression* value{};
};
struct Statement : cursiv::Extends<cursiv::AstNode> {};
struct Leaf : cursiv::Extends<Statement> {};
struct If : cursiv::Extends<Statement> {
  Statement* then{};
  Statement* other{};
};
struct StatementDocument : cursiv::Extends<cursiv::AstNode> {
  vector<Statement*> items;
};

struct Common : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  using ignored = WS;
};

struct Choice : Common {
  struct RC
      : rule<create<Rc>((lit<"x"> + flag<&Rc::extra>(lit<"y">)) | lit<"x">)> {};
  struct RS
      : rule<create<Ns>(assign<&Ns::child>(ref<RC>) + lit<"y">) | ref<RC>> {};
  struct Root : rule<create<ExpressionDocument>(
                         assign<&ExpressionDocument::value>(ref<RS>)) +
                     eof> {};
  using entry = Root;
};

// One level of `infix` groups to the left. Its prefix primaries call the
// complete expression, so a function/include/cast body can still grow.
struct Direct : Common {
  struct E;
  struct Primary
      : rule<create<Atom>(lit<"a">) |
             create<Function>(kw<"fn"> + lit<"=>"> +
                              assign<&Function::body>(ref<E>)) |
             create<Include>(kw<"include"> + assign<&Include::body>(ref<E>)) |
             create<Cast>(kw<"cast"> + assign<&Cast::body>(ref<E>)) |
             (lit<"("> + ref<E> + lit<")">)> {};
  struct E : infix<Primary, Binary, left(lit<"+">)> {};
  struct Root : rule<create<ExpressionDocument>(
                         assign<&ExpressionDocument::value>(ref<E>)) +
                     eof> {};
  using entry = Root;
};

// Levels are declared tightest first. A named terminal and grouping exercise
// the same boundaries as inline operators and primaries.
struct Multi : Common {
  struct E;
  struct Star : terminal<lit<"*">> {};
  struct Primary
      : rule<create<Atom>(lit<"a">) |
             create<Function>(kw<"fn"> + lit<"=>"> +
                              assign<&Function::body>(ref<E>)) |
             create<Include>(kw<"include"> + assign<&Include::body>(ref<E>)) |
             create<Cast>(kw<"cast"> + assign<&Cast::body>(ref<E>)) |
             (lit<"("> + ref<E> + lit<")">)> {};
  struct E : infix<Primary, Binary, levels(left(ref<Star>), left(lit<"+">))> {};
  struct Root : rule<create<ExpressionDocument>(
                         assign<&ExpressionDocument::value>(ref<E>)) +
                     eof> {};
  using entry = Root;
};

// A token that may go on inside a primary or begin a binary operator: the
// primary's alternatives decide first, in written order, then its options.
struct Operand : Common {
  struct E;
  struct Closure : rule<lit<"*"> | lit<"+">> {};
  struct VarName : rule<lit<"a">> {};
  struct CallName : rule<lit<"a">> {};
  struct Base
      : rule<(lit<"("> + ref<E> + lit<")">) | create<Atom>(ref<VarName>) |
             create<Wild>(lit<"b"> + option(flag<&Wild::star>(lit<"*">))) |
             create<Function>(ref<CallName> + option(ref<Closure>) + lit<"("> +
                              assign<&Function::body>(ref<E>) + lit<")">)> {};
  struct Primary
      : rule<ref<Base> + many(nest<Include, &Include::body>(lit<"!">))> {};
  struct Unary : rule<create<Cast>(lit<"+"> + assign<&Cast::body>(ref<Unary>)) |
                      ref<Primary>> {};
  struct E : infix<Unary, Binary, levels(left(lit<"*">), left(lit<"+">))> {};
  struct Root : rule<create<ExpressionDocument>(
                         assign<&ExpressionDocument::value>(ref<E>)) +
                     eof> {};
  using entry = Root;
};

// Two folds of one text that part where their bases end: the bases compare
// first, in written order, whatever text each one reads.
struct Fold : Common {
  struct Item;
  struct Base
      : rule<create<Atom>(lit<"a">) |
             create<Function>(lit<"a"> + lit<","> + lit<"("> +
                              assign<&Function::body>(ref<Item>) + lit<")">)> {
  };
  struct Item
      : rule<ref<Base> + many(nest<Include, &Include::body>(lit<"!">))> {};
  struct List
      : rule<ref<Item> + many(nest<Binary, &Binary::left>(
                             assign<&Binary::op>(lit<",">) + lit<"("> +
                             assign<&Binary::right>(ref<Item>) + lit<")">))> {};
  struct Root : rule<create<ExpressionDocument>(
                         assign<&ExpressionDocument::value>(ref<List>)) +
                     eof> {};
  using entry = Root;
};

struct Statements : Common {
  struct S;
  struct IfRule
      : rule<create<If>(kw<"if"> + kw<"c"> + kw<"then"> +
                        assign<&If::then>(ref<S>) +
                        option(kw<"else"> + assign<&If::other>(ref<S>)))> {};
  struct S : rule<ref<IfRule> | create<Leaf>(lit<"x">)> {};
  struct Root : rule<create<StatementDocument>(
                         append<&StatementDocument::items>(ref<S>)) +
                     eof> {};
  using entry = Root;
};
struct StatementLoop : Statements {
  struct Root : rule<create<StatementDocument>(
                         some(append<&StatementDocument::items>(ref<S>))) +
                     eof> {};
  using entry = Root;
};

struct Suite : Common {
  struct Root : rule<ref<Choice::Root> | (lit<"direct:"> + ref<Direct::Root>) |
                     (lit<"multi:"> + ref<Multi::Root>) |
                     (lit<"operand:"> + ref<Operand::Root>) |
                     (lit<"fold:"> + ref<Fold::Root>) |
                     (lit<"statement:"> + ref<Statements::Root>) |
                     (lit<"loop:"> + ref<StatementLoop::Root>)> {};
  using entry = Root;
};
}  // namespace telectionloop

// All operator contracts have the same whitespace and word-boundary policy.
// Prefixes choose the original entries while sharing one pair of parsers.
namespace toperators {
struct Suite : tinfixop::Base {
  struct Root
      : rule<ref<tinfixop::Suite::Root> |
             (lit<"shared:"> + ref<tinfixop::Shared::Root>) |
             (lit<"nonassoc:"> + ref<tnonassoc::Base::Root>) |
             (lit<"alone:"> + ref<tnonassoc::Alone::Root>) |
             (lit<"led:"> + ref<tnonassoc::Led::Root>) |
             (lit<"twin:"> + ref<tnonassoc::Twin::Root>) |
             (lit<"matched:"> + ref<tnonassoc::Matched::Root>) |
             (lit<"twofirst:"> + ref<tnonassoc::Tildes::TwoFirst::Root>) |
             (lit<"threefirst:"> + ref<tnonassoc::Tildes::ThreeFirst::Root>) |
             (lit<"copies:"> + ref<tnonassoc::Tildes::Copies::Root>) |
             (lit<"runfirst:"> + ref<tnonassoc::Tildes::RunFirst::Root>) |
             (lit<"dashes:"> + ref<tnonassoc::Dashes::Shared::Root>) |
             (lit<"spaced:"> + ref<tnonassoc::Dashes::Spaced::Root>) |
             (lit<"eithergap:"> + ref<tnonassoc::Dashes::EitherGap::Root>) |
             (lit<"touching:"> + ref<tnonassoc::Dashes::Touching::Root>) |
             (lit<"reread:"> + ref<tnonassoc::Reread::Root>) |
             (lit<"quoting:"> + ref<tnonassoc::Quoting::Root>) |
             (lit<"doubled:"> + ref<tnonassoc::Doubled::Root>) |
             (lit<"election:"> + ref<telectionloop::Suite::Root>)> {};
  using entry = Root;
};
}  // namespace toperators
