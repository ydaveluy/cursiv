#pragma once

#include <cstdint>
#include <string_view>

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

// Prefix and postfix levels in a precedence table: each applies to everything
// that binds tighter than it, a prefix may begin any operand and a postfix may
// end any operand.

namespace tunary {

enum class Step : std::uint8_t { inc, dec, bang };

namespace ast {
struct Expr : cursiv::Extends<cursiv::AstNode> {};
struct Name : cursiv::Extends<Expr> {
  string_view name;
};
struct Binary : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  string_view op;
  Expr* right = nullptr;
};
struct Unary : cursiv::Extends<Expr> {
  string_view op;
  Expr* operand = nullptr;
};
// Declares no member of its own: its base declares the two a level writes.
struct Signed : cursiv::Extends<Unary> {};
struct Not : cursiv::Extends<Expr> {
  string_view word;
  Expr* body = nullptr;
};
struct Postfix : cursiv::Extends<Expr> {
  Expr* operand = nullptr;
  Step op = Step::inc;
};
struct Wrapped : cursiv::Extends<Expr> {
  Expr* value = nullptr;
};
struct Doc : cursiv::Extends<cursiv::AstNode> {
  Expr* value = nullptr;
};
struct Block : cursiv::Extends<Expr> {
  vector<Expr*> items;
};
// A block between braces, whose line ends count inside brackets that mute them.
struct Braced : cursiv::Extends<Block> {};
struct Lines : cursiv::Extends<cursiv::AstNode> {
  vector<Expr*> items;
};
}  // namespace ast

struct Base : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  using ignored = WS;
};

// The class forms, in an `infix<>` table.
struct Table : Base {
  struct E;
  struct Primary : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
                        (lit<"("> + ref<E> + lit<")">)> {};
  struct E : infix<Primary, ast::Binary,
                   levels(postfix<ast::Postfix>(as<Step::inc>(lit<"++">) |
                                                as<Step::dec>(lit<"--">)),
                          prefix<ast::Signed>(lit<"-"> | lit<"!">),
                          left(lit<"*"> | lit<"/">), left(lit<"+"> | lit<"-">),
                          nonassoc(lit<"<"> | lit<">">),
                          prefix<&ast::Not::word, &ast::Not::body>(
                              option(lit<"~">) + kw<"NOT">),
                          left(kw<"AND">), left(kw<"OR">))> {};
  struct Root : rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<E>)) + eof> {
  };
};

// A table its primary reads again at its end: every climb of a chain of bodies
// ends on the token after the last one.
struct Bodies : Base {
  struct E;
  struct Primary : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
                        create<ast::Wrapped>(
                            kw<"fn"> + assign<&ast::Wrapped::value>(ref<E>))> {
  };
  struct E : infix<Primary, ast::Binary, left(lit<"+">)> {};
  struct Root : rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<E>)) +
                     lit<";"> + eof> {};
};

// The member forms, in an `infix<>` table, with a postfix level looser than a
// binary one.
struct Members : Base {
  struct E;
  struct Primary : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
                        (lit<"("> + ref<E> + lit<")">)> {};
  struct E
      : infix<Primary, ast::Binary,
              levels(prefix<&ast::Unary::op, &ast::Unary::operand>(lit<"~">),
                     left(lit<"&">),
                     postfix<&ast::Postfix::operand, &ast::Postfix::op>(
                         as<Step::bang>(lit<"!">)))> {};
  struct Root : rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<E>)) + eof> {
  };
};

// A primary that begins with the token a prefix level reads.
struct Signs : Base {
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  struct Primary
      : rule<ref<Name> |
             create<ast::Wrapped>(lit<"-"> +
                                  assign<&ast::Wrapped::value>(ref<Name>))> {};
  struct E : infix<Primary, ast::Binary,
                   levels(prefix<ast::Signed>(lit<"-">), left(lit<"*">))> {};
  struct Root : rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<E>)) + eof> {
  };
};

// A table of a prefix level alone writes no left operand: a rule that takes
// its node over writes one.
struct Adopted : Base {
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  struct Word : rule<create<ast::Binary>(assign<&ast::Binary::op>(ref<ID>))> {};
  struct E : infix<Word, ast::Binary,
                   prefix<&ast::Binary::op, &ast::Binary::right>(lit<"-">)> {};
  struct Left
      : rule<ref<E> + lit<"<"> + assign<&ast::Binary::left>(ref<Name>)> {};
  // Its operand members are no binary level's: one member may name both.
  struct Same
      : infix<Word, ast::Binary,
              prefix<&ast::Binary::op, &ast::Binary::right>(lit<"!">),
              &ast::Binary::right, &ast::Binary::op, &ast::Binary::right> {};
  struct Root
      : rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<Left> | ref<Same>)) +
             eof> {};
};

