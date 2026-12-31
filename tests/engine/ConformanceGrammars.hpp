#pragma once

// The conformance cases of the grammar reference, one grammar each. Letters
// are distinct tokens, blanks are skipped and the whole input is read.

#include "ConditionContractGrammar.hpp"
#include "cursiv/grammar/Conversion.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
namespace tconformance {

namespace ast {
struct Doc : cursiv::Extends<cursiv::AstNode> {};
struct Arms : cursiv::Extends<cursiv::AstNode> {
  string_view low;
  string_view name;
};
struct Pick : cursiv::Extends<cursiv::AstNode> {
  string_view literal;
  string_view keyword;
};
struct First : cursiv::Extends<cursiv::AstNode> {};
struct Second : cursiv::Extends<cursiv::AstNode> {};
struct Won : cursiv::Extends<cursiv::AstNode> {
  string_view token;
  string_view name;
};
struct Wons : cursiv::Extends<cursiv::AstNode> {
  vector<Won*> all;
};
struct Tally : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> turns;
  boolean tail = false;
};
struct Kept : cursiv::Extends<cursiv::AstNode> {
  string_view value = "kept";
};
struct List : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> items;
};
struct A : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> letters;
};
struct B : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> letters;
};
struct C : cursiv::Extends<cursiv::AstNode> {
  string_view letter;
};
struct S : cursiv::Extends<cursiv::AstNode> {
  A* a = nullptr;
  B* b = nullptr;
  C* c = nullptr;
};
struct Leaf : cursiv::Extends<cursiv::AstNode> {
  string_view text;
};
struct Stated : cursiv::Extends<cursiv::AstNode> {
  string_view name;
  vector<Stated*> body;
};
struct Expression : cursiv::Extends<cursiv::AstNode> {};
struct Name : cursiv::Extends<Expression> {
  string_view name;
};
struct OtherName : cursiv::Extends<Name> {};
struct Binary : cursiv::Extends<Expression> {
  Expression* left = nullptr;
  string_view op;
  Expression* right = nullptr;
};
struct Call : cursiv::Extends<Expression> {
  Expression* callee = nullptr;
  Expression* argument = nullptr;
};
struct Program : cursiv::Extends<cursiv::AstNode> {
  vector<Expression*> statements;
};
struct Turn : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> letters;
};
struct Turns : cursiv::Extends<cursiv::AstNode> {
  vector<Turn*> turns;
};
struct Clause : cursiv::Extends<cursiv::AstNode> {
  string_view conjunction;
  string_view modifier;
  string_view field;
  string_view op;
  string_view value;
};
struct Query : cursiv::Extends<cursiv::AstNode> {
  vector<Clause*> clauses;
};
struct Level : cursiv::Extends<cursiv::AstNode> {
  First* first = nullptr;
  Second* second = nullptr;
  Level* next = nullptr;
};
struct OtherLevel : cursiv::Extends<Level> {};
}  // namespace ast

struct Keyword : cursiv::GrammarSpec {
  struct Root : rule<create<ast::Doc>(kw<"if">)> {};
};

struct Arms : cursiv::GrammarSpec {
  struct LOW : terminal<some(cr<"a-z">)> {};
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct Root : rule<create<ast::Arms>(
                    (assign<&ast::Arms::low>(ref<LOW>) + lit<";">) |
                    (assign<&ast::Arms::name>(ref<NAME>) + lit<":">))> {};
};

struct CaretGuards : cursiv::GrammarSpec {
  struct Plain : terminal<lit<"x"> + !lit<"!">> {};
  struct BeforeBang : terminal<lit<"x"> + &lit<"!">> {};
  struct Label : terminal<some(cr<"a-z">) + &lit<":">> {};
  struct Number : terminal<some(d)> {};
  struct Stem : terminal<lit<"p"> | lit<"p!a">> {};
  struct Tail : terminal<lit<"!"> + cr<"ab"> + lit<"+">> {};
  struct Root : rule<create<ast::Won>(
                    (ref<Stem> + option(assign<&ast::Won::name>(ref<Tail>))) |
                    (ref<Plain> + (lit<";"> | lit<"!">)) |
                    (ref<BeforeBang> + lit<"!!">) |
                    (lit<"@"> +
                     ((assign<&ast::Won::name>(ref<Label>) + lit<":">) |
                      (assign<&ast::Won::token>(ref<Number>) + lit<";">))))> {};
};

// The tie of `Arms` where one terminal is read behind a condition the lexer
// checks apart from its other terminals: a field is never a number. A word
// stands where no field prefix can complete.
struct Fields : cursiv::GrammarSpec {
  static constexpr auto Char = w | lit<"*">;
  struct FIELD : terminal<!(some(d) + !Char) + some(Char)> {};
  struct WORD : terminal<some(Char)> {};
  struct Clause
      : rule<create<ast::Clause>(
            option(assign<&ast::Clause::conjunction>(kw<"AND"> | kw<"OR">)) +
            option(assign<&ast::Clause::modifier>(lit<"+"> | lit<"-">)) +
            ((assign<&ast::Clause::field>(ref<FIELD>) +
              assign<&ast::Clause::op>(lit<"<">) +
              assign<&ast::Clause::value>(ref<WORD>)) |
             (option(assign<&ast::Clause::field>(ref<FIELD>) +
                     assign<&ast::Clause::op>(lit<":">)) +
              assign<&ast::Clause::value>(ref<WORD>))))> {};
  struct Root : rule<create<ast::Query>(
                    many(append<&ast::Query::clauses>(ref<Clause>)))> {};
};

struct KeywordTie : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct LIT_IF : terminal<lit<"if">> {};
  struct KW_IF : terminal<kw<"if"> | kw<"while">> {};
  struct Root : rule<create<ast::Pick>(
                    (assign<&ast::Pick::literal>(ref<LIT_IF>) + lit<"(">) |
                    (assign<&ast::Pick::keyword>(ref<KW_IF>) + lit<"(">))> {};
  using entry = Root;
  using ignored = WS;
};

struct KeywordTieBoundary : cursiv::GrammarSpec {
  struct LIT_IF : terminal<lit<"if">> {};
  struct KW_IF : terminal<kw<"if"> | kw<"while">> {};
  struct Root : rule<create<ast::Pick>(
                    (assign<&ast::Pick::literal>(ref<LIT_IF>) + lit<"x">) |
                    (assign<&ast::Pick::keyword>(ref<KW_IF>) + lit<"x">))> {};
};

struct FirstArm : cursiv::GrammarSpec {
  struct Root : rule<create<ast::First>(lit<"if"> + kw<"then">) |
                     create<ast::Second>(kw<"if"> + lit<"then">)> {};
};

// The cases the election leaves to the grammar's order, each behind a digit:
// keywords against names, a repetition before an option, a conversion that
// refuses the elected reading, and a token read again behind a condition.
inline constexpr auto refuseText = [](std::string_view) {
  return cursiv::ConversionResult<std::string_view>::err("refused");
};
inline constexpr auto keepText = [](std::string_view text) {
  return cursiv::ConversionResult<std::string_view>::ok(text);
};

struct Elected : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct HEX : terminal<some(cr<"a-f">)> {};
  struct COND : terminal<kw<"if"> + &lit<"(">> {};
  struct BadLit : terminal<as<refuseText>(lit<"if">)> {};
  struct GoodKw : terminal<as<keepText>(kw<"if">)> {};
  struct Joined : rule<ref<NAME>> {};
  struct Short : rule<ref<NAME>> {};
  struct Long : rule<ref<NAME>> {};
  struct Root
      : rule<(lit<"1"> + (create<ast::First>(kw<"if"> + lit<";">) |
                          create<ast::Second>(lit<"if"> + lit<":">))) |
             (lit<"2"> + create<ast::Won>(assign<&ast::Won::name>(ref<NAME>) |
                                          assign<&ast::Won::token>(kw<"if">))) |
             (lit<"3"> +
              create<ast::Won>(
                  (assign<&ast::Won::name>(ref<NAME>) + lit<"(">) |
                  (assign<&ast::Won::token>(ref<COND>) + lit<"(">))) |
             (lit<"4"> +
              create<ast::Tally>(many(append<&ast::Tally::turns>(lit<"if">)) +
                                 option(flag<&ast::Tally::tail>(kw<"if">)))) |
             (lit<"5"> + create<ast::Kept>(assign<&ast::Kept::value>(
                             ref<BadLit> | ref<GoodKw>))) |
             (lit<"6"> +
              (create<ast::First>(kw<"left"> + lit<"1"> + lit<"2"> + lit<"3"> +
                                  ref<NAME> + lit<"?">) |
               create<ast::Second>(kw<"right"> + lit<"1"> + lit<":"> +
                                   lit<"2"> + lit<"3"> + ref<NAME> + lit<"!">) |
               create<ast::First>(kw<"stop">))) |
             (lit<"7"> +
              create<ast::Won>((&kw<"if"> + assign<&ast::Won::name>(ref<NAME>) +
                                many(lit<".">) + lit<"?">) |
                               (assign<&ast::Won::token>(kw<"if">) +
                                many(lit<".">) + lit<"!">))) |
             (lit<"8"> +
              create<ast::Won>((assign<&ast::Won::name>(ref<Joined>) +
                                ((gap::none + lit<"++"> + lit<"?">) |
                                 (lit<"+"> + lit<"+"> + lit<"("> + lit<":"> +
                                  many(lit<".">) + lit<"!">))) |
                               (assign<&ast::Won::token>(ref<Short>) +
                                lit<"++"> + lit<"("> + lit<";">) |
                               (assign<&ast::Won::token>(ref<Long>) +
                                lit<"++"> + lit<"("> + lit<":"> +
                                many(lit<".">) + lit<"?">))) |
             (lit<"9"> + create<ast::Won>(
                             (assign<&ast::Won::name>(ref<Joined>) + lit<"+"> +
                              ((!gap::none + ref<HEX>) |
                               (&lit<"#"> + option(lit<"#">) + ref<NAME>)) +
                              many(lit<".">) + lit<"?">) |
                             (assign<&ast::Won::token>(ref<Short>) + lit<"+"> +
                              ref<NAME> + many(lit<".">) + lit<"!">)))> {};
};

struct LiteralsRank : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct LITS : terminal<lit<"if"> | lit<"while">> {};
  struct Root : rule<create<ast::Won>(assign<&ast::Won::name>(ref<NAME>) |
                                      assign<&ast::Won::token>(ref<LITS>))> {};
};

struct LiteralsRankRefuses : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct LITS : terminal<lit<"if"> | lit<"while">> {};
  struct Root
      : rule<create<ast::Won>((assign<&ast::Won::token>(ref<LITS>) + lit<";">) |
                              (assign<&ast::Won::name>(ref<NAME>) + &eof))> {};
};

struct MixedRank : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct LIT_IF : terminal<lit<"if">> {};
  struct MIX : terminal<ref<NAME> | kw<"if">> {};
  struct OPEN : terminal<lit<"{"> | cr<"A-Z">> {};
  struct Root : rule<create<ast::Pick>(
                    (assign<&ast::Pick::literal>(ref<LIT_IF>) + lit<"(">) |
                    (assign<&ast::Pick::keyword>(ref<MIX>) + lit<"(">) |
                    (lit<":"> + ref<OPEN>))> {};
};

// The literal keeps its rank through a test before a call of its terminal,
// a test after it, and a test that waits for what follows.
struct MixedRefused : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct MIX : terminal<(lit<"if"> | ref<NAME>)+!cr<"0-9">> {};
  struct LEADING : terminal<&lit<"i"> + ref<MIX>> {};
  struct TRAILING : terminal<ref<MIX> + &lit<";">> {};
  struct WAITING : terminal<(lit<"if"> | ref<NAME>)+&lit<";">> {};
  template <class Token>
  static constexpr auto pick = (assign<&ast::Won::name>(ref<NAME>) |
                                assign<&ast::Won::token>(ref<Token>)) +
                               lit<";">;
  struct Root : rule<create<ast::Won>(pick<MIX> | (lit<"<"> + pick<LEADING>) |
                                      (lit<">"> + pick<TRAILING>) |
                                      (lit<"="> + pick<WAITING>))> {};
};

struct ConditionedRank : cursiv::GrammarSpec {
  struct LIT_IF : terminal<lit<"if">> {};
  struct SEMI : terminal<lit<"if"> | (kw<"if"> + &lit<";">)> {};
  struct Root
      : rule<create<ast::Pick>(
            (assign<&ast::Pick::literal>(ref<LIT_IF>) + (lit<";"> | lit<":">)) |
            (assign<&ast::Pick::keyword>(ref<SEMI>) + (lit<";"> | lit<":">)))> {
  };
};

struct ConditionedRankSwapped : ConditionedRank {
  struct Root
      : rule<create<ast::Pick>(
            (assign<&ast::Pick::keyword>(ref<SEMI>) + (lit<";"> | lit<":">)) |
            (assign<&ast::Pick::literal>(ref<LIT_IF>) +
             (lit<";"> | lit<":">)))> {};
};