// Binary operators that read on within a line only: a line that opens with
// one begins a statement of its own.
struct Gapped : Base {
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  static constexpr auto sign = lit<"+"> | lit<"-">;
  template <auto Op>
  struct Lined : rule<!gap::line + Op> {};
  struct E;
  static constexpr auto eos = implied(lit<";">, gap::line | &lit<"}"> | eof);
  struct Primary
      : rule<ref<Name> |
             create<ast::Block>(lit<"["> +
                                many(append<&ast::Block::items>(ref<E>)) +
                                lit<"]">) |
             create<ast::Braced>(
                 lit<"{"> + many(append<&ast::Block::items>(ref<E>) + eos) +
                 lit<"}">)> {};
  struct E
      : infix<Primary, ast::Binary,
              levels(prefix<ast::Signed>(sign), left(ref<Lined<lit<"*">>>),
                     left(ref<Lined<sign>>), nonassoc(ref<Lined<lit<"<">>>))> {
  };
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<E>) + eos)) +
                     eof> {};
};

// The same operators, their guard read through a rule of its own.
struct Factored : Gapped {
  struct SameLine : rule<!gap::line> {};
  template <auto Op>
  struct Lined : rule<ref<SameLine> + Op> {};
  struct E
      : infix<Name, ast::Binary,
              levels(prefix<ast::Signed>(sign), left(ref<Lined<lit<"*">>>),
                     left(ref<Lined<sign>>), nonassoc(ref<Lined<lit<"<">>>))> {
  };
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<E>) + eos)) +
                     eof> {};
};

// The same operators, read on their operand's line or after a blank: a guard
// of two alternatives, written in place, then through a rule of its own.
struct Either : Gapped {
  template <auto Op>
  struct Lined : rule<((!gap::line) | gap::has(lit<" ">)) + Op> {};
  struct E
      : infix<Name, ast::Binary,
              levels(prefix<ast::Signed>(sign), left(ref<Lined<lit<"*">>>),
                     left(ref<Lined<sign>>), nonassoc(ref<Lined<lit<"<">>>))> {
  };
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<E>) + eos)) +
                     eof> {};
};
struct EitherRule : Gapped {
  struct OnLine : rule<(!gap::line) | gap::has(lit<" ">)> {};
  template <auto Op>
  struct Lined : rule<ref<OnLine> + Op> {};
  struct E
      : infix<Name, ast::Binary,
              levels(prefix<ast::Signed>(sign), left(ref<Lined<lit<"*">>>),
                     left(ref<Lined<sign>>), nonassoc(ref<Lined<lit<"<">>>))> {
  };
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<E>) + eos)) +
                     eof> {};
};

// Operators that tests of their own let begin in several ways: the same token
// through another rule or not, one way within another, and behind a token that
// a test may stand for.
struct Ways : Gapped {
  static constexpr auto blank = gap::has(lit<" ">);
  struct Sign : rule<some(lit<"~">) | lit<"-">> {};
  struct Minus : rule<(!gap::line + ref<Sign>) | (blank + ref<Sign>)> {};
  struct Times : rule<(!gap::line + lit<"*">) |
                      (!gap::line + blank + lit<"*"> + lit<">">)> {};
  struct Over : rule<(blank | lit<"!">)+lit<"/">> {};
  struct Modulo : rule<(!gap::line + !(lit<"%"> + lit<"=">)+lit<"%">) |
                       (blank + lit<"%"> + lit<"%">)> {};
  struct E : infix<Name, ast::Binary,
                   levels(left(ref<Times>), left(ref<Over>), left(ref<Modulo>),
                          left(ref<Minus>), nonassoc(ref<Lined<lit<"<">>>),
                          left(lit<"|">))> {};
  static constexpr auto opening =
      lit<"-"> | lit<"~"> | lit<"*"> | lit<"/"> | (lit<"%"> + option(lit<"=">));
  struct Statement
      : rule<ref<E> |
             create<ast::Signed>(assign<&ast::Unary::op>(opening) +
                                 assign<&ast::Unary::operand>(ref<E>))> {};
  struct Root : rule<create<ast::Lines>(many(
                         append<&ast::Lines::items>(ref<Statement>) + eos)) +
                     eof> {};
};

// Guarded operators of three levels that begin alike: where the guard fails,
// their first token begins a statement.
struct Shifted : Gapped {
  static constexpr auto gt = lit<">">;
  struct E : infix<Name, ast::Binary,
                   levels(left(ref<Lined<gt + gap::none + gt>>), left(lit<"+">),
                          nonassoc(ref<Lined<gt>>),
                          left(ref<Lined<gt + gap::none + lit<"=">>>),
                          left(lit<"|">))> {};
  struct Statement
      : rule<ref<E> |
             create<ast::Signed>(assign<&ast::Unary::op>(gt) +
                                 assign<&ast::Unary::operand>(ref<E>))> {};
  struct Root : rule<create<ast::Lines>(many(
                         append<&ast::Lines::items>(ref<Statement>) + eos)) +
                     eof> {};
};

// A table its primary reaches at its left edge.
struct Cyclic : Base {
  struct E;
  struct Primary : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
                        (lit<"("> + ref<E> + lit<")">) |
                        create<ast::Wrapped>(
                            assign<&ast::Wrapped::value>(ref<E>) + lit<"?">)> {
  };
  struct E : infix<Primary, ast::Binary,
                   levels(postfix<ast::Postfix>(as<Step::inc>(lit<"++">)),
                          right(lit<"**">), prefix<ast::Signed>(lit<"-">),
                          left(lit<"*">))> {};
  struct Root : rule<create<ast::Doc>(assign<&ast::Doc::value>(ref<E>)) + eof> {
  };
};

// An operator two gap tests guard: on its operand's line, after a blank. A
// name between stars reads over `*`.
struct Spaced : Base {
  struct STARRED : terminal<lit<"*"> + some(cr<" a-z">) + lit<"*">> {};
  struct Name : rule<create<ast::Name>(
                    assign<&ast::Name::name>(ref<ID> | ref<STARRED>))> {};
  struct Minus : rule<!gap::line + gap::has(lit<" ">) + lit<"-">> {};
  struct E : infix<Name, ast::Binary,
                   levels(prefix<ast::Signed>(lit<"-">), left(ref<Minus>),
                          left(lit<"*">))> {};
  static constexpr auto eos = implied(lit<";">, gap::line | eof);
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<E>) + eos)) +
                     eof> {};
};

// An operator between blanks, whose sign begins an operand too.
struct Between : Base {
  struct SIGN : terminal<lit<"+">> {};
  struct Term
      : rule<create<ast::Signed>(assign<&ast::Unary::op>(ref<SIGN>) +
                                 assign<&ast::Unary::operand>(ref<Term>)) |
             create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  struct E : rule<ref<Term> +
                  option(nest<ast::Binary, &ast::Binary::left>(
                      !gap::none + assign<&ast::Binary::op>(ref<SIGN>) +
                      !gap::none + assign<&ast::Binary::right>(ref<Term>)))> {};
  static constexpr auto eos = implied(lit<";">, gap::line | eof);
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<E>) + eos)) +
                     eof> {};
};

// A type with an argument reads as two comparisons: a statement is a
// declaration first, and brackets hold an expression first.
struct Declared : Base {
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  struct Of : rule<create<ast::Block>(
                  append<&ast::Block::items>(ref<Name>) + lit<"<"> +
                  append<&ast::Block::items>(ref<Name>) + lit<">">)> {};
  struct Declaration
      : rule<create<ast::Block>(append<&ast::Block::items>(ref<Of>) +
                                append<&ast::Block::items>(ref<Name>))> {};
  struct E : infix<Name, ast::Binary, left(lit<"<"> | lit<">">)> {};
  struct Statement : rule<(ref<Declaration> | ref<E> |
                           (lit<"("> + (ref<E> | ref<Declaration>)+lit<")">)) +
                          lit<";">> {};
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<Statement>))) +
                     eof> {};
};