struct LiteralConditionRank : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct COND : terminal<lit<"if"> + &lit<";">> {};
  struct Root : rule<create<ast::Won>(
                    (assign<&ast::Won::name>(ref<NAME>) + lit<";">) |
                    (assign<&ast::Won::token>(ref<COND>) + lit<";">))> {};
};

// A literal followed by the end of input ranks as a literal, as with `&eof`.
struct EndRank : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct END : terminal<lit<"if"> + eof> {};
  struct Root : rule<create<ast::Won>(assign<&ast::Won::name>(ref<NAME>) |
                                      assign<&ast::Won::token>(ref<END>))> {};
};

struct PatternsTie : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct TWO : terminal<lit<"i"> + lit<"f">> {};
  struct Root : rule<create<ast::Won>(assign<&ast::Won::token>(ref<TWO>) |
                                      assign<&ast::Won::name>(ref<NAME>))> {};
};

struct PatternsTieSwapped : PatternsTie {
  struct Root : rule<create<ast::Won>(assign<&ast::Won::name>(ref<NAME>) |
                                      assign<&ast::Won::token>(ref<TWO>))> {};
};

struct KeywordTrivia : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<kw<"if">> {};
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct Root : rule<create<ast::Won>(assign<&ast::Won::name>(ref<NAME>))> {};
};

// Statements whose marks, a node of their own, may be left out.
struct Marked : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<through(lit<"/*">, lit<"*/">)> {};
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct Marks : rule<create<ast::Stated>(many(lit<"@">))> {};
  struct Set : rule<create<ast::Stated>(append<&ast::Stated::body>(ref<Marks>) +
                                        kw<"set"> +
                                        assign<&ast::Stated::name>(ref<NAME>) +
                                        lit<"="> + ref<NAME> + lit<";">)> {};
  struct Root
      : rule<create<ast::Stated>(many(append<&ast::Stated::body>(ref<Set>)))> {
  };
};

struct LiteralTrivia : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<lit<"if">> {};
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct Root : rule<create<ast::Won>(assign<&ast::Won::name>(ref<NAME>))> {};
};

struct ConditionedTrivia : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<kw<"if"> + &lit<";">> {};
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct Root
      : rule<create<ast::Won>(assign<&ast::Won::name>(ref<NAME>) + lit<";">)> {
  };
};

struct GuardedLiteral : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<kw<"if">> {};
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct LIT : terminal<lit<"if", !lit<"(">>> {};
  struct Root : rule<create<ast::Won>(
                    (assign<&ast::Won::token>(ref<LIT>) + lit<";">) |
                    (assign<&ast::Won::name>(ref<NAME>) + lit<"(">))> {};
};

// The `/` read where the end of input fails the guard of the other keeps its
// priority over trivia that begins with it.
struct FallbackKeyword : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct COMMENT : terminal<through(lit<"/*">, lit<"*/">)> {};
  struct Root : rule<create<ast::Doc>(
                    lit<"x"> + (lit<"/", eof> | (kw<"/"> + lit<"**/">)))> {};
};

struct LiteralBesideGuard : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct MIX : terminal<lit<"if"> | some(!lit<"//"> + cr<"a-z">)> {};
  struct Root : rule<create<ast::Won>(assign<&ast::Won::name>(ref<NAME>) |
                                      assign<&ast::Won::token>(ref<MIX>))> {};
};

struct MergedLookahead : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct TEXT : terminal<some(cr<"a-z.">)> {};
  struct Path : rule<ref<ID> + many(lit<"."> + ref<ID>)> {};
  struct Val;
  struct Array : rule<lit<"["> + many(ref<Val>) + lit<"]">> {};
  struct Val : rule<ref<Array> | (lit<"@"> + ref<Path>) | ref<TEXT>> {};
  struct Key : rule<ref<Path> + option(lit<":"> + ref<Val>)> {};
  struct Root : rule<create<ast::Doc>(many(ref<Key>))> {};
};

struct MixedLeading : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct MIX : terminal<!lit<"_"> + (lit<"if"> | ref<NAME>)> {};
  struct Root : rule<create<ast::Won>(
                    (assign<&ast::Won::name>(ref<NAME>) + lit<";">) |
                    (assign<&ast::Won::token>(ref<MIX>) + lit<";">))> {};
};

struct ExpectedKeyword : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct REMARK
      : terminal<ikw<"REM"> + some(cr<R"( \t)">) + many(cr<R"(^\r\n)">)> {};
  struct NAME : terminal<!ikw<"REM"> + some(cr<"a-zA-Z">)> {};
  // Named terminals a keyword reads: a choice of keywords, one a test
  // follows, and a keyword beside another literal.
  struct CHOSEN : terminal<ikw<"REM"> | ikw<"END">> {};
  struct TESTED : terminal<ikw<"REM"> + &lit<" ;">> {};
  struct MIXED : terminal<ikw<"REM"> | lit<"?">> {};
  struct Root : rule<create<ast::Won>(
                    (assign<&ast::Won::token>(ikw<"REM">) |
                     (lit<"1"> + assign<&ast::Won::token>(ref<CHOSEN>)) |
                     (lit<"2"> + assign<&ast::Won::token>(ref<TESTED>)) |
                     (lit<"3"> + assign<&ast::Won::token>(ref<MIXED>))) +
                    lit<";"> + assign<&ast::Won::name>(ref<NAME>))> {};
};

// The same beyond ASCII: `ÿ` and `Ÿ` start on different bytes, so the
// keyword reads a choice of cases, and is still the keyword where expected.
// `NAME` refuses it in any case.
struct FoldedKeyword : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct REMARK
      : terminal<ikw<"haÿ"> + some(cr<R"( \t)">) + many(cr<R"(^\r\n)">)> {};
  struct NAME : terminal<!ikw<"haÿ"> + cr<"a-zA-Z"> + many(cr<"a-zA-ZÿŸ">)> {};
  struct Root
      : rule<create<ast::Won>(assign<&ast::Won::token>(ikw<"haÿ">) + lit<";"> +
                              assign<&ast::Won::name>(ref<NAME>))> {};
};

struct Separated : cursiv::GrammarSpec {
  struct Root : rule<create<ast::List>(
                    many(append<&ast::List::items>(lit<"a">), lit<",">))> {};
};

struct Trailing : cursiv::GrammarSpec {
  struct Root : rule<create<ast::List>(many(append<&ast::List::items>(lit<"a">),
                                            lit<",">, trailing))> {};
};

struct Leading : cursiv::GrammarSpec {
  struct Root : rule<create<ast::List>(many(append<&ast::List::items>(lit<"a">),
                                            lit<",">, leading))> {};
};

struct BothEnds : cursiv::GrammarSpec {
  struct Root : rule<create<ast::List>(many(append<&ast::List::items>(lit<"a">),
                                            lit<",">, leading, trailing))> {};
};

struct Factoring : cursiv::GrammarSpec {
  struct A : rule<create<ast::A>((append<&ast::A::letters>(lit<"x">) +
                                  append<&ast::A::letters>(lit<"y">)) |
                                 append<&ast::A::letters>(lit<"x">))> {};
  struct B : rule<create<ast::B>(append<&ast::B::letters>(lit<"y">) +
                                 append<&ast::B::letters>(lit<"z">))> {};
  struct C : rule<create<ast::C>(assign<&ast::C::letter>(lit<"z">))> {};
};

struct Grouped : Factoring {
  struct Root : rule<create<ast::S>(assign<&ast::S::a>(ref<A>) +
                                    (assign<&ast::S::b>(ref<B>) |
                                     assign<&ast::S::c>(ref<C>)))> {};
};

struct Repeated : Factoring {
  struct Root
      : rule<create<ast::S>(
            (assign<&ast::S::a>(ref<A>) + assign<&ast::S::b>(ref<B>)) |
            (assign<&ast::S::a>(ref<A>) + assign<&ast::S::c>(ref<C>)))> {};
};

// Two options that read one text, either of which may be left out.
struct Options : Factoring {
  struct X : rule<create<ast::A>(append<&ast::A::letters>(lit<"x">))> {};
  struct Y : rule<create<ast::B>(append<&ast::B::letters>(lit<"x">))> {};
  static constexpr auto a = option(assign<&ast::S::a>(ref<X>));
  static constexpr auto b = option(assign<&ast::S::b>(ref<Y>));
  struct Root : rule<create<ast::S>(a + b)> {};
  struct Swapped : rule<create<ast::S>(b + a)> {};
};

// A `?` a nested type and the outer option can both read.
struct Nested : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  struct Type
      : rule<create<ast::Binary>(lit<"("> + lit<")"> +
                                 assign<&ast::Binary::op>(lit<"->">) +
                                 assign<&ast::Binary::right>(ref<Type>)) |
             create<ast::Binary>(assign<&ast::Binary::left>(ref<Name>) +
                                 assign<&ast::Binary::op>(lit<"?">)) |
             ref<Name>> {};
  struct Receiver
      : rule<ref<Type> + option(nest<ast::Binary, &ast::Binary::left>(
                             assign<&ast::Binary::op>(lit<"?">)))> {};
  struct Root : rule<create<ast::Call>(
                    assign<&ast::Call::callee>(ref<Receiver>) + lit<"."> +
                    assign<&ast::Call::argument>(ref<Name>))> {};
  // The same over a prefix that is a left recursion of its own.
  struct Loop : rule<create<ast::Binary>(assign<&ast::Binary::left>(ref<Loop>) +
                                         assign<&ast::Binary::op>(lit<"?">)) |
                     ref<Name>> {};
  struct Looped : rule<ref<Loop> +
                       option(nest<ast::Call, &ast::Call::callee>(lit<"?">))> {
  };
  struct LoopRoot : rule<create<ast::Call>(
                        assign<&ast::Call::callee>(ref<Looped>) + lit<"."> +
                        assign<&ast::Call::argument>(ref<Name>))> {};
  // The same over a prefix of several symbols, on the fold of an outer option.
  struct Merged
      : rule<create<ast::Binary>(
            assign<&ast::Binary::left>(ref<Name>) +
            option(assign<&ast::Binary::op>(lit<":">) +
                   assign<&ast::Binary::right>(ref<Type>) +
                   option(nest<ast::Call, &ast::Call::callee>(lit<"?">))))> {};
  // The same where a choice holds the nest.
  struct Chosen
      : rule<ref<Type> + (nest<ast::Binary, &ast::Binary::left>(
                              assign<&ast::Binary::op>(lit<"?">) + lit<".">) |
                          lit<".">)> {};
  struct ChosenRoot
      : rule<create<ast::Call>(assign<&ast::Call::callee>(ref<Chosen>) +
                               assign<&ast::Call::argument>(ref<Name>))> {};
  // Choices over that prefix, some alternatives nesting: the first written
  // alternative that reads the text is chosen, and an option is present.
  struct Ordered
      : rule<ref<Name> +
             ((lit<"?"> + lit<".">) |
              nest<ast::Binary, &ast::Binary::left>(
                  assign<&ast::Binary::op>(lit<"?">) + lit<".">) |
              nest<ast::Call, &ast::Call::callee>(lit<"?"> + lit<".">))> {};
  struct Inner
      : rule<ref<Name> +
             (nest<ast::Binary, &ast::Binary::left>(
                  assign<&ast::Binary::op>(lit<"?">) + (lit<"!"> | lit<".">)) |
              nest<ast::Call, &ast::Call::callee>(lit<"?"> +
                                                  (lit<"."> | lit<"!">)))> {};
  struct Optional
      : rule<ref<Name> +
             ((option(nest<ast::Call, &ast::Call::callee>(lit<"?">)) +
               lit<".">) |
              (nest<ast::Binary, &ast::Binary::left>(
                   assign<&ast::Binary::op>(lit<"?">)) +
               lit<".">))> {};
  struct InOption
      : rule<ref<Name> +
             option((lit<"?"> + lit<".">) |
                    nest<ast::Binary, &ast::Binary::left>(
                        assign<&ast::Binary::op>(lit<"?">) + lit<".">))> {};
  struct Grouped
      : rule<ref<Name> +
             (unordered(lit<".">,
                        nest<ast::Call, &ast::Call::callee>(lit<"?">)) |
              unordered(nest<ast::Binary, &ast::Binary::left>(
                            assign<&ast::Binary::op>(lit<"?">)),
                        lit<".">))> {};
  struct Counted
      : rule<ref<Name> +
             (repeat<0, 2>(nest<ast::Binary, &ast::Binary::left>(
                  assign<&ast::Binary::op>(lit<"?">))) |
              nest<ast::Call, &ast::Call::callee>(lit<"?"> + lit<"?">))> {};
  struct Present
      : rule<ref<Name> +
             option(nest<ast::Call, &ast::Call::callee>(lit<"!">) |
                    nest<ast::Call, &ast::Call::callee>(lit<"#">) | lit<"?">) +
             option(nest<ast::Binary, &ast::Binary::left>(
                 assign<&ast::Binary::op>(lit<"?">)))> {};
  template <class Choice>
  struct Ended : rule<create<ast::Call>(
                     assign<&ast::Call::argument>(ref<Choice>) + lit<";">)> {};
  // A scope around such an option leaves the gap before it to the caller.
  struct Opened
      : rule<ref<Name> + lit<":"> +
             tight(option(nest<ast::Call, &ast::Call::callee>(lit<"?">)))> {};
  // What follows a nest in a scope reads the scope's trivia.
  struct Scoped
      : rule<ref<Name> + lit<":"> +
             tight((some(nest<ast::Call, &ast::Call::callee>(lit<"?">)) |
                    lit<".">)+lit<"!">)> {};
  // What follows the scope reads the caller's, whatever the scope read last.
  struct Closed
      : rule<ref<Name> + lit<":"> +
             tight(some(nest<ast::Call, &ast::Call::callee>(lit<"?">)) +
                   option(lit<".">)) +
             lit<"!">> {};
  // A condition at the head of a scope leaves the gap after it to the caller.
  struct Unless
      : rule<ref<Name> + lit<":"> +
             tight(!lit<"."> + nest<ast::Call, &ast::Call::callee>(lit<"?">))> {
  };
  struct UnlessOption
      : rule<ref<Name> + lit<":"> +
             tight(!lit<"."> +
                   option(nest<ast::Call, &ast::Call::callee>(lit<"?">)))> {};
  // An option that nests within a turn of a left recursion, whose fold holds
  // it.
  struct Primary;
  struct Postfix
      : rule<ref<Primary> +
             many(nest<ast::Binary, &ast::Binary::left>(
                      assign<&ast::Binary::op>(lit<".">) +
                      assign<&ast::Binary::right>(ref<Name>)) +
                  option(nest<ast::Call, &ast::Call::callee>(lit<"!">)))> {};
  struct Primary
      : rule<create<ast::Call>(
                 lit<"@"> + assign<&ast::Call::callee>(ref<Name>) +
                 option(assign<&ast::Call::argument>(ref<Postfix>))) |
             ref<Name>> {};
  using entry = Root;
  using ignored = WS;
};