// The operator a name between percent signs reads over stands behind a
// condition on the text.
struct Unassigned : Base {
  struct QUOTED : terminal<lit<"%"> + some(cr<" a-z">) + lit<"%">> {};
  struct Name : rule<create<ast::Name>(
                    assign<&ast::Name::name>(ref<ID> | ref<QUOTED>))> {};
  struct Modulo : rule<!(lit<"%"> + lit<"=">)+lit<"%">> {};
  struct E : infix<Name, ast::Binary, levels(left(ref<Modulo>))> {};
  static constexpr auto eos = implied(lit<";">, gap::line | eof);
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<E>) + eos)) +
                     eof> {};
};

// Operators that conditions guard, alone, behind a gap test, and before a token
// that may be left out. Where one does not begin, its first token goes on with
// the statement.
struct Compound : Base {
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  template <auto Op>
  struct Lone : rule<!(Op + lit<"=">)+Op> {};
  struct Minus
      : rule<!gap::line + !(lit<"-"> + lit<"=">)+many(lit<"!">) + lit<"-">> {};
  struct Word : rule<&kw<"mod"> + ref<ID>> {};
  struct E : infix<Name, ast::Binary,
                   levels(left(ref<Word>), left(ref<Lone<lit<"%">>>),
                          left(ref<Minus>), left(lit<"+">),
                          nonassoc(ref<Lone<lit<"<">>>))> {};
  static constexpr auto eos = implied(lit<";">, gap::line | eof);
  struct Statement
      : rule<create<ast::Binary>(assign<&ast::Binary::left>(ref<E>) +
                                 assign<&ast::Binary::op>((lit<"%"> | lit<"-"> |
                                                           lit<"<">)+lit<"=">) +
                                 assign<&ast::Binary::right>(ref<E>)) |
             create<ast::Block>(append<&ast::Block::items>(ref<E>) +
                                append<&ast::Block::items>(ref<Name>)) |
             create<ast::Signed>(assign<&ast::Unary::op>(lit<"-">) +
                                 assign<&ast::Unary::operand>(ref<E>)) |
             ref<E>> {};
  struct Root : rule<create<ast::Lines>(many(
                         append<&ast::Lines::items>(ref<Statement>) + eos)) +
                     eof> {};
};

// A tagged string reads over the word it starts with: one that goes on with a
// name, or one that does so on the name's line only.
struct Tagged : Base {
  struct STRING : terminal<lit<"'"> + many(cr<" a-z">) + lit<"'">> {};
  struct TAGGED
      : terminal<some(cr<"a-z">) + lit<"'"> + many(cr<" a-z">) + lit<"'">> {};
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(
                    ref<ID> | ref<TAGGED> | ref<STRING>))> {};
  struct Of : rule<!gap::line + kw<"of">> {};
  struct Item : rule<create<ast::Block>(
                    append<&ast::Block::items>(ref<Name>) +
                    option((kw<"in"> | ref<Of>)+append<&ast::Block::items>(
                        ref<Name>)))> {};
  static constexpr auto eos = implied(lit<";">, gap::line | eof);
  struct Root : rule<create<ast::Lines>(
                         many(append<&ast::Lines::items>(ref<Item>) + eos)) +
                     eof> {};
};

// A word may read the text of an operator that only a blank lets begin, and a
// statement may not begin with it there either.
struct Numbered : Base {
  struct ID : terminal<some(cr<"a-z5-9">)> {};
  struct NUM : terminal<some(cr<"a-z">) + some(cr<"0-9">)> {};
  struct Name
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID> | ref<NUM>))> {
  };
  struct Pair : rule<create<ast::Block>(
                    lit<"="> + append<&ast::Block::items>(ref<Name>) +
                    append<&ast::Block::items>(create<ast::Name>(
                        assign<&ast::Name::name>(ref<NUM>))))> {};
  struct In : rule<gap::has(lit<" ">) + lit<"in">> {};
  struct E : infix<Name, ast::Binary, levels(left(ref<In>))> {};
  static constexpr auto eos = implied(lit<";">, gap::line | eof);
  struct Root
      : rule<create<ast::Lines>(
                 many(append<&ast::Lines::items>(ref<E> | ref<Pair>) + eos)) +
             eof> {};
};

inline constexpr auto elvis_text = [] { return std::string_view("?:"); };
inline constexpr auto and_text = [] { return std::string_view("&&"); };
inline constexpr auto or_text = [] { return std::string_view("||"); };