struct Turn : cursiv::GrammarSpec {
  struct Item : rule<create<ast::Turn>((append<&ast::Turn::letters>(lit<"a">) +
                                        append<&ast::Turn::letters>(lit<"a">)) |
                                       append<&ast::Turn::letters>(lit<"a">))> {
  };
  struct Root
      : rule<create<ast::Turns>(many(append<&ast::Turns::turns>(ref<Item>)))> {
  };
  // The same list beside an option: both may read nothing.
  struct Beside
      : rule<create<ast::Turns>(
            (option(lit<"z">) | many(append<&ast::Turns::turns>(ref<Item>))) +
            lit<";">)> {};
};

struct TurnShortFirst : Turn {
  struct Item
      : rule<create<ast::Turn>(append<&ast::Turn::letters>(lit<"a">) |
                               (append<&ast::Turn::letters>(lit<"a">) +
                                append<&ast::Turn::letters>(lit<"a">)))> {};
  struct Root
      : rule<create<ast::Turns>(many(append<&ast::Turns::turns>(ref<Item>)))> {
  };
};

// Three words in one choice, the last of them the most used.
struct WordChoice : cursiv::GrammarSpec {
  static constexpr auto often = kw<"often">;
  struct Root : rule<create<ast::Doc>(
                    lit<"("> + (kw<"rare"> | kw<"seldom"> | often) + lit<")"> +
                    many(lit<"+"> + often + lit<"-"> + often))> {};
};

struct Tight : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Root : rule<create<ast::Doc>(tight(lit<"["> + ref<ID> + lit<"]">))> {};
};

struct Adjacent : cursiv::GrammarSpec {
  struct Root : rule<create<ast::Doc>(lit<">"> + gap::none + lit<">">)> {};
};

// A call is attached to its name, and `ARGS` spells `()` too; both names read
// one word. Where a blank parts the name from `()`, the gap refuses the call,
// and its `()` takes no part in the reading of the arguments.
struct AttachedCall : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct NAME : terminal<some(cr<"a-z0-9">)> {};
  struct ARGS : terminal<lit<"("> + many(cr<"^;">)> {};
  struct Root
      : rule<create<ast::Won>(
            ((ref<NAME> + gap::none + assign<&ast::Won::token>(lit<"()">)) |
             (ref<ID> + assign<&ast::Won::name>(ref<ARGS>))) +
            lit<";">)> {};
};

// The call and the arguments read the same name: one state holds both after
// it, and the refused `()` still reserves nothing from `ARGS`.
struct AttachedCallShared : AttachedCall {
  struct Root
      : rule<create<ast::Won>(
            ((ref<ID> + gap::none + assign<&ast::Won::token>(lit<"()">)) |
             (ref<ID> + assign<&ast::Won::name>(ref<ARGS>))) +
            lit<";">)> {};
};

// The same name read by a rule: the token after it is read before the rule
// closes, and read again where the gap refuses the call.
struct AttachedCallCalled : AttachedCall {
  struct Callee : rule<some(ref<ID>)> {};
  struct Root
      : rule<create<ast::Won>(
            ((ref<Callee> + gap::none + assign<&ast::Won::token>(lit<"()">)) |
             (ref<Callee> + assign<&ast::Won::name>(ref<ARGS>))) +
            lit<";">)> {};
};

struct Closers : cursiv::GrammarSpec {
  struct TAG : terminal<through(lit<"<">, lit<">">) + lit<"x">> {};
  struct Root : rule<create<ast::Doc>(ref<TAG>)> {};
};

struct Equals {};

struct LongString : cursiv::GrammarSpec {
  struct LONG_STRING
      : terminal<through(lit<"["> + mark<Equals>(many(lit<"=">)) + lit<"[">,
                         lit<"]"> + same<Equals> + lit<"]">)> {};
  struct Root : rule<create<ast::Doc>(ref<LONG_STRING>)> {};
};

struct Split : cursiv::GrammarSpec {
  struct EmptyLine : rule<create<ast::Stated>(gap::line)> {};
  struct Line : rule<create<ast::Stated>(
                    lit<"a"> + append<&ast::Stated::body>(ref<EmptyLine>) +
                    many(lit<"b">) + gap::line + lit<"b">)> {};
  struct Root
      : rule<create<ast::Doc>((lit<"a"> + lit<"b">) | (lit<"ab"> + lit<"c">))> {
  };
};

// `#(` opens an operand, which a caller reads after a whole expression, and
// reads over the `#` a call goes on with: the call takes `#` where the caller
// in hand reads no operand after it.
struct CallerLonger : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Expression;
  struct Primary : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>)) |
                        (lit<"#("> + ref<Expression> + lit<")">)> {};
  struct Expression
      : rule<ref<Primary> +
             many(nest<&ast::Call::callee>(
                 option(lit<"#">) + lit<"("> +
                 assign<&ast::Call::argument>(ref<Expression>) + lit<")">))> {};
  struct Root : rule<create<ast::Program>(
                    option(lit<"?"> +
                           append<&ast::Program::statements>(ref<Expression>)) +
                    append<&ast::Program::statements>(ref<Expression>))> {};
};

struct CallerMany : cursiv::GrammarSpec {
  struct Inner : rule<many(lit<"x"> + lit<"a">)> {};
  struct Root : rule<create<ast::Doc>(ref<Inner> +
                                      option(lit<"x"> + lit<"ab"> + lit<"y">) +
                                      option(lit<"b">)) +
                     eof> {};
};

struct UpToTwo : cursiv::GrammarSpec {
  struct Root : rule<create<ast::Doc>(repeat<0, 2>(lit<"x"> + lit<"a">) +
                                      option(lit<"x"> + lit<"ab"> + lit<"y">) +
                                      option(lit<"b">)) +
                     eof> {};
};

// Two parses read `ab` apart: one as `a` then `b`, the other as one token.
struct TwoTokens : cursiv::GrammarSpec {
  struct X : rule<create<ast::First>(lit<"x">)> {};
  struct Y : rule<create<ast::Second>(lit<"x">)> {};
  struct Root : rule<(ref<X> + lit<"q"> + lit<"a"> + lit<"b">) |
                     (ref<Y> + lit<"q"> + lit<"ab">)> {};
};

struct TwoTokensSwapped : TwoTokens {
  struct Root : rule<(ref<Y> + lit<"q"> + lit<"ab">) |
                     (ref<X> + lit<"q"> + lit<"a"> + lit<"b">)> {};
};

// Two parses read `if` apart: the first written as a name, the other as the
// keyword.
struct KeywordOrName : TwoTokens {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Root
      : rule<(ref<Y> + lit<"q"> + ref<ID>) | (ref<X> + lit<"q"> + kw<"if">)> {};
};

// The words behind the first are those of one of two parts, or a name.
struct PartsOrName : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-b">)> {};
  struct Part : rule<lit<"ab"> + lit<"b"> + lit<"b">> {};
  struct Root : rule<create<ast::List>(lit<"ab"> + option(ref<Part>) +
                                       option(ref<Part>) + lit<"ab"> +
                                       append<&ast::List::items>(ref<ID>))> {};
};

// Two parses read a line end apart: the first written skips it, the other
// reads it as a token.
struct LineEnd : TwoTokens {
  struct NL : terminal<eol> {};
  struct Root : rule<(ref<X> + lit<"q"> + lit<"a">) |
                     (ref<Y> + lit<"q"> + ref<NL> + lit<"a">)> {};
};

// `loop \n x` expects a `:` then a `;`, both at `x`.
struct ImpliedPair : cursiv::GrammarSpec {
  struct SEMI : terminal<lit<";">> {};
  struct Root : rule<create<ast::Doc>(
                    kw<"loop"> + implied(lit<":">, gap::line) +
                    implied(ref<SEMI>, gap::line | eof) + option(lit<"x">))> {};
};

struct Calls : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto semi = implied(lit<";">, gap::line | &lit<"}"> | eof);
  struct Primary : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {
  };
  struct Expression
      : rule<ref<Primary> +
             many(nest<&ast::Call::callee>(
                 lit<"("> + assign<&ast::Call::argument>(ref<Expression>) +
                 lit<")">))> {};
  struct Root
      : rule<create<ast::Program>(
            many(append<&ast::Program::statements>(ref<Expression>) + semi))> {
  };
};

// A name ends at a line end unless another may follow it, as in a run.
struct Runs : cursiv::GrammarSpec {
  static constexpr auto name =
      append<&ast::Program::statements>(ref<Calls::Primary>);
  struct Root : rule<create<ast::Program>(
                    many((name + implied(lit<";">, gap::line | eof)) |
                         (many(name) + lit<";">)))> {};
};

// Statements stand side by side, and one may open on `(`: a run of calls
// after a member goes on as one after a name does.
struct MemberCalls : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Expression;
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(ref<ID>))> {};
  static constexpr auto calls = many(nest<&ast::Call::callee>(
      lit<"("> + assign<&ast::Call::argument>(ref<Expression>) + lit<")">));
  struct Expression
      : rule<(ref<Name> | (lit<"("> + ref<Expression> + lit<")">)) + calls +
             many(nest<&ast::Call::callee>(
                      lit<"."> + assign<&ast::Call::argument>(ref<Name>)) +
                  calls)> {};
  struct Root : rule<create<ast::Program>(
                    many(append<&ast::Program::statements>(ref<Expression>)))> {
  };
};

// The run of members after a name stands in an option, and a statement may open
// on `.`.
struct OptionalMembers : cursiv::GrammarSpec {
  using Name = MemberCalls::Name;
  struct Expression
      : rule<(ref<Name> +
              option(some(nest<&ast::Call::callee>(
                  lit<"."> + assign<&ast::Call::argument>(ref<Name>))))) |
             (lit<"."> + ref<Name>)> {};
  struct Root : rule<create<ast::Program>(
                    many(append<&ast::Program::statements>(ref<Expression>)))> {
  };
};

// `n.` the rule written without it. Cases 6 and 7 hold branches that stay.
struct Twins : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Name : rule<ref<ID>> {};
  struct Label : rule<ref<ID>> {};
  struct Root
      : rule<create<ast::Won>(
            (lit<"1"> + assign<&ast::Won::token>(ref<ID> | ref<ID>)) |
            (lit<"1."> + assign<&ast::Won::token>(ref<ID>)) |
            (lit<"2"> + (assign<&ast::Won::token>(ref<ID>) |
                         assign<&ast::Won::name>(ref<ID>))) |
            (lit<"2."> + assign<&ast::Won::token>(ref<ID>)) |
            (lit<"3"> + (assign<&ast::Won::token>(ref<Name>) |
                         assign<&ast::Won::name>(ref<Label>))) |
            (lit<"3."> + assign<&ast::Won::token>(ref<Name>)) |
            (lit<"4"> +
             ((assign<&ast::Won::token>(ref<ID>) + option(lit<";">)) |
              assign<&ast::Won::name>(ref<ID>))) |
            (lit<"4."> + assign<&ast::Won::token>(ref<ID>) + option(lit<";">)) |
            (lit<"5"> + option(assign<&ast::Won::token>(ref<ID>)) +
             option(assign<&ast::Won::name>(ref<ID>))) |
            (lit<"5."> + option(assign<&ast::Won::token>(ref<ID>) +
                                option(assign<&ast::Won::name>(ref<ID>)))) |
            (lit<"6"> + ((assign<&ast::Won::token>(ref<ID>) + lit<";">) |
                         assign<&ast::Won::name>(ref<ID>))) |
            (lit<"7"> +
             (assign<&ast::Won::token>(ref<ID>) |
              (assign<&ast::Won::name>(ref<ID>) + option(lit<";">)))))> {};
};

// A state shifts `module` or closes the head; behind `b` the closed head goes
// on to a name, whose alphabet has no `module`. The lexer chooses one token for
// both readings, the keyword, wherever the statement stands in the text.
struct ClosedHead : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Head
      : rule<create<ast::Stated>(kw<"t"> + option(kw<"module"> + kw<"z">))> {};
  struct Keyed : rule<create<ast::Stated>(
                     kw<"a"> + append<&ast::Stated::body>(ref<Head>) +
                     kw<"module"> + kw<"y"> + lit<";">)> {};
  struct Named : rule<create<ast::Stated>(
                     kw<"b"> + append<&ast::Stated::body>(ref<Head>) +
                     assign<&ast::Stated::name>(ref<ID>) + lit<";">)> {};
  struct Root : rule<create<ast::Stated>(many(
                    append<&ast::Stated::body>(ref<Keyed> | ref<Named>)))> {};
};

// Two statements share a head and a dotted name, behind a keyword each
// documents its own way, and are told apart by the word after the name.
struct SharedHead : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Path : rule<some(ref<ID>, lit<".">)> {};
  struct Root : rule<create<ast::Won>(kw<"ev">.doc<"An early event.">() +
                                      assign<&ast::Won::token>(ref<Path>) +
                                      kw<"early">) |
                     create<ast::Won>(kw<"ev">.doc<"A late event.">() +
                                      assign<&ast::Won::name>(ref<Path>) +
                                      kw<"late">)> {};
};

// The statements of `SharedHead` with names between the shared name and the
// word that tells them apart, and a third that is that keyword and a word.
struct SharedTags : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Path : rule<some(ref<ID>, lit<".">)> {};
  struct Root
      : rule<create<ast::Won>(kw<"ev">.doc<"An early event.">() +
                              assign<&ast::Won::token>(ref<Path>) +
                              many(ref<ID>) + kw<"early">) |
             create<ast::Won>(kw<"ev">.doc<"A late event.">() +
                              assign<&ast::Won::name>(ref<Path>) +
                              many(ref<ID>) + kw<"late">) |
             create<ast::First>(kw<"ev">.doc<"No event.">() + kw<"never">)> {};
};

// Two statements read the same names behind a name each keeps its own way,
// the second alone on past its end mark behind a keyword; a third asks for a
// word after that mark.
struct ConvergedArms : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Root
      : rule<create<ast::Won>(kw<"ev"> + assign<&ast::Won::token>(ref<ID>) +
                              many(ref<ID>) + lit<";">) |
             create<ast::Won>(
                 kw<"ev"> + assign<&ast::Won::name>(ref<ID>) + many(ref<ID>) +
                 option(kw<"upto"> + many(ref<ID> | lit<";">) + kw<"end">) +
                 lit<";">) |
             create<ast::First>(kw<"ev"> + some(ref<ID>) + lit<";"> +
                                kw<"done">)> {};
};

// Two statements that part at their first name, the second alone on past the
// end mark, where a keyword before the mark lets one more word follow.
struct FurtherArms : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto rest = lit<";"> + ref<ID> + ref<ID> + ref<ID> + ref<ID>;
  struct Root
      : rule<create<ast::Won>(kw<"ev"> + assign<&ast::Won::token>(ref<ID>) +
                              many(ref<ID>) + lit<";">) |
             create<ast::Won>(kw<"ev"> + assign<&ast::Won::name>(ref<ID>) +
                              many(ref<ID>) +
                              (rest | (kw<"done"> + rest + kw<"end">)))> {};
};

// A call or a run of a name, which either keyword can be.
struct KeywordNames : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Name : rule<ref<ID> | kw<"call"> | kw<"run">> {};
  struct Root : rule<create<ast::Won>(
                    lit<"{"> +
                    ((kw<"call"> + assign<&ast::Won::token>(ref<Name>) +
                      lit<"("> + lit<")">) |
                     (kw<"run"> + assign<&ast::Won::name>(ref<Name>))) +
                    lit<"}">)> {};
};

// Members, one with a block of statements, both of which a name can be, and
// both of which can begin with `void`.
struct Members : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Statement
      : rule<create<ast::Stated>(assign<&ast::Stated::name>(ref<ID>) |
                                 (kw<"void"> + lit<"."> + kw<"class">))> {};
  struct Member
      : rule<create<ast::Stated>(
            (kw<"void"> + assign<&ast::Stated::name>(ref<ID>) + lit<"("> +
             lit<")"> + lit<"{"> +
             many(append<&ast::Stated::body>(ref<Statement>)) + lit<"}">) |
            (option(kw<"let">) + assign<&ast::Stated::name>(ref<ID>)))> {};
  struct Root : rule<create<ast::Stated>(
                    some(append<&ast::Stated::body>(ref<Member>)))> {};
};

// A head read two ways, the first before forty links and a closing word, the
// second before a chain whose links each read one of two ways up to its end
// mark.
struct ForkedChain : cursiv::GrammarSpec {
  struct Short : rule<create<ast::First>(lit<"s">)> {};
  struct Long : rule<create<ast::Second>(lit<"s">)> {};
  struct Plain : rule<lit<"a">> {};
  struct Marked : rule<lit<"a"> + option(lit<"b">)> {};
  struct Links : rule<(ref<Plain> + ref<Links>) | (ref<Marked> + ref<Links>) |
                      lit<"!">> {};
  struct Root : rule<(ref<Short> + repeat<40>(lit<"a">) + lit<"z">) |
                     (ref<Long> + ref<Links>)> {};
};

// Two lists read the same names, each name one of two ways, and are told
// apart by their last word.
struct AmbiguousList : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Item : rule<create<ast::Won>(assign<&ast::Won::token>(ref<ID>)) |
                     create<ast::Won>(assign<&ast::Won::name>(ref<ID>) +
                                      option(lit<"!">))> {};
  struct Early : rule<create<ast::Won>(assign<&ast::Won::token>(ref<ID>))> {};
  struct Late : rule<create<ast::Won>(assign<&ast::Won::name>(ref<ID>))> {};
  struct Root
      : rule<create<ast::Wons>(append<&ast::Wons::all>(ref<Early>) +
                               many(append<&ast::Wons::all>(ref<Item>)) +
                               kw<"early">) |
             create<ast::Wons>(append<&ast::Wons::all>(ref<Late>) +
                               many(append<&ast::Wons::all>(ref<Item>)) +
                               kw<"late">)> {};
  using entry = Root;
  using ignored = WS;
};

// The word after a mark belongs to it or to what holds it, and two terminals
// read the name that ends the clause.
struct MarkedWord : cursiv::GrammarSpec {
  struct WORD : terminal<some(cr<"abA">)> {};
  struct MARK : terminal<some(cr<"ab">) + lit<"!">> {};
  struct NAME : terminal<some(cr<"ab">)> {};
  struct LED : terminal<&lit<"a"> + some(cr<"ab">)> {};
  struct Word
      : rule<create<ast::Stated>(assign<&ast::Stated::name>(ref<WORD>))> {};
  struct Mark
      : rule<create<ast::Stated>(
            ref<MARK> + option(append<&ast::Stated::body>(ref<Word>)))> {};
  struct Held : rule<create<ast::Stated>(
                    append<&ast::Stated::body>(ref<Mark>) +
                    option(append<&ast::Stated::body>(ref<Word>)))> {};
  struct Clause
      : rule<create<ast::Stated>(append<&ast::Stated::body>(ref<Held>) +
                                 assign<&ast::Stated::name>(ref<NAME>)) |
             create<ast::Stated>(append<&ast::Stated::body>(ref<Held>) +
                                 assign<&ast::Stated::name>(ref<LED>) +
                                 lit<"!">)> {};
  struct Root : rule<create<ast::Stated>(
                    some(append<&ast::Stated::body>(ref<Clause>)))> {};
};

// A call and a label both begin with a letter and a comma.
struct CallOrLabel : cursiv::GrammarSpec {
  struct LETTERS : terminal<some(cr<"ab">)> {};
  struct BS : terminal<some(cr<"b">)> {};
  struct AS : terminal<some(cr<"a">)> {};
  struct Callee
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<BS>)) |
             create<ast::Name>(assign<&ast::Name::name>(ref<LETTERS>) +
                               lit<","> + ref<AS>)> {};
  struct Label
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<AS>) + lit<",">)> {
  };
  struct Item : rule<create<ast::Call>(assign<&ast::Call::callee>(ref<Callee>) +
                                       lit<"{"> + lit<"}">) |
                     create<ast::Binary>(
                         assign<&ast::Binary::left>(ref<Label>) +
                         assign<&ast::Binary::op>(lit<":">) + ref<BS>)> {};
  struct Root : rule<create<ast::Program>(
                    some(append<&ast::Program::statements>(ref<Item>)))> {};
};

// A shift is one mark, or two that close.
struct CutMark : cursiv::GrammarSpec {
  struct LETTERS : terminal<some(cr<"ab">)> {};
  struct AS : terminal<some(cr<"a">)> {};
  struct Any : rule<create<ast::Name>(assign<&ast::Name::name>(ref<LETTERS>))> {
  };
  struct Few : rule<create<ast::Name>(assign<&ast::Name::name>(ref<AS>))> {};
  struct Item : rule<create<ast::Call>(assign<&ast::Call::callee>(ref<Any>) +
                                       lit<">>"> + ref<LETTERS> + lit<";">) |
                     create<ast::Binary>(assign<&ast::Binary::left>(ref<Few>) +
                                         assign<&ast::Binary::op>(lit<">">) +
                                         lit<">"> + ref<LETTERS> + lit<";">)> {
  };
  struct Root : rule<create<ast::Program>(
                    some(append<&ast::Program::statements>(ref<Item>)))> {};
};

// Two readings take the whole of each list: the one written first wins, or the
// other where a gap refuses it.
struct Recalled : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct WORD : terminal<some(cr<"0-9a-z">)> {};
  struct Early : rule<create<ast::Won>(assign<&ast::Won::token>(ref<ID>)) +
                      many(ref<ID> | lit<",">)> {};
  struct Late : rule<create<ast::Won>(assign<&ast::Won::name>(ref<ID>)) +
                     many(ref<ID> | lit<",">)> {};
  struct Item
      : rule<(lit<"("> + ((ref<Early> + lit<")">) | (ref<Late> + lit<")">))) |
             (lit<"["> + ((ref<Late> + lit<")">) | (ref<Early> + lit<")">))) |
             (lit<"<"> +
              ((ref<Early> + gap::none + lit<")">) | (ref<Late> + lit<")">))) |
             (lit<"#"> +
              ((ref<Early> + !gap::line + lit<")">) | (ref<Late> + lit<")">))) |
             (lit<"{"> +
              ((ref<Early> + !(ref<WORD> + lit<"!">)+ref<WORD>) |
               (ref<Late> + ref<WORD>)) +
              option(lit<"!">) + lit<")">)> {};
  struct Root
      : rule<create<ast::Wons>(many(append<&ast::Wons::all>(ref<Item>)))> {};
  using entry = Root;
  using ignored = WS;
};

// An item reads `##a` as a tag, and the list around it as a remark.
struct PassedRemark : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct REMARK : terminal<lit<"##"> + some(cr<"a-z">)> {};
  struct TAG : terminal<some(lit<"#">) + some(cr<"a-z">)> {};
  struct Item : rule<create<ast::Won>(
                    skip(ignore<WS>, hide<>,
                         assign<&ast::Won::name>(ref<ID>) +
                             option(assign<&ast::Won::token>(ref<TAG>) +
                                    some(ref<ID>) + lit<"!">)))> {};
  struct Plain : rule<create<ast::Won>(assign<&ast::Won::name>(ref<ID>))> {};
  struct Tagged : rule<create<ast::Won>(assign<&ast::Won::name>(ref<ID>))> {};
  struct Asked
      : rule<(ref<Plain> + lit<"?">) |
             (ref<Tagged> + assign<&ast::Won::token>(ref<TAG>) + lit<"?">) |
             (lit<"%"> + ref<Plain> + ref<TAG>)> {};
  struct Root : rule<create<ast::Wons>(
                    skip(ignore<WS, REMARK>, hide<>,
                         some(append<&ast::Wons::all>(ref<Item> | ref<Asked>) |
                              (lit<"="> + append<&ast::Wons::all>(ref<Item>) +
                               ref<TAG> + lit<"=">)) +
                             lit<";">))> {};
  using entry = Root;
};