// A newline read as a token ends a statement; elsewhere it is trivia. A
// member or `?:` may open a line and an index may not, so an index on the next
// line starts a statement.
struct Lines : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<R"( \t)">)> {};
  // A line end before a member is a blank.
  struct NEWLINE : terminal<eol + !(many(cr<R"( \t)">) + lit<".">)> {};
  struct NL : terminal<eol> {};
  struct NOTE : terminal<lit<"/*"> + many(cr<"^*">) + lit<"*/">> {};
  static constexpr auto NLs = many(ref<NEWLINE>);
  struct E;
  struct Name
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<Base::ID>))> {};
  struct Atom
      : rule<ref<Name> |
             create<ast::Block>(lit<"["> +
                                many(append<&ast::Block::items>(ref<E>)) +
                                lit<"]">) |
             create<ast::Braced>(lit<"{"> + NLs +
                                 option(some(append<&ast::Block::items>(ref<E>),
                                             some(ref<NEWLINE>)) +
                                        NLs) +
                                 lit<"}">)> {};
  struct Postfix
      : rule<ref<Atom> + many(nest<ast::Binary, &ast::Binary::left>(
                             (assign<&ast::Binary::op>(lit<"[">) +
                              assign<&ast::Binary::right>(ref<E>) + lit<"]">) |
                             (assign<&ast::Binary::op>(lit<".">) +
                              assign<&ast::Binary::right>(ref<Name>))))> {};
  struct Elvis : rule<as<elvis_text>(NLs + lit<"?:">)> {};
  struct Chain : infix<Postfix, ast::Binary, left(ref<Elvis>)> {};
  struct E : infix<Chain, ast::Binary, right(lit<"=">)> {};
  // Two levels of one table whose operators may open a line.
  struct Both : infix<Name, ast::Binary,
                      levels(left(as<and_text>(NLs + lit<"&&">)),
                             left(as<or_text>(NLs + lit<"||">)))> {};
  struct Logic : rule<create<ast::Lines>(
                     NLs + option(some(append<&ast::Lines::items>(ref<Both>),
                                       some(ref<NEWLINE>)) +
                                  NLs))> {};
  // Two levels whose operators a line end begins: inside a bracket, a blank.
  struct Opened : infix<Name, ast::Binary,
                        levels(left(as<and_text>(ref<NEWLINE> + lit<"&&">)),
                               left(as<or_text>(ref<NEWLINE> + lit<"||">)))> {};
  struct Muted
      : rule<create<ast::Lines>(
            (lit<"["> + append<&ast::Lines::items>(ref<Opened>) +
             option(lit<"||"> + append<&ast::Lines::items>(ref<Name>)) +
             lit<"]">) |
            append<&ast::Lines::items>(ref<Opened>))> {};
  struct Entry : rule<create<ast::Binary>(
                     (assign<&ast::Binary::left>(ref<E>) +
                      assign<&ast::Binary::op>(lit<"->">) +
                      assign<&ast::Binary::right>(ref<E>) + NLs) |
                     (assign<&ast::Binary::op>(kw<"else">) + lit<"->"> +
                      assign<&ast::Binary::right>(ref<E>)))> {};
  struct When : rule<create<ast::Block>(
                    kw<"when"> + NLs +
                    many(append<&ast::Block::items>(ref<Entry>)) + kw<"end">)> {
  };
  struct Root
      : rule<create<ast::Lines>(
            NLs + option(some(append<&ast::Lines::items>(ref<When> | ref<E>),
                              some(ref<NEWLINE>)) +
                         NLs))> {};
  // One rule reads the name for every arm, so the readings that completed it
  // share the newline, whichever call of it they made: a bracket on the next
  // line starts a statement of its own.
  struct Head
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<Base::ID>))> {};
  struct Box
      : rule<create<ast::Block>(
            lit<"["> + many(append<&ast::Block::items>(ref<E>)) + lit<"]">)> {};
  struct Minus : rule<create<ast::Binary>(
                     assign<&ast::Binary::left>(ref<Head>) +
                     assign<&ast::Binary::right>(ref<Box>) +
                     assign<&ast::Binary::op>(lit<"-">) + ref<NEWLINE>)> {};
  struct Bare : rule<ref<Head> + ref<NEWLINE>> {};
  struct Plus : rule<create<ast::Binary>(assign<&ast::Binary::left>(ref<Head>) +
                                         assign<&ast::Binary::right>(ref<Box>) +
                                         assign<&ast::Binary::op>(lit<"+">) +
                                         ref<NEWLINE>)> {};
  struct Loose : rule<create<ast::Binary>(
                     assign<&ast::Binary::right>(ref<Box>) +
                     assign<&ast::Binary::op>(lit<"-">) + ref<NEWLINE>)> {};
  struct Heads : rule<create<ast::Lines>(many(append<&ast::Lines::items>(
                     ref<Minus> | ref<Bare> | ref<Plus> | ref<Loose>)))> {};
  // Blocks that only their ends tell apart, nested, under heads that rules of
  // their own read: what a level costs does not grow with the levels over it.
  struct Nested;
  static constexpr auto body = lit<":"> + ref<NEWLINE> + lit<"{"> +
                               some(append<&ast::Block::items>(ref<Nested>)) +
                               lit<"}">;
  struct HeadOf
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<Base::ID>))> {};
  struct Nested : rule<create<ast::Block>(
                      (append<&ast::Block::items>(ref<Head>) + body + lit<"!"> +
                       ref<NEWLINE>) |
                      (append<&ast::Block::items>(ref<HeadOf>) + body +
                       lit<"?"> + ref<NEWLINE>) |
                      (append<&ast::Block::items>(ref<Name>) + ref<NEWLINE>))> {
  };
  struct Blocks : rule<create<ast::Lines>(
                      many(append<&ast::Lines::items>(ref<Nested>)))> {};
  // Line ends of their own, one reading the `b` after it: a comment's line end
  // is neither.
  struct JOINED : terminal<eol + lit<"b">> {};
  struct EOL : terminal<eol> {};
  struct Joined
      : rule<create<ast::Lines>(append<&ast::Lines::items>(ref<Name>) +
                                (ref<JOINED> | (ref<EOL> + lit<".">)) +
                                append<&ast::Lines::items>(ref<Name>))> {};
  // Two arms an empty rule of each opens: the first reads a line end between
  // its names, which a comment's line end stands for.
  struct Ends : rule<create<ast::Block>> {};
  struct Runs : rule<create<ast::Braced>> {};
  static constexpr auto item = [](auto of) {
    return append<&ast::Lines::items>(of);
  };
  struct Told : rule<create<ast::Lines>(
                    (item(ref<Ends>) + item(ref<Name>) + ref<NEWLINE> +
                     item(ref<Name>)) |
                    (item(ref<Runs>) + item(ref<Name>) + item(ref<Name>)))> {};
  // A line end that the next line's operator or `else` takes back: what it
  // closed goes on, but for a comparison, which does not chain.
  struct Compared
      : infix<Name, ast::Binary, levels(nonassoc(lit<"<">), left(lit<"+">))> {};
  struct Branch
      : rule<create<ast::Binary>(
            kw<"if"> + assign<&ast::Binary::left>(ref<Compared>) +
            option(commit(assign<&ast::Binary::op>(lit<";">) + kw<"else">,
                          assign<&ast::Binary::right>(ref<Compared>))))> {};
  struct Ended : rule<create<ast::Lines>(
                     some((item(ref<Compared>) + !lit<"<"> + ref<NEWLINE>) |
                          (item(ref<Branch>) + ref<NEWLINE>)))> {};
  // Two postfix levels a bracket opens, and one alone: inside them a line
  // end is a blank, which a test of the gap does not see.
  struct Indexed
      : infix<Name, ast::Binary,
              levels(postfix<&ast::Unary::operand, &ast::Unary::op>(
                         lit<"["> + ref<Base::ID> + !gap::line + lit<"]">),
                     postfix<&ast::Unary::operand, &ast::Unary::op>(
                         lit<"["> + ref<Base::ID> + lit<"!"> + !gap::line +
                         lit<"]">))> {};
  struct Once : infix<Name, ast::Binary,
                      postfix<&ast::Unary::operand, &ast::Unary::op>(
                          lit<"["> + ref<Base::ID> + !gap::line + lit<"]">)> {};
  struct Indexes
      : rule<create<ast::Lines>(
            NLs + option(some(item(ref<Indexed> | (lit<"once"> + ref<Once>)),
                              some(ref<NEWLINE>)) +
                         NLs))> {};
};