// The arms read `jk` as one token or as two, in two ways for the first arm,
// and part only at the token after it.
struct OneOrTwo : cursiv::GrammarSpec {
  struct Name : rule<create<ast::Name>(assign<&ast::Name::name>(lit<"e">))> {};
  struct Other
      : rule<create<ast::OtherName>(assign<&ast::Name::name>(lit<"e">))> {};
  struct Held
      : rule<create<ast::Binary>(assign<&ast::Binary::left>(ref<Name>))> {};
  struct Root : rule<create<ast::Binary>(
                    (lit<"q"> + lit<"jk">) |
                    (assign<&ast::Binary::left>(ref<Name>) + lit<"x"> +
                     lit<"jk"> + some(lit<";">)) |
                    (assign<&ast::Binary::left>(ref<Held>) + lit<"x"> +
                     lit<"j"> + lit<"d">) |
                    (assign<&ast::Binary::left>(ref<Other>) + lit<"x"> +
                     lit<"j"> + lit<"k"> + some(lit<";">)))> {};
};

// The sign that ends a statement is read as `ANY`; the next one may begin with
// it as another terminal, of either kind of name.
struct SignBetween : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct ANY : terminal<some(cr<":=.@">)> {};
  struct EQUALS : terminal<some(cr<":=">)> {};
  struct SIGN : terminal<some(cr<":=.">)> {};
  static constexpr auto name = assign<&ast::Name::name>(ref<ID>);
  struct Item
      : rule<create<ast::Binary>(ref<ID> + ref<ANY> + lit<":="> + ref<ID>) |
             create<ast::Name>(option(ref<EQUALS>) + name) |
             create<ast::OtherName>(option(&ref<ANY> + ref<SIGN>) + name)> {};
  struct Root : rule<create<ast::Program>(
                    some(append<&ast::Program::statements>(ref<Item>)))> {};
  using entry = Root;
  using ignored = WS;
};

// A sign between two names is tested once the first one is read, where another
// item reads the same sign without a test.
struct SignTested : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct EQUALS : terminal<some(cr<":=">)> {};
  struct SIGN : terminal<some(cr<":=.">)> {};
  struct MARK : terminal<some(cr<"=.!">)> {};
  static constexpr auto name = assign<&ast::Name::name>(ref<ID>);
  struct First : rule<create<ast::Name>(name)> {};
  struct Item : rule<create<ast::Binary>(
                         assign<&ast::Binary::left>(ref<First>) + !ref<SIGN> +
                         assign<&ast::Binary::op>(ref<MARK>) + lit<":"> +
                         assign<&ast::Binary::right>(ref<First>)) |
                     create<ast::OtherName>(option(ref<EQUALS>) + name)> {};
  struct Root : rule<create<ast::Program>(
                    some(append<&ast::Program::statements>(ref<Item>)))> {};
  using entry = Root;
  using ignored = WS;
};

// A name before `>>` ends a rule or not, and `>>` is one mark or two. The lists
// between braces are told apart by their last mark.
struct SharedMark : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  template <std::size_t I>
  struct Start : rule<lit<"P">> {};
  template <std::size_t I>
  struct Open : rule<lit<"{">> {};
  struct Name : rule<ref<ID>> {};
  static constexpr auto two = lit<">"> + lit<">">;
  struct Item
      : rule<create<ast::Won>(
            (assign<&ast::Won::name>(ref<Start<0>>) +
             ((ref<Name> +
               ((gap::none + lit<">>"> + lit<"X">) | (two + lit<"Y">))) |
              (ref<ID> + two + lit<"Z">))) |
            (ref<Start<1>> + assign<&ast::Won::name>(ref<ID>) + two +
             lit<"Z">) |
            (assign<&ast::Won::name>(ref<Open<0>>) + many(ref<ID>) + lit<"!">) |
            (assign<&ast::Won::name>(ref<Open<1>>) + many(ref<ID>) +
             lit<"?">))> {};
  struct Root
      : rule<create<ast::Wons>(many(append<&ast::Wons::all>(ref<Item>)))> {};
  using entry = Root;
  using ignored = WS;
};

// Two readings of a name and its `)` in two places: the token after them tells
// the readings apart behind `(`, and the order they are written in behind `[`.
struct Ways : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Early : rule<create<ast::Won>(assign<&ast::Won::token>(ref<ID>))> {};
  struct Late : rule<create<ast::Won>(assign<&ast::Won::name>(ref<ID>))> {};
  struct Item
      : rule<(lit<"["> +
              ((ref<Early> + lit<")"> + lit<"2"> + many(lit<"3">)) |
               (ref<Late> + lit<")"> + lit<"2"> + many(lit<"3"> + lit<"3">)) |
               (ref<Late> + lit<",">))) |
             (lit<"("> + ((ref<Early> + lit<")"> + lit<"1">) |
                          (ref<Late> + lit<")"> + lit<"2">) |
                          (ref<Early> + lit<",">)))> {};
  struct Root
      : rule<create<ast::Wons>(many(append<&ast::Wons::all>(ref<Item>)))> {};
};

// Each level reads its block by either of two rules that read the same text,
// then goes on alike.
struct Levels : cursiv::GrammarSpec {
  struct First : rule<create<ast::First>(lit<"{"> + lit<"}">)> {};
  struct Second : rule<create<ast::Second>(lit<"{"> + lit<"}">)> {};
  struct Root : rule<create<ast::Level>(
                    kw<"r"> + ((assign<&ast::Level::first>(ref<First>) +
                                assign<&ast::Level::next>(ref<Root>)) |
                               (assign<&ast::Level::second>(ref<Second>) +
                                assign<&ast::Level::next>(ref<Root>)) |
                               kw<"e">))> {};
};

// The same levels, the last with an optional end, before a `++` that a gap must
// precede and that is otherwise read as two `+`.
struct RefusedLevels : cursiv::GrammarSpec {
  struct Inner
      : rule<create<ast::Level>(
            kw<"r"> + ((assign<&ast::Level::first>(ref<Levels::First>) +
                        assign<&ast::Level::next>(ref<Inner>)) |
                       (assign<&ast::Level::second>(ref<Levels::Second>) +
                        assign<&ast::Level::next>(ref<Inner>)) |
                       (kw<"e"> + option(lit<"-">))))> {};
  struct Root : rule<ref<Inner> + ((!gap::none + lit<"++"> + lit<";">) |
                                   (lit<"+"> + lit<"+"> + lit<"!">))> {};
};

// Two rules that read the same text at each level, told apart by nothing.
struct AlikeLevels : cursiv::GrammarSpec {
  struct Inner;
  struct Early
      : rule<create<ast::Level>(
            lit<"a"> +
            option(lit<"="> + assign<&ast::Level::next>(ref<Inner>)))> {};
  struct Late : rule<create<ast::OtherLevel>(
                    lit<"a"> +
                    option(lit<"="> + assign<&ast::Level::next>(ref<Inner>)))> {
  };
  struct Inner : rule<ref<Early> | ref<Late>> {};
  struct Root : rule<create<ast::Level>(assign<&ast::Level::next>(ref<Inner>) +
                                        lit<";">)> {};
};

// A brace that opens a block, stands alone or begins a text.
struct Braces : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct TEXT : terminal<lit<"{"> + many(!lit<"}}"> + any) + lit<"}}">> {};
  struct Item;
  struct Block : rule<!(some(lit<"{">) + lit<";">)+lit<"{"> + many(ref<Item>) +
                      lit<"}">> {};
  struct Item : rule<ref<Block> | lit<"{"> | ref<TEXT> | ref<ID>> {};
  struct Root : rule<create<ast::Doc>(some(ref<Item>))> {};
};

// Two readings that end in two states: `+` is read beside `+-` in one alone,
// and each may name its last word in two ways.
struct TwoReaders : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  template <class T>
  struct Named : rule<create<T>(assign<&ast::Name::name>(ref<ID>))> {};
  struct Word : Named<ast::Name> {};
  struct OtherWord : Named<ast::OtherName> {};
  struct Last : Named<ast::Name> {};
  struct OtherLast : Named<ast::OtherName> {};
  struct Pair : rule<create<ast::Binary>(
                    assign<&ast::Binary::left>(ref<Word>) +
                    assign<&ast::Binary::right>(ref<Word> | ref<OtherWord>) +
                    option(lit<"+-">))> {};
  struct Call : rule<create<ast::Call>(
                    assign<&ast::Call::callee>(ref<OtherWord>) +
                    assign<&ast::Call::argument>(ref<Last> | ref<OtherLast>))> {
  };
  struct Root : rule<create<ast::Binary>(
                    assign<&ast::Binary::left>(ref<Pair> | ref<Call>) +
                    lit<"+"> + lit<"-">)> {};
};

// Two readings hold `get`: `set` would make it a longer word for one alone.
struct OneReader : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  template <class T>
  struct Named : rule<create<T>(assign<&ast::Name::name>(ref<ID>))> {};
  struct Word : Named<ast::Name> {};
  struct OtherWord : Named<ast::OtherName> {};
  struct Root : rule<create<ast::Binary>(
                    (assign<&ast::Binary::left>(ref<Word>) + lit<";"> +
                     (ref<ID> | lit<"get">)+lit<"set">) |
                    (assign<&ast::Binary::left>(ref<OtherWord>) + lit<";"> +
                     (lit<"get"> | (&lit<"get"> + ref<ID>)) + lit<"(">))> {};
};

// `[a, b` is one item, or an item and the end of the document.
struct Endings : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Item : rule<(lit<"["> + ref<ID>) | ref<ID> |
                     (lit<"["> + ref<ID> + lit<","> + ref<ID>)> {};
  struct Root : rule<create<ast::Tally>(
                    some(append<&ast::Tally::turns>(ref<Item>)) +
                    option(flag<&ast::Tally::tail>(lit<",">) + ref<ID>))> {};
};

// `t.l` is a type before `{` and a member before `;`, and `t(1` a size or a
// call.
struct Qualified : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Type : rule<ref<ID> + lit<"."> + ref<ID>> {};
  struct Operand : rule<ref<ID>> {};
  struct Expression
      : rule<ref<Operand> +
             many((lit<"."> + ref<ID>) | (lit<"("> + lit<"1"> + lit<")">))> {};
  struct Statement
      : rule<create<ast::Won>((ref<Type> + lit<"{">) |
                              (ref<ID> + lit<"("> + lit<"1"> + lit<"]">) |
                              (ref<Expression> + lit<";">))> {};
  struct Root
      : rule<create<ast::Wons>(many(append<&ast::Wons::all>(ref<Statement>)))> {
  };
};

// A left recursion behind a many: a text opens before its first token as many
// levels as the `d` that close them.
struct Behind : cursiv::GrammarSpec {
  struct Leaf
      : rule<create<ast::Stated>(assign<&ast::Stated::name>(lit<"c">))> {};
  struct Root : rule<create<ast::Stated>(
                    (many(append<&ast::Stated::body>(ref<Leaf>)) +
                     append<&ast::Stated::body>(ref<Root>) + lit<"d">) |
                    assign<&ast::Stated::name>(lit<"a">))> {};
};

// Each suffix of a chain is the operand's or the loop's, to the end of the
// text.
struct Chain : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Basic : rule<ref<ID> | (ref<Basic> + lit<"."> + ref<ID>)> {};
  struct Root : rule<create<ast::Doc>(ref<Basic> + many(lit<"."> + ref<ID>))> {
  };
};

// A run of letters is one group or several, a `b` a group of its own, and the
// letters behind the last group may stand on their own.
struct Regrouped : cursiv::GrammarSpec {
  struct Letter : rule<create<ast::Name>(assign<&ast::Name::name>(lit<"a">))> {
  };
  struct Group : rule<create<ast::OtherName>(
                     some(lit<"a">) | (lit<"a"> + lit<"a">) | lit<"b">)> {};
  struct Groups;
  struct Several
      : rule<create<ast::Binary>(assign<&ast::Binary::left>(ref<Groups>) +
                                 assign<&ast::Binary::right>(ref<Group>))> {};
  struct Groups : rule<ref<Group> | ref<Several>> {};
  struct Root
      : rule<create<ast::Program>(
            append<&ast::Program::statements>(ref<Groups>) +
            many(append<&ast::Program::statements>(ref<Letter>)) + lit<";">)> {
  };
};

// A name is a run of characters that is no number and no capitalised word:
// the condition before it reads on without bound.
struct UnboundedName : cursiv::GrammarSpec {
  static constexpr auto NameChar = cr<"^ ,">;
  struct Name
      : terminal<!((some(d) | (cr<"A-Z"> + many(cr<"a-z">))) + !NameChar) +
                 some(NameChar)> {};
  struct Root
      : rule<create<ast::List>(some(append<&ast::List::items>(ref<Name>)))> {};
};

// Each word asks whether a `;` ends the words from it on.
struct EndedAhead : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Root : rule<create<ast::List>(some(&(some(ref<ID>) + lit<";">)+append<
                                            &ast::List::items>(ref<ID>)) +
                                       lit<";">)> {};
};

// The block behind the name of a `?` is the name's or the statement's.
struct Blocks : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Statement;
  struct Block
      : rule<create<ast::Stated>(
            lit<"{"> + many(append<&ast::Stated::body>(ref<Statement>)) +
            lit<"}">)> {};
  struct Named : rule<create<ast::Stated>(
                     assign<&ast::Stated::name>(ref<ID>) +
                     option(append<&ast::Stated::body>(ref<Block>)))> {};
  struct Statement
      : rule<create<ast::Stated>(lit<"?"> +
                                 append<&ast::Stated::body>(ref<Named>) +
                                 append<&ast::Stated::body>(ref<Block>)) |
             ref<Named>> {};
};

// A keyword among more keywords of its first letter than a fault tries when
// the text reads on from none.
struct FaultEdges : cursiv::GrammarSpec {
  struct Root
      : rule<create<ast::First>(kw<"i8"> | kw<"i16"> | kw<"i32"> | kw<"i64">) |
             create<ast::Second>(kw<"include"> | kw<"début">)> {};
};

// A rule whose test names a keyword and leads to a state that only reduces: a
// misspelt keyword is read there as the keyword it stands for. Behind `@`, only
// a terminal of two keywords is read.
struct NamedAhead : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct SWITCH : terminal<kw<"on"> | kw<"off">> {};
  struct NUM : terminal<some(d)> {};
  struct Qualifier : rule<(ref<ID> + &kw<"then">) | ref<NUM>> {};
  struct Root : rule<create<ast::Doc>((ref<Qualifier> + kw<"then"> + ref<ID>) |
                                      (lit<"@"> + ref<SWITCH> + ref<ID>))> {};
};

// A rule whose test names a literal and leads to a state that only reduces: a
// literal left out there is put back where the test reads it.
struct InsertedAhead : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Head : rule<ref<ID> + &lit<".">> {};
  struct Root
      : rule<create<ast::Doc>(ref<Head> + lit<"."> + ref<ID> + lit<";">)> {};
};

// Statements end at a semicolon, a line end, a closing brace or the end of
// the text, and a block in braces holds more of them. `go` ends a statement
// alone where no name follows it on its line.
struct Braced : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto semi = implied(lit<";">, gap::line | &lit<"}"> | eof);
  struct Statement;
  struct Block : rule<lit<"{"> + many(ref<Statement>) + lit<"}">> {};
  struct Statement : rule<ref<Block> | (ref<ID> + semi) |
                          (kw<"go"> + option(!gap::line + ref<ID>) + semi)> {};
  struct Root : rule<create<ast::Doc>(many(ref<Statement>))> {};
};

// A second name is a postfix operator only where a `)` closes it: a test that
// reads past the token in hand.
struct Postfixed : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Expr : rule<ref<ID> + option(ref<ID> + &(lit<")"> + !lit<"x">))> {};
  struct Root
      : rule<create<ast::Doc>(lit<"("> + ref<Expr> + lit<")"> + lit<";">)> {};
};

// Three hundred symbols in one production, or a branch that needs more.
struct LongRun : cursiv::GrammarSpec {
  struct Root : rule<create<ast::Doc>(
                    (repeat<300>(lit<"x">) + lit<";"> + repeat<600>(lit<"n">)) |
                    (repeat<270>(lit<"x">) + lit<"k"> + lit<";"> + lit<"m"> +
                     repeat<630>(lit<"n">)))> {};
};

// Stars read as globs or as products in many ways, up to a fault at the end:
// every reading read ahead falls there. A line ends at `;` or at the end of
// the text, which cannot come before the `!` that follows it.
struct Stars : cursiv::GrammarSpec {
  struct Expr;
  struct Glob : rule<(lit<"*"> + option(ref<Expr>) + option(lit<"*">)) |
                     (lit<"a"> + lit<"*">)> {};
  struct Primary : rule<lit<"a"> | ref<Glob>> {};
  struct Expr : rule<(ref<Expr> + lit<"*"> + ref<Primary>) | ref<Primary>> {};
  struct Root : rule<create<ast::Doc>(ref<Expr> + lit<";">)> {};
  struct End : rule<lit<";"> | eof> {};
  struct Line : rule<ref<Expr> + ref<End>> {};
  struct Lines
      : rule<create<ast::Doc>(ref<Line> + lit<"!"> + ref<Expr> + lit<";">)> {};
};

// Stars read many ways up to a keyword misspelt as a name.
struct MisspeltStars : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Expr;
  struct Glob : rule<(lit<"*"> + option(ref<Expr>) + option(lit<"*">)) |
                     (ref<ID> + lit<"*">)> {};
  struct Primary : rule<ref<ID> | ref<Glob>> {};
  struct Expr : rule<(ref<Expr> + lit<"*"> + ref<Primary>) | ref<Primary>> {};
  struct Root : rule<create<ast::Doc>(ref<Expr> + kw<"done">)> {};
};

// Words kept apart: blanks before the first name, a gap of any kind before
// the second.
struct Apart : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct Root : rule<create<ast::Doc>(kw<"go"> + gap::has(cr<" \t">) +
                                      ref<NAME> + !gap::none + ref<NAME>)> {};
};

// A comment left open reads, where the lexer falls back, as a `/` and a `*`
// that an expression after an invented name could take. Each keyword waits
// for its own mark: readings in many modes reach the comment.
struct Divided : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct COMMENT : terminal<through(lit<"/*">, lit<"*/">)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Term : rule<ref<ID> | (lit<"*"> + ref<Term>)> {};
  struct Expr : rule<ref<Term> + many(lit<"/"> + ref<Term>)> {};
  struct Item : rule<(ref<Expr> + lit<";">) | (kw<"ka"> + lit<"%a">) |
                     (kw<"kb"> + lit<"%b">) | (kw<"kc"> + lit<"%c">) |
                     (kw<"kd"> + lit<"%d">) | (kw<"ke"> + lit<"%e">) |
                     (kw<"kf"> + lit<"%f">) | (kw<"kg"> + lit<"%g">) |
                     (kw<"kh"> + lit<"%h">) | (kw<"ki"> + lit<"%i">) |
                     (kw<"kj"> + lit<"%j">) | (kw<"kk"> + lit<"%k">) |
                     (kw<"kl"> + lit<"%l">) | (kw<"km"> + lit<"%m">) |
                     (kw<"kn"> + lit<"%n">) | (kw<"ko"> + lit<"%o">) |
                     (kw<"kp"> + lit<"%p">) | (kw<"kq"> + lit<"%q">) |
                     (kw<"kr"> + lit<"%r">) | (kw<"ks"> + lit<"%s">) |
                     (kw<"kt"> + lit<"%t">)> {};
  struct Root : rule<create<ast::Doc>(lit<"{"> + many(ref<Item>) + lit<"}">)> {
  };
};

// Fields open with a list of tags that reads nothing before their first word,
// and sixteen kinds give a repair many fields it could invent.
struct Slots : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct STRING : terminal<lit<"\""> + many(cr<"a-z0-9">) + lit<"\"">> {};
  struct Kind
      : rule<kw<"ka"> | kw<"kb"> | kw<"kc"> | kw<"kd"> | kw<"ke"> | kw<"kf"> |
             kw<"kg"> | kw<"kh"> | kw<"ki"> | kw<"kj"> | kw<"kk"> | kw<"kl"> |
             kw<"km"> | kw<"kn"> | kw<"ko"> | kw<"kp">> {};
  struct Field : rule<many(lit<"@"> + ref<ID>) + kw<"o"> + ref<Kind> +
                      ref<Kind> + ref<Kind> + ref<Kind> + ref<ID> +
                      option(kw<"default"> + lit<"="> + ref<STRING>) +
                      option(kw<"optional">)> {};
  struct Root : rule<create<ast::Doc>(lit<"{"> + many(ref<Field>) + lit<"}">)> {
  };
};

// What a block holds stands nowhere without its heading.
struct Headed : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct UPPER : terminal<some(cr<"A-Z">)> {};
  struct Block
      : rule<kw<"block"> + ref<ID> + lit<"{"> + some(ref<UPPER>) + lit<"}">> {};
  struct Root : rule<create<ast::Doc>(some(ref<Block>) + lit<".">)> {};
};

// Statements up to a mark, then text that runs to the end.
struct Scripted : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct TEXT : terminal<some(any)> {};
  struct Root : rule<create<ast::Doc>(lit<"<?"> + many(ref<ID> + lit<";">) +
                                      option(lit<"?>"> + option(ref<TEXT>)))> {
  };
};

// Lists and groups whose parts may each wait for the mark that ends them.
struct MarkedList : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto marked = &(some(ref<ID>) + lit<"!">);
  struct Marked : rule<create<ast::Won>(marked + ref<ID>)> {};
  struct Plain : rule<create<ast::Won>(assign<&ast::Won::name>(ref<ID>))> {};
  static constexpr auto held = &(some(lit<"(">) + ref<ID> + lit<"!">);
  struct Held : rule<create<ast::Call>(held + lit<"("> +
                                       (assign<&ast::Call::callee>(ref<Held>) |
                                        (ref<ID> + lit<"!">)))> {};
  struct Free;
  static constexpr auto rest =
      lit<"("> +
      (assign<&ast::Call::argument>(ref<Free>) | (ref<ID> + lit<";">));
  struct Free : rule<create<ast::Call>(held + rest) | create<ast::Call>(rest)> {
  };
  struct Root
      : rule<create<ast::Wons>(some(append<&ast::Wons::all>(ref<Marked>)) +
                               lit<"!">) |
             create<ast::Wons>(
                 some(append<&ast::Wons::all>(ref<Marked> | ref<Plain>)) +
                 lit<";">) |
             ref<Held> | ref<Free>> {};
};

// Islands of statements, and the text between them.
struct Islands : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct TEXT : terminal<some(!lit<"<?"> + any)> {};
  static constexpr auto island = lit<"<?"> + many(ref<ID> + lit<";">);
  struct Root : rule<create<ast::Doc>(
                    island + many(lit<"?>"> + option(ref<TEXT>) + island) +
                    option(lit<"?>"> + option(ref<TEXT>)))> {};
};

// A list nested to the right, whose head and items read as one token or two.
struct Spelt : cursiv::GrammarSpec {
  struct Two : rule<lit<"x">> {};
  struct One : rule<lit<"x">> {};
  static constexpr auto two = ref<Two> + lit<"c"> + lit<"a"> + lit<"b">;
  static constexpr auto one = ref<One> + lit<"c"> + lit<"ab">;
  struct Item : rule<two | one> {};
  struct Items : rule<ref<Item> + option(ref<Items>)> {};
  struct Root : rule<create<ast::First>(two + ref<Items>) |
                     create<ast::Second>(one + ref<Items>)> {};
};

// A list of lists, where a comma may end each inner one.
struct Commaed : cursiv::GrammarSpec {
  struct Run : rule<some(lit<"a">) + option(lit<",">)> {};
  struct Root : rule<create<ast::First>(some(ref<Run>) + lit<"!">)> {};
};

// A brace that opens a count, or stands for itself where no digit touches it.
struct Counting : cursiv::GrammarSpec {
  struct Digit : terminal<d> {};
  struct Plain : terminal<cr<"a-z0-9">> {};
  struct Count : rule<create<ast::Won>(
                     lit<"{"> + assign<&ast::Won::token>(ref<Digit>))> {};
  struct Char : rule<create<ast::Won>(
                    assign<&ast::Won::name>(ref<Plain> | lit<"{", !d>))> {};
  struct Root : rule<create<ast::Wons>(
                    some(append<&ast::Wons::all>(ref<Count> | ref<Char>)))> {};
};

// A blank passed over by the reading written first, which the other reads by
// either of two terminals.
struct Blanks : cursiv::GrammarSpec {
  struct One : terminal<lit<" ">> {};
  struct All : terminal<some(lit<" ">)> {};
  struct Passed : rule<lit<"x">> {};
  struct Whole : rule<lit<"x">> {};
  struct Single : rule<lit<"x">> {};
  struct Read : rule<tight(ref<Whole> + lit<"c"> + ref<All>) |
                     tight(ref<Single> + lit<"c"> + ref<One>)> {};
  struct Root : rule<create<ast::First>(ref<Passed> + lit<"c"> + lit<"d">) |
                     create<ast::Second>(ref<Read> + lit<"d">)> {};
};

struct Declarations : cursiv::GrammarSpec {
  struct Name : terminal<some(cr<"a-z">)> {};
  struct Decl
      : rule<kw<"data"> + ref<Name> + option(lit<":"> + ref<Name>) + lit<";">> {
  };
  struct Root : rule<create<ast::Doc>(some(ref<Decl>))> {};
  // Cayenne constructors take names or nested data expressions and end with a
  // bar.
  struct Data;
  struct Ctor : rule<assign<&ast::Stated::name>(ref<Name>) +
                     many(ref<Name> | append<&ast::Stated::body>(ref<Data>)) +
                     lit<"|">> {};
  struct Data : rule<create<ast::Stated>(
                    kw<"data"> + many(append<&ast::Stated::body>(ref<Ctor>)))> {
  };
};