// A label that touches a name goes on with it; elsewhere its text is a comment,
// past which a statement ends as it does without one, in a block too.
struct Labelled : Base {
  struct NOTE : terminal<lit<"#"> + many(cr<R"(^\r\n)">)> {};
  struct LABEL : terminal<lit<"#"> + some(cr<"a-z">)> {};
  struct Mark : rule<gap::none + ref<LABEL>> {};
  struct E : infix<Lines::Name, ast::Binary, levels(left(ref<Mark>))> {};
  static constexpr auto item = append<&ast::Lines::items>(ref<E>);
  static constexpr auto eos = implied(lit<";">, gap::line | eof);
  struct Root : rule<create<ast::Lines>(some(item + eos) + eof)> {};
  struct Block : rule<create<ast::Lines>(
                     lit<":"> + ref<Lines::NEWLINE> + indent +
                     some(item + (ref<Lines::NEWLINE> | eos)) + dedent)> {};
};

// A keyword its operator refuses at the start of a line is read there as any
// other word, which may go on with the statement.
struct Worded : Base {
  struct WORD : terminal<cr<"a-z"> + many(cr<"a-z5">)> {};
  template <class T>
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<T>))> {};
  struct In : rule<!gap::line + kw<"in">> {};
  struct E : infix<Name<ID>, ast::Binary, levels(left(ref<In>))> {};
  static constexpr auto item = [](auto of) {
    return append<&ast::Block::items>(of);
  };
  struct Head : rule<create<ast::Block>(item(ref<E>))> {};
  struct Pair
      : rule<create<ast::Block>(lit<"="> + item(ref<Name<ID>>) +
                                option(gap::none + item(ref<Name<WORD>>)))> {};
  struct Call
      : rule<create<ast::Block>(item(ref<Head>) + item(ref<Name<WORD>>))> {};
  static constexpr auto line = [](auto of) {
    return append<&ast::Lines::items>(of) + implied(lit<";">, gap::line | eof);
  };
  struct Root : rule<create<ast::Lines>(many(line(ref<E>) | line(ref<Pair>) |
                                             line(ref<Call>))) +
                     eof> {};
};