// Three constructs begin with `alpha`: the one with the least left to read
// after it is not one the text goes on with, and one more is a typo away.
struct Deferred : cursiv::GrammarSpec {
  struct A : rule<kw<"alpha"> + kw<"beta">> {};
  struct B : rule<kw<"alpha"> + kw<"gamma"> + kw<"tango"> + some(kw<"x">)> {};
  struct D : rule<kw<"alpha"> + kw<"tangy"> + kw<"x"> + kw<"x"> + kw<"x"> +
                  many(kw<"x">)> {};
  struct Root : rule<create<ast::Doc>((ref<A> + kw<"x"> + kw<"x"> + kw<"x">) |
                                      ref<B> | ref<D>)> {};
};

// Before `victor`, `papa quebec romeo` and `papa sierra` are runs of
// insertions that cost alike.
struct TiedRun : cursiv::GrammarSpec {
  struct A : rule<kw<"papa"> + kw<"quebec"> + kw<"romeo">> {};
  struct B : rule<kw<"papa"> + kw<"sierra"> + kw<"victor"> + kw<"x"> + kw<"x"> +
                  kw<"x">> {};
  struct Root : rule<create<ast::Doc>((ref<A> + kw<"victor"> + kw<"x"> +
                                       kw<"x"> + many(kw<"x">)) |
                                      ref<B>)> {};
};

// A string ends with its line, whose break may be `\r\n`; a comment spans
// lines.
struct LineBreaks : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<lit<"/*"> + many(cr<"^*">) + lit<"*/">> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct STRING : terminal<lit<"\""> + many(cr<R"(^"\\\n)">) + lit<"\"">> {};
  struct Root : rule<create<ast::Doc>(many(
                    ref<ID> + lit<"="> + (ref<ID> | ref<STRING>)+lit<";">))> {};
};

// A text spans lines, and may stand beside a name.
struct LongTexts : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct TEXT : terminal<lit<"'"> + many(cr<"^'">) + lit<"'">> {};
  struct Root
      : rule<create<ast::Doc>(many(ref<ID> + lit<"="> +
                                   some(ref<ID> | ref<TEXT>) + lit<";">))> {};
};

// A condition gives the token in hand back to a scope that passes less trivia:
// what was a note before it is text there.
struct NarrowedCondition : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<lit<"#"> + some(cr<"a-z">)> {};
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct Assign
      : rule<lit<"="> + &((lit<"#"> + ref<NAME>) | (lit<"+"> + lit<";">))> {};
  struct Root
      : rule<create<ast::Doc>(
            (lit<"1"> +
             ((lit<"="> + lit<"+"> + lit<";"> + many(lit<".">) + lit<"!">) |
              skip(ignore<WS>, hide<>,
                   ref<Assign> + ((lit<"#"> + ref<NAME> + lit<"+"> + lit<";"> +
                                   many(lit<".">) + lit<"?">) |
                                  (lit<"+"> + lit<":">))))) |
            (lit<"2"> + skip(ignore<WS>, hide<>, ref<Assign> + lit<":">)))> {};
};

// A text between quotes is every byte up to the closing quote, read in a
// region that skips nothing: no rule outside the quotes reads it. Its end tells
// which quote it is.
struct Quotes : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  struct TEXT : terminal<some(cr<"^`">)> {};
  struct Shout : rule<lit<"`">> {};
  struct Say
      : rule<create<ast::Won>(
            kw<"say"> + assign<&ast::Won::name>(ref<ID>) + lit<"="> +
            (((tight(lit<"`"> + option(ref<TEXT>) + lit<"`">) |
               ref<ID>)+lit<";">) |
             (tight(ref<Shout> + option(ref<TEXT>) + lit<"`">) + lit<"!">)))> {
  };
  struct Root : rule<many(append<&ast::Wons::all>(ref<Say>))> {};
};

// One document selects a conformance scenario before its original rule.
// Hidden-terminal policies are scoped to their own tagged cases.
// A comparison and a declaration start alike: the text after the second name
// tells them apart.
struct Angled : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Group;
  struct Compared : rule<ref<Group> + option(lit<"<"> + ref<Group>)> {};
  struct Group : rule<ref<ID> | (lit<"("> + ref<Compared> + lit<")">)> {};
  struct Root : rule<create<ast::First>(ref<Compared> + lit<";">) |
                     create<ast::Second>(ref<ID> + lit<"<"> + ref<ID> +
                                         lit<">"> + ref<ID> + lit<";">)> {};
};

struct Suite : cursiv::GrammarSpec {
  struct Bound : rule<create<ast::Name>(assign<&ast::Name::name>(lit<"x">))> {};
  struct BoundSum : infix<Bound, ast::Binary, left(lit<"+">)> {};
  struct Bounds
      : rule<create<ast::Binary>(
            option(assign<&ast::Binary::left>(ref<BoundSum>) + lit<"..">) +
            assign<&ast::Binary::right>(ref<BoundSum>))> {};
  struct NullableArm
      : rule<create<ast::Tally> + lit<":"> +
             (option(lit<"x">) | flag<&ast::Tally::tail>(lit<"a">)) +
             option(lit<"a">) + lit<";">> {};
  struct WS : terminal<some(s)> {};
  // A scope with the caller's trivia in one without: what follows them reads
  // the caller's, though the inner scope read nothing.
  struct Reopened
      : rule<ref<Nested::Name> + lit<":"> +
             tight(lit<"$"> + skip(ignore<WS>, hide<>,
                                   option(nest<ast::Call, &ast::Call::callee>(
                                       lit<"?">)))) +
             lit<"!">> {};
  struct ReopenedTwin
      : rule<ref<Nested::Name> + lit<":"> +
             tight(lit<"$"> + skip(ignore<WS>, hide<>, option(lit<"?">))) +
             lit<"!">> {};
  struct TILDE : terminal<lit<"~">> {};
  // Two scopes alike that may read nothing: the trivia that may end the
  // second stay out of the gap after the first.
  struct Unshared
      : rule<ref<Nested::Name> + lit<":"> +
             (skip(ignore<WS, TILDE>, hide<>,
                   option(nest<ast::Call, &ast::Call::callee>(lit<"?">))) |
              (lit<"!"> +
               skip(ignore<WS, TILDE>, hide<>,
                    option(nest<ast::Call, &ast::Call::callee>(lit<"#">)) +
                        eof)))> {};
  // A rule that may read nothing, called in two scopes alike: the trivia that
  // may end the second call stay out of the gap after the first, where the
  // tilde may also be read as a token.
  struct OptionalHash : rule<option(lit<"#">)> {};
  struct SharedRule
      : rule<ref<Nested::Name> + lit<":"> +
             (skip(ignore<WS, TILDE>, hide<>, ref<OptionalHash>) |
              (lit<"!"> + skip(ignore<WS, TILDE>, hide<>,
                               lit<"$"> + ref<OptionalHash> + eof)))> {};
  struct SharedToken
      : rule<ref<Nested::Name> + lit<":"> +
             (skip(ignore<WS, TILDE>, hide<>, ref<OptionalHash>) | ref<TILDE> |
              (lit<"!"> + skip(ignore<WS, TILDE>, hide<>,
                               lit<"$"> + ref<OptionalHash> + eof)))> {};
  // A rule whose scope has the caller's trivia and may read nothing, called in
  // a scope without them: what follows that scope reads the caller's.
  struct SpacedHash : rule<skip(ignore<WS>, hide<>, option(lit<"#">))> {};
  struct ReopenedRule : rule<ref<Nested::Name> + lit<":"> +
                             ((tight(lit<"$"> + ref<SpacedHash>) + lit<".">) |
                              (lit<"!"> + ref<SpacedHash>))> {};
  // The same where tests stand before what that scope may read.
  struct GuardedHash : rule<skip(ignore<WS>, hide<>,
                                 !lit<"x"> + !lit<"y"> + option(lit<"#">))> {};
  struct GuardedRule : rule<ref<Nested::Name> + lit<":"> +
                            tight(lit<"$"> + ref<GuardedHash>) + lit<".">> {};
  // A rule that may end on what reads nothing, past a token, called where a
  // scope closes and where one with more trivia does: what follows reads the
  // trivia of the scope it is called in.
  struct HashTail : rule<lit<"$"> + ref<SpacedHash>> {};
  struct SharedTail : rule<ref<Nested::Name> + lit<":"> +
                           (tight(ref<HashTail>) |
                            (lit<"!"> + skip(ignore<WS, TILDE>, hide<>,
                                             tight(ref<HashTail>) + eof)))> {};
  // The same where the scope the rule may end on passes the tilde too: what
  // follows the tight scope still reads the trivia of the scope that calls it.
  struct TildeHash : rule<skip(ignore<WS, TILDE>, hide<>, option(lit<"#">))> {};
  struct TildeTail : rule<lit<"$"> + ref<TildeHash>> {};
  struct SharedClose
      : rule<ref<Nested::Name> + lit<":"> +
             (tight(ref<TildeTail>) |
              (lit<"!"> + skip(ignore<WS, TILDE>, hide<>,
                               tight(ref<TildeTail>) + lit<".">)))> {};
  struct DollarHash : rule<lit<"$"> + option(lit<"#">)> {};
  struct SharedEnd
      : rule<ref<Nested::Name> + lit<":"> +
             (ref<DollarHash> |
              (lit<"!"> +
               skip(ignore<WS, TILDE>, hide<>,
                    skip(ignore<WS>, hide<>, ref<DollarHash>) + eof)))> {};
  // A scope that ends on one that reads nothing: the text after it, the gap
  // before the end, is the caller's.
  struct ClosedEnd
      : rule<ref<Nested::Name> + lit<":"> +
             skip(ignore<WS, TILDE>, hide<>, lit<"#"> + tight(!lit<"!">))> {};
  // A scope that reads nothing, last in another: the token after them reads
  // the trivia of the scope it comes in, kept or dropped.
  struct KeptTest
      : rule<ref<Nested::Name> + lit<":"> +
             skip(ignore<>, hide<WS>, lit<"#"> + tight(!lit<"!">)) + lit<".">> {
  };
  struct KeptInner
      : rule<ref<Nested::Name> + lit<":"> +
             skip(ignore<>, hide<WS>,
                  lit<"#"> +
                      skip(ignore<WS>, hide<>, lit<"!"> + tight(!lit<".">)) +
                      lit<"$">)> {};
  // A rule called where a scope with more trivia goes on past it, and where
  // the end of the text is tested past it in a scope with less.
  struct EndHash : rule<skip(ignore<WS>, hide<>,
                             option(lit<".">) + skip(ignore<WS, TILDE>, hide<>,
                                                     option(lit<"#">)))> {};
  struct EndBody : rule<skip(ignore<WS, TILDE>, hide<>, ref<EndHash>)> {};
  struct EndTest : rule<ref<Nested::Name> + lit<":"> +
                        (skip(ignore<WS, TILDE>, hide<>,
                              lit<"#"> + ref<EndBody> + lit<"?">) |
                         skip(ignore<WS>, hide<>, ref<EndBody> + eof))> {};
  // A scope that reads nothing, then a choice whose empty way tests the end:
  // the end is read in the scope that holds them, kept or dropped.
  struct KeptEnd : rule<ref<Nested::Name> + lit<":"> +
                        skip(ignore<>, hide<WS>,
                             lit<"#"> + tight(!lit<"!">) + (eof | lit<".">))> {
  };
  // A gap test beside token tests, one negated: a token passes when it is not
  // the negated one.
  struct MixedTest : rule<ref<Nested::Name> + lit<":"> +
                          (&(gap::line | !lit<"a"> | lit<"b">)) +
                          (lit<"a"> | lit<"b"> | lit<"c">)> {};
  // Two conditions that take the token beside an implied one at a line end:
  // the implied token is read only where neither of them reads on.
  struct OnLine : rule<gap::line> {};
  struct WithBreak : rule<gap::has(lit<"\n">)> {};
  struct Fallback : rule<ref<Nested::Name> + lit<":"> +
                         ((ref<OnLine> + lit<"b"> + lit<"c"> + lit<"d">) |
                          (ref<WithBreak> + lit<"b"> + lit<"e">) |
                          (implied(lit<";">, gap::line) + lit<"b"> + lit<"c"> +
                           lit<"x">))> {};
  // The same where the implied token comes with a terminal that ties with
  // the one the other way takes.
  struct TiedFallback : rule<ref<Nested::Name> + lit<":"> +
                             ((ref<Arms::LOW> + lit<"c"> + lit<"d">) |
                              (implied(lit<";">, gap::line) + ref<Arms::NAME> +
                               lit<"c"> + lit<"x">))> {};
  // The token after it tells the two apart.
  struct TiedNext
      : rule<ref<Nested::Name> + lit<":"> +
             ((ref<Arms::LOW> + lit<"1">) |
              (implied(lit<";">, gap::line) + ref<Arms::NAME> + lit<"2">))> {};
  struct Root
      : rule<(lit<"keyword:"> + ref<Keyword::Root>) |
             (lit<"decls:"> + ref<Declarations::Root>) |
             (lit<"constructors:"> + ref<Declarations::Data>) |
             (lit<"keywordtie:"> + ref<KeywordTie::Root>) |
             (lit<"keywordtieboundary:"> + ref<KeywordTieBoundary::Root>) |
             (lit<"firstarm:"> + ref<FirstArm::Root>) |
             (lit<"elected:"> + ref<Elected::Root>) |
             (lit<"literalsrank:"> + ref<LiteralsRank::Root>) |
             (lit<"literalsrankrefuses:"> + ref<LiteralsRankRefuses::Root>) |
             (lit<"literalconditionrank:"> + ref<LiteralConditionRank::Root>) |
             (lit<"endrank:"> + ref<EndRank::Root>) |
             (lit<"mixedrank:"> + ref<MixedRank::Root>) |
             (lit<"conditionedrank:"> + ref<ConditionedRank::Root>) |
             (lit<"conditionedrankswapped:"> +
              ref<ConditionedRankSwapped::Root>) |
             (lit<"patternstie:"> + ref<PatternsTie::Root>) |
             (lit<"patternstieswapped:"> + ref<PatternsTieSwapped::Root>) |
             (lit<"mixedrefused:"> + ref<MixedRefused::Root>) |
             (lit<"mixedleading:"> + ref<MixedLeading::Root>) |
             (lit<"literalbesideguard:"> + ref<LiteralBesideGuard::Root>) |
             (lit<"mergedlookahead:"> + ref<MergedLookahead::Root>) |
             (lit<"nested:"> + ref<Nested::Root>) |
             (lit<"looped:"> + ref<Nested::LoopRoot>) |
             (lit<"inloop:"> + ref<Nested::Postfix>) |
             (lit<"merged:"> + ref<Nested::Merged>) |
             (lit<"opened:"> + ref<Nested::Opened>) |
             (lit<"scoped:"> + ref<Nested::Scoped>) |
             (lit<"closed:"> + ref<Nested::Closed>) |
             (lit<"unless:"> + ref<Nested::Unless>) |
             (lit<"unlessopt:"> + ref<Nested::UnlessOption>) |
             (lit<"reopened:"> + ref<Reopened>) |
             (lit<"reopenedtwin:"> + ref<ReopenedTwin>) |
             (lit<"unshared:"> + ref<Unshared>) |
             (lit<"sharedrule:"> + ref<SharedRule>) |
             (lit<"sharedtoken:"> + ref<SharedToken>) |
             (lit<"reopenedrule:"> + ref<ReopenedRule>) |
             (lit<"guardedrule:"> + ref<GuardedRule>) |
             (lit<"sharedtail:"> + ref<SharedTail>) |
             (lit<"sharedclose:"> + ref<SharedClose>) |
             (lit<"sharedend:"> + ref<SharedEnd>) |
             (lit<"closedend:"> + ref<ClosedEnd>) |
             (lit<"kepttest:"> + ref<KeptTest>) |
             (lit<"keptinner:"> + ref<KeptInner>) |
             (lit<"endtest:"> + ref<EndTest>) |
             (lit<"keptend:"> + ref<KeptEnd>) |
             (lit<"mixedtest:"> + ref<MixedTest>) |
             (lit<"fallback:"> + ref<Fallback>) |
             (lit<"tiedfallback:"> + ref<TiedFallback>) |
             (lit<"tiednext:"> + ref<TiedNext>) |
             (lit<"chosen:"> + ref<Nested::ChosenRoot>) |
             (lit<"bounds:"> + ref<Bounds>) |
             (lit<"nullablearm:"> + ref<NullableArm>) |
             (lit<"ordered:"> + ref<Nested::Ended<Nested::Ordered>>) |
             (lit<"inner:"> + ref<Nested::Ended<Nested::Inner>>) |
             (lit<"optional:"> + ref<Nested::Ended<Nested::Optional>>) |
             (lit<"inoption:"> + ref<Nested::Ended<Nested::InOption>>) |
             (lit<"ingroup:"> + ref<Nested::Ended<Nested::Grouped>>) |
             (lit<"counted:"> + ref<Nested::Ended<Nested::Counted>>) |
             (lit<"present:"> + ref<Nested::Ended<Nested::Present>>) |
             (lit<"turn:"> + ref<Turn::Root>) |
             (lit<"turnbeside:"> + ref<Turn::Beside>) |
             (lit<"turnshortfirst:"> + ref<TurnShortFirst::Root>) |
             (lit<"wordchoice:"> + ref<WordChoice::Root>) |
             (lit<"arms:"> + ref<Arms::Root>) |
             (lit<"caretguards:"> + ref<CaretGuards::Root>) |
             (lit<"fields:"> + ref<Fields::Root>) |
             (lit<"twins:"> + ref<Twins::Root>) |
             (lit<"separated:"> + ref<Separated::Root>) |
             (lit<"trailing:"> + ref<Trailing::Root>) |
             (lit<"leading:"> + ref<Leading::Root>) |
             (lit<"both ends:"> + ref<BothEnds::Root>) |
             (lit<"grouped:"> + ref<Grouped::Root>) |
             (lit<"repeated:"> + ref<Repeated::Root>) |
             (lit<"options:"> + ref<Options::Root> + lit<";">) |
             (lit<"angled:"> + ref<Angled::Root>) |
             (lit<"optionsswapped:"> + ref<Options::Swapped> + lit<";">) |
             (lit<"tight:"> + ref<Tight::Root>) |
             (lit<"adjacent:"> + ref<Adjacent::Root>) |
             (lit<"attachedcall:"> + ref<AttachedCall::Root>) |
             (lit<"attachedcallshared:"> + ref<AttachedCallShared::Root>) |
             (lit<"attachedcallcalled:"> + ref<AttachedCallCalled::Root>) |
             (lit<"closers:"> + ref<Closers::Root>) |
             (lit<"longstring:"> + ref<LongString::Root>) |
             (lit<"splitline:"> + ref<Split::Line>) |
             (lit<"split:"> + ref<Split::Root>) |
             (lit<"callerlonger:"> + ref<CallerLonger::Root>) |
             (lit<"callermany:"> + ref<CallerMany::Root>) |
             (lit<"uptotwo:"> + ref<UpToTwo::Root>) |
             (lit<"twotokens:"> + ref<TwoTokens::Root>) |
             (lit<"twotokensswapped:"> + ref<TwoTokensSwapped::Root>) |
             (lit<"keywordorname:"> + ref<KeywordOrName::Root>) |
             (lit<"partsorname:"> + ref<PartsOrName::Root>) |
             (lit<"lineend:"> + ref<LineEnd::Root>) |
             (lit<"impliedpair:"> + ref<ImpliedPair::Root>) |
             (lit<"calls:"> + ref<Calls::Root>) |
             (lit<"runs:"> + ref<Runs::Root>) |
             (lit<"membercalls:"> + ref<MemberCalls::Root>) |
             (lit<"optionalmembers:"> + ref<OptionalMembers::Root>) |
             (lit<"closedhead:"> + ref<ClosedHead::Root>) |
             (lit<"sharedhead:"> + ref<SharedHead::Root>) |
             (lit<"sharedtags:"> + ref<SharedTags::Root>) |
             (lit<"faultedges:"> + ref<FaultEdges::Root>) |
             (lit<"namedahead:"> + ref<NamedAhead::Root>) |
             (lit<"insertedahead:"> + ref<InsertedAhead::Root>) |
             (lit<"braced:"> + ref<Braced::Root>) |
             (lit<"slots:"> + ref<Slots::Root>) |
             (lit<"headed:"> + ref<Headed::Root>) |
             (lit<"scripted:"> + ref<Scripted::Root>) |
             (lit<"islands:"> + ref<Islands::Root>) |
             (lit<"markedlist:"> + ref<MarkedList::Root>) |
             (lit<"furtherarms:"> + ref<FurtherArms::Root>) |
             (lit<"spelt:"> + ref<Spelt::Root>) |
             (lit<"commaed:"> + ref<Commaed::Root>) |
             (lit<"counting:"> + ref<Counting::Root>) |
             (lit<"blanks:"> + ref<Blanks::Root>) |
             (lit<"postfixed:"> + ref<Postfixed::Root>) |
             (lit<"longrun:"> + ref<LongRun::Root>) |
             (lit<"divided:"> + skip(ignore<Divided::WS>,
                                     hide<Divided::COMMENT>,
                                     ref<Divided::Root> + eof)) |
             (lit<"stars:"> + ref<Stars::Root>) |
             (lit<"deferred:"> + ref<Deferred::Root>) |
             (lit<"tiedrun:"> + ref<TiedRun::Root>) |
             (lit<"longtexts:"> +
              skip(ignore<LongTexts::WS>, hide<>, ref<LongTexts::Root> + eof)) |
             (lit<"linebreaks:"> + skip(ignore<LineBreaks::WS>,
                                        hide<LineBreaks::NOTE>,
                                        ref<LineBreaks::Root> + eof)) |
             (lit<"starlines:"> + ref<Stars::Lines>) |
             (lit<"misspeltstars:"> + ref<MisspeltStars::Root>) |
             (lit<"apart:"> + ref<Apart::Root>) |
             (lit<"convergedarms:"> + ref<ConvergedArms::Root>) |
             (lit<"keywordnames:"> + ref<KeywordNames::Root>) |
             (lit<"members:"> + ref<Members::Root>) |
             (lit<"ambiguouslist:"> + ref<AmbiguousList::Root>) |
             (lit<"recalled:"> + ref<Recalled::Root>) |
             (lit<"passedremark:"> + ref<PassedRemark::Root>) |
             (lit<"oneortwo:"> + ref<OneOrTwo::Root>) |
             (lit<"signbetween:"> + ref<SignBetween::Root>) |
             (lit<"signtested:"> + ref<SignTested::Root>) |
             (lit<"markedword:"> + ref<MarkedWord::Root>) |
             (lit<"callorlabel:"> + ref<CallOrLabel::Root>) |
             (lit<"cutmark:"> + ref<CutMark::Root>) |
             (lit<"sharedmark:"> + skip(ignore<SharedMark::WS>, hide<>,
                                        ref<SharedMark::Root> + eof)) |
             (lit<"ways:"> + ref<Ways::Root>) |
             (lit<"forkedchain:"> + ref<ForkedChain::Root>) |
             (lit<"levels:"> + ref<Levels::Root>) |
             (lit<"refusedlevels:"> + ref<RefusedLevels::Root>) |
             (lit<"alikelevels:"> + ref<AlikeLevels::Root>) |
             (lit<"braces:"> + ref<Braces::Root>) |
             (lit<"tworeaders:"> + ref<TwoReaders::Root>) |
             (lit<"onereader:"> + ref<OneReader::Root>) |
             (lit<"endings:"> + ref<Endings::Root>) |
             (lit<"qualified:"> + ref<Qualified::Root>) |
             (lit<"behind:"> + ref<Behind::Root>) |
             (lit<"chain:"> + ref<Chain::Root>) |
             (lit<"regrouped:"> + ref<Regrouped::Root>) |
             (lit<"unboundedname:"> + ref<UnboundedName::Root>) |
             (lit<"endedahead:"> + ref<EndedAhead::Root>) |
             (lit<"blocks:"> + ref<Blocks::Statement>) |
             (lit<"keywordtrivia:"> + skip(ignore<KeywordTrivia::WS>,
                                           hide<KeywordTrivia::NOTE>,
                                           ref<KeywordTrivia::Root> + eof)) |
             (lit<"marked:"> + skip(ignore<Marked::WS>, hide<Marked::NOTE>,
                                    ref<Marked::Root> + eof)) |
             (lit<"literaltrivia:"> + skip(ignore<LiteralTrivia::WS>,
                                           hide<LiteralTrivia::NOTE>,
                                           ref<LiteralTrivia::Root> + eof)) |
             (lit<"conditionedtrivia:"> +
              skip(ignore<ConditionedTrivia::WS>, hide<ConditionedTrivia::NOTE>,
                   ref<ConditionedTrivia::Root> + eof)) |
             (lit<"fallbackkeyword:"> +
              skip(ignore<FallbackKeyword::WS, FallbackKeyword::COMMENT>,
                   hide<>, ref<FallbackKeyword::Root> + eof)) |
             (lit<"guardedliteral:"> + skip(ignore<GuardedLiteral::WS>,
                                            hide<GuardedLiteral::NOTE>,
                                            ref<GuardedLiteral::Root> + eof)) |
             (lit<"expectedkeyword:"> +
              skip(ignore<ExpectedKeyword::WS>, hide<ExpectedKeyword::REMARK>,
                   ref<ExpectedKeyword::Root> + eof)) |
             (lit<"foldedkeyword:"> + skip(ignore<FoldedKeyword::WS>,
                                           hide<FoldedKeyword::REMARK>,
                                           ref<FoldedKeyword::Root> + eof)) |
             (lit<"narrowedcondition:"> +
              skip(ignore<NarrowedCondition::WS, NarrowedCondition::NOTE>,
                   hide<>, ref<NarrowedCondition::Root> + eof)) |
             (lit<"say:"> +
              skip(ignore<Quotes::WS>, hide<>, ref<Quotes::Root> + eof)) |
             ref<tcondcontract::Suite::Root>> {};
  using entry = Root;
  using ignored = WS;
};

}  // namespace tconformance