// Operators that open or close an indentation, each at one level.
struct Indented : Base {
  static constexpr auto minus = [] { return std::string_view("-"); };
  static constexpr auto deeper =
      indent + lit<"a"> + ref<Lines::NEWLINE> + dedent;
  static constexpr auto also = indent + lit<"b"> + ref<Lines::NEWLINE> + dedent;
  static constexpr auto outer =
      dedent + lit<"b"> + ref<Lines::NEWLINE> + indent;
  struct Line : rule<ref<Lines::Name> + ref<Lines::NEWLINE>> {};
  struct Once : infix<Line, ast::Binary,
                      postfix<ast::Postfix>(as<Step::inc>(deeper) |
                                            as<Step::dec>(also))> {};
  struct Apart
      : infix<Line, ast::Binary,
              levels(postfix<ast::Postfix>(as<Step::inc>(deeper | lit<"++">)),
                     left(lit<"*">), left(as<minus>(outer)))> {};
  struct Root : rule<create<ast::Doc>(assign<&ast::Doc::value>(
                         (lit<"one:"> + ref<Once>) |
                         (lit<"apart:"> + ref<Lines::NEWLINE> + indent +
                          ref<Apart> + dedent))) +
                     eof> {};
};

// Rules that may read nothing, nested two by two, which only what follows them
// tells apart: one closure walks every way through them.
struct Empties : Base {
  static constexpr auto item = [](auto of) {
    return append<&ast::Block::items>(of);
  };
  struct Empty0 : rule<create<ast::Block>(option(kw<"a">))> {};
#define TUNARY_TWICE(k, j)                                                    \
  struct Empty##k                                                             \
      : rule<create<ast::Block>(item(ref<Empty##j>) + item(ref<Empty##j>))> { \
  };
  TUNARY_TWICE(1, 0)
  TUNARY_TWICE(2, 1)
  TUNARY_TWICE(3, 2)
  TUNARY_TWICE(4, 3)
  TUNARY_TWICE(5, 4)
  TUNARY_TWICE(6, 5)
  TUNARY_TWICE(7, 6)
  TUNARY_TWICE(8, 7)
  TUNARY_TWICE(9, 8)
  TUNARY_TWICE(10, 9)
  TUNARY_TWICE(11, 10)
  TUNARY_TWICE(12, 11)
#undef TUNARY_TWICE
  struct Nest
      : rule<create<ast::Block>(lit<"("> + many(item(ref<Nest>)) + lit<")">)> {
  };
  struct Semi : rule<create<ast::Block>(item(ref<Empty12>) +
                                        option(item(ref<Nest>)) + lit<";">)> {};
  struct Bang : rule<create<ast::Block>(item(ref<Empty12>) +
                                        option(item(ref<Nest>)) + lit<"!">)> {};
  struct Root : rule<ref<Semi> | ref<Bang>> {};
  // Sixteen of them, which the stacks of a caret's closure merge.
  struct Few : rule<create<ast::Block>(item(ref<Empty4>) + lit<";">)> {};
};

struct Suite : Base {
  struct Root
      : rule<(lit<"unary:"> + ref<Table::Root>) |
             (lit<"bodies:"> + ref<Bodies::Root>) |
             (lit<"members:"> + ref<Members::Root>) |
             (lit<"cyclic:"> + ref<Cyclic::Root>) |
             (lit<"signs:"> + ref<Signs::Root>) |
             (lit<"adopted:"> + ref<Adopted::Root>) |
             (lit<"gapped:"> + ref<Gapped::Root>) |
             (lit<"factored:"> + ref<Factored::Root>) |
             (lit<"either:"> + ref<Either::Root>) |
             (lit<"eitherrule:"> + ref<EitherRule::Root>) |
             (lit<"ways:"> + ref<Ways::Root>) |
             (lit<"shifted:"> + ref<Shifted::Root>) |
             (lit<"spaced:"> + ref<Spaced::Root>) |
             (lit<"between:"> + ref<Between::Root>) |
             (lit<"declared:"> + ref<Declared::Root>) |
             (lit<"unassigned:"> + ref<Unassigned::Root>) |
             (lit<"compound:"> + ref<Compound::Root>) |
             (lit<"tagged:"> + ref<Tagged::Root>) |
             (lit<"numbered:"> + ref<Numbered::Root>) |
             (lit<"worded:"> + ref<Worded::Root>) |
             (lit<"labelled:"> +
              skip(ignore<WS>, hide<Labelled::NOTE>, ref<Labelled::Root>)) |
             (lit<"labels"> + skip(ignore<Lines::WS>, hide<Labelled::NOTE>,
                                   ref<Labelled::Block>)) |
             (lit<"lines:"> + skip(ignore<Lines::WS, Lines::NL>,
                                   hide<Lines::NOTE>, ref<Lines::Root> + eof)) |
             (lit<"heads:"> + skip(ignore<Lines::WS, Lines::NL>, hide<>,
                                   ref<Lines::Heads> + eof)) |
             (lit<"logic:"> + skip(ignore<Lines::WS, Lines::NL>,
                                   hide<Lines::NOTE>,
                                   ref<Lines::Logic> + eof)) |
             (lit<"muted:"> + skip(ignore<Lines::WS, Lines::NL>, hide<>,
                                   ref<Lines::Muted> + eof)) |
             (lit<"empties:"> + ref<Empties::Root> + eof) |
             (lit<"few:"> + ref<Empties::Few> + eof) |
             (lit<"blocks:"> + skip(ignore<Lines::WS, Lines::NL>, hide<>,
                                    ref<Lines::Blocks> + eof)) |
             (lit<"glued:"> + skip(ignore<Lines::WS, Lines::NL>,
                                   hide<Lines::NOTE>,
                                   ref<Lines::Joined> + eof)) |
             (lit<"told:"> + skip(ignore<Lines::WS, Lines::NL>,
                                  hide<Lines::NOTE>, ref<Lines::Told> + eof)) |
             (lit<"ended:"> + skip(ignore<Lines::WS, Lines::NL>, hide<>,
                                   ref<Lines::Ended> + eof)) |
             (lit<"indexed:"> + skip(ignore<Lines::WS, Lines::NL>, hide<>,
                                     ref<Lines::Indexes> + eof)) |
             (lit<"indented:"> +
              skip(ignore<Lines::WS>, hide<>, ref<Indented::Root>))> {};
  using entry = Root;
  using hidden = Lines::NOTE;
  using indent_newline = Lines::NEWLINE;
  static constexpr auto indent_newline_in = ref<Lines::NOTE>;
  static constexpr auto indent_open = lit<"[">;
  static constexpr auto indent_block = lit<"{">;
  static constexpr auto indent_close = lit<"]"> | lit<"}">;
};

// The member table alone, for a fuzz lane: its language is part of the
// suite's, so the suite's parsers read what it writes.
struct Fuzzed : Base {
  struct Root : rule<lit<"members:"> + ref<Members::Root>> {};
  using entry = Root;
};

}  // namespace tunary
