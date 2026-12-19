#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "cursiv/grammar/Conversion.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
// What a condition in a rule tests: the token the lexer
// chooses among the terminals the parser can take there. Each shape stands
// behind its own opening word.

namespace tcondcontract {

struct Doc : cursiv::Extends<cursiv::AstNode> {};
struct Sum : cursiv::Extends<cursiv::AstNode> {
  string name;
  Sum* left{};
  string_view op;
  Sum* right{};
};
struct Holder : cursiv::Extends<cursiv::AstNode> {
  string name;
  Sum* sum{};
};

inline std::string tagged(std::string_view text, char tag) {
  return std::string{tag, ':'} + std::string(text);
}
inline constexpr auto id_text = [](std::string_view t) {
  return tagged(t, 'I');
};
inline constexpr auto name_text = [](std::string_view t) {
  return tagged(t, 'N');
};

struct Main : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<as<id_text>(some(cr<"a-zA-Z">))> {};
  struct NAME : terminal<as<name_text>(some(cr<"a-zA-Z">))> {};
  // An operand that opens on a condition, called alone and through an infix.
  struct Operand : rule<create<Sum>(!lit<"->"> + option(lit<"-">) +
                                    assign<&Sum::name>(ref<ID>))> {};
  struct Climb : infix<Operand, Sum, left(lit<"+">)> {};
  struct LOW : terminal<some(cr<"a-z">)> {};
  struct REST : terminal<some(any)> {};
  struct CLOSER : terminal<cr<"})">> {};
  // Named only by the region of a condition.
  struct USCORE : terminal<some(cr<"_">)> {};
  struct ATERM : terminal<&lit<"a"> + ref<NAME>> {};
  struct Pair : rule<lit<"a"> + lit<"b">> {};
  struct Nested : rule<lit<"["> + option(ref<Nested>) + lit<"]">> {};
  struct Root
      : rule<create<Holder>(
                 (kw<"spec1"> + &(ref<ID> + lit<"b">)+ref<ID> + lit<"b">) |
                 (kw<"spec2"> + !kw<"AS"> + ref<ID>) |
                 (kw<"spec3"> + !lit<"let"> + ref<ID>) |
                 (kw<"spec4"> + !lit<"<"> + lit<"<<">) |
                 (kw<"tokand"> + &lit<"<"> + lit<"<<">) |
                 (kw<"tokandnot"> + &!lit<"<"> + lit<"<<">) |
                 (kw<"tokphrase"> + &(lit<"<"> + lit<"<">)+lit<"<<">) |
                 (kw<"tokwhole"> + &lit<"<<"> + lit<"<<">) |
                 (kw<"tokchoice"> + !(lit<"<"> | lit<"x">)+lit<"<<">) |
                 (kw<"condskip"> +
                  &skip(ignore<USCORE>, hide<>, lit<"x"> + lit<"y">) +
                  lit<"x"> + many(lit<"_">) + lit<"y">) |
                 (kw<"joined"> + !lit<"=="> + lit<"="> + lit<"=">) |
                 (kw<"head"> + &lit<"a"> + assign<&Holder::name>(ref<NAME>)) |
                 (kw<"inside"> + ref<ATERM>) |
                 (kw<"same"> + &ref<LOW> + assign<&Holder::name>(ref<NAME>)) |
                 (kw<"other"> + !ref<LOW> + assign<&Holder::name>(ref<NAME>)) |
                 (kw<"word"> + &ref<ID> + kw<"if">) |
                 (kw<"notword"> + !ref<ID> + kw<"if">) |
                 (kw<"litword"> + &ref<ID> + lit<"if">) |
                 (kw<"litnotword"> + !ref<ID> + lit<"if">) |
                 (kw<"notif"> + !kw<"if"> + assign<&Holder::name>(ref<ID>)) |
                 (kw<"argv"> + &kw<"ARGV"> + assign<&Holder::name>(ref<ID>)) |
                 (kw<"first"> + lit<"a"> + &lit<"b"> + lit<"bc">) |
                 (kw<"phrase"> + &(lit<"a"> + lit<"b">)+lit<"a"> + lit<"bc">) |
                 (kw<"made"> + !(lit<"ab"> + lit<"x">)+lit<"a"> + lit<"b">) |
                 (kw<"blank"> + !lit<" a"> + assign<&Holder::name>(ref<ID>)) |
                 (kw<"closea"> + &cr<"})"> + lit<"}">) |
                 (kw<"closeb"> + &ref<CLOSER> + lit<"}">) |
                 (kw<"opener"> + !cr<"{[("> + lit<"(">) |
                 (kw<"nest"> +
                  &(lit<"x"> + ((ref<ID> + lit<":">) | (kw<"if"> + lit<"(">))) +
                  lit<"x"> + ref<REST>) |
                 (kw<"shared"> +
                  ((&ref<ID> + assign<&Holder::name>(ref<ID>)) |
                   (!kw<"if"> + assign<&Holder::name>(ref<ID>)))) |
                 (kw<"sharedkw"> +
                  ((&ref<ID> + assign<&Holder::name>(ref<ID>)) |
                   (!kw<"if"> + assign<&Holder::name>(ref<ID>)) |
                   (kw<"if"> + lit<"(">))) |
                 (kw<"real"> + &kw<"if"> + lit<"if"> + lit<"x">) |
                 (lit<"absorb:"> + &lit<"x"> + ref<REST>) |
                 (lit<"absorbnot:"> + !lit<"x"> + ref<REST>) |
                 (lit<"eat:"> + &lit<"b"> + some(any)) |
                 (lit<"eatkw:"> + &kw<"b"> + some(any)) |
                 (lit<"eatnot:"> + !lit<"b"> + some(any)) |
                 (kw<"commit"> + many(commit(lit<"<">, lit<"x">)) + lit<"<<">) |
                 (kw<"run"> + many(commit(ref<ID>, lit<":"> + ref<ID>)) +
                  kw<"end">) |
                 (kw<"paren"> + many(commit(cr<"(">, lit<"x">)) + lit<"(">) |
                 (kw<"sepend"> +
                  many(commit(ref<ID>, lit<":"> + any), lit<",">) + lit<","> +
                  kw<"end">) |
                 (kw<"seplist"> +
                  many(commit(ref<ID>, lit<":"> + any), lit<",">) +
                  option(lit<","> + kw<"end">)) |
                 (kw<"stopc"> + many(commit(lit<"x"> + lit<"a">, lit<"!">)) +
                  lit<"x"> + lit<"ab">) |
                 (kw<"stope"> + many(lit<"x"> + lit<"a"> + lit<"!">) +
                  !(lit<"x"> + lit<"a">)+lit<"x"> + lit<"ab">) |
                 (kw<"nullableprefix"> +
                  option(commit(many(lit<"~">) + lit<"{">, lit<"}">)) +
                  lit<"x">) |
                 (kw<"pair"> + &ref<Pair> + lit<"a"> + lit<"b">) |
                 (kw<"notpair"> + !ref<Pair> +
                  (lit<"!"> | lit<"ab"> | (lit<"a"> + (lit<"c"> | lit<"b">)))) |
                 (kw<"nested"> + (!(ref<Nested> + lit<"!">)) +
                  many(lit<"["> | lit<"]">) + lit<"!">) |
                 (kw<"expand"> + many(lit<"<"> + lit<"x">) + !lit<"<"> +
                  lit<"<<">) |
                 (kw<"arrow"> + lit<"->">) |
                 (kw<"direct"> + (assign<&Holder::sum>(ref<Operand>) |
                                  (lit<"-"> + lit<">">))) |
                 (kw<"climbed"> +
                  (assign<&Holder::sum>(ref<Climb>) | (lit<"-"> + lit<">">)))) +
             eof> {};
  using entry = Root;
  using ignored = WS;
};

struct Own : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct LOW : terminal<as<int>(some(cr<"a-z">))> {};
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct Root
      : rule<create<Holder>(&ref<LOW> + assign<&Holder::name>(ref<NAME>)) +
             eof> {};
  using entry = Root;
  using ignored = WS;
};

struct Spelled : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  struct Block : rule<lit<"{"> + many(ref<Stmt>) + lit<"}">> {};
  struct Name : rule<ref<ID> + implied(lit<";">, &cr<"}"> | eof)> {};
  struct Stmt : rule<ref<Block> | ref<Name>> {};
  struct Root : rule<create<Doc>(many(ref<Stmt>))> {};
  using entry = Root;
  using ignored = WS;
};

struct Classed : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  struct Block : rule<lit<"{"> + many(ref<Stmt>) + cr<"}">> {};
  struct Name : rule<ref<ID> + implied(lit<";">, &cr<"}"> | eof)> {};
  struct Stmt : rule<ref<Block> | ref<Name>> {};
  struct Root : rule<create<Doc>(many(ref<Stmt>))> {};
  using entry = Root;
  using ignored = WS;
};

struct Remark : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct REMARK : terminal<ikw<"REM"> + many(cr<R"(^\n)">)> {};
  struct X : terminal<lit<"x">> {};
  struct Root : rule<create<Doc>((lit<"@"> + &kw<"REM"> + ref<X>) |
                                 (lit<"%"> + !kw<"REM"> + ref<X>)) +
                     eof> {};
  using entry = Root;
  using ignored = WS;
  using hidden = REMARK;
};

struct Tie : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Root
      : rule<create<Doc>((&lit<"if"> + kw<"if">) | (lit<"if"> + lit<";">)) +
             eof> {};
  using entry = Root;
  using ignored = WS;
};

// A spelling only a condition names, where a pattern reads the same text
// and an empty list may come first.
struct Named : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct RUN : terminal<some(cr<"-=">)> {};
  struct Mark : rule<&lit<"-", !cr<"=">> + ref<RUN> + lit<"b">> {};
  struct Unit : rule<ref<Mark> | ref<RUN>> {};
  struct Root
      : rule<create<Doc>((many(ref<Unit>) + lit<"!">) | some(ref<Unit>)) +
             eof> {};
  // The same condition behind an option that may read the pattern first.
  struct Led
      : rule<create<Doc>(option(ref<RUN> + lit<":">) + ref<Mark>) + eof> {};
  // The same condition at the end of a rule, behind a rule of two words that
  // another alternative reads before the pattern.
  struct Pair : rule<create<Doc>(lit<"x"> + lit<"y">)> {};
  struct Kept : rule<lit<"k"> + ref<Pair> + &lit<"-", !cr<"=">>> {};
  struct Held : rule<((ref<Kept> + ref<RUN> + lit<"b">) |
                      create<Doc>(lit<"k"> + lit<"x"> + lit<"y"> + ref<RUN> +
                                  lit<"c">)) +
                     eof> {};
  // The two words behind a rule that may read one more: the state between
  // reads no pattern.
  struct Wrapped : rule<ref<Pair> + option(lit<"q">)> {};
  struct KeptWrapped : rule<lit<"k"> + ref<Wrapped> + &lit<"-", !cr<"=">>> {};
  struct HeldWrapped : rule<((ref<KeptWrapped> + ref<RUN> + lit<"b">) |
                             create<Doc>(lit<"k"> + lit<"x"> + lit<"y"> +
                                         ref<RUN> + lit<"c">)) +
                            eof> {};
  using entry = Root;
  using ignored = WS;
};

// A statement ends at `;` or at the end of the text: a string is lexed only
// where one may come, not where the end of the text must.
struct Quote : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct STR : terminal<lit<"'"> + many(cr<R"(^'\r\n)">) + lit<"'">> {};
  struct Expr : rule<(ref<ID> | ref<STR>)+many(lit<"'">)> {};
  struct Stmt : rule<(ref<Expr> + lit<";">) | (ref<Expr> + eof)> {};
  struct Root : rule<create<Doc>(many(ref<Stmt>))> {};
  using entry = Root;
  using ignored = WS;
};

// A statement ends at `;`, or before the `}` that closes its block: before
// the `while` of a `do`, only a `;` ends it.
struct Doing : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Expr;
  static constexpr auto ends = some(lit<";">);
  static constexpr auto sep = ends | &lit<"}">;
  struct NUM : terminal<some(d)> {};
  struct Primary
      : rule<ref<ID> | ref<NUM> | (lit<"("> + ref<Expr> + lit<")">)> {};
  struct Expr : rule<ref<Primary> +
                     many((lit<"+"> | lit<"-"> | lit<"*"> | lit<"/"> |
                           lit<"<"> | lit<">"> | lit<"=">)+ref<Primary>)> {};
  struct Stmt : rule<(lit<"{"> + many(ref<Stmt>) + lit<"}">) |
                     (kw<"do"> + ref<Stmt> + option(ends) + kw<"while"> +
                      lit<"("> + ref<Expr> + lit<")"> + sep) |
                     (ref<Expr> + sep)> {};
  struct Root : rule<create<Doc>(many(ref<Stmt>))> {};
  using entry = Root;
  using ignored = WS;
};

// A name the text spells `record` stands for that word where a test names it.
struct Worded : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Word : rule<&lit<"record"> + ref<ID>> {};
  struct Decl : rule<kw<"local"> + ref<ID> + lit<"="> + ref<Word> + lit<"{"> +
                     lit<"}">> {};
  struct Root : rule<create<Doc>(many(ref<Decl>))> {};
  using entry = Root;
  using ignored = WS;
};

// An item ends before the next one or before the `<` `/` that closes its list.
struct Listed : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto close = lit<"<"> + lit<"/">;
  struct Item : rule<lit<"*"> + many(ref<ID>) + &(lit<"*"> | close)> {};
  struct List : rule<lit<"<"> + ref<ID> + lit<">"> + many(ref<Item>) + close +
                     ref<ID> + lit<">">> {};
  struct Root : rule<create<Doc>(many(ref<List>))> {};
  using entry = Root;
  using ignored = WS;
};

// A name ends where no `(` and a word follow it. After `a:` the keyword `is`
// follows it, after `b:` a word that may spell `is`, after `c:` `(` `)`.
struct Trailing : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Name : rule<lit<"<"> + ref<ID> + lit<">"> + !(lit<"("> + ref<ID>)> {};
  struct Root
      : rule<create<Doc>(many((lit<"a:"> + ref<Name> + kw<"is">) |
                              (lit<"b:"> + ref<Name> + ref<ID>) |
                              (lit<"c:"> + ref<Name> + lit<"("> + lit<")">)))> {
  };
  using entry = Root;
  using ignored = WS;
};

// An operand may end on a `!` that a `?` must follow, and nothing reads a `?`.
struct Stranded : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<lit<"#">> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Name : rule<create<Sum>(assign<&Sum::name>(ref<ID>))> {};
  struct Operand : rule<ref<Name> | (ref<Name> + lit<"!"> + &lit<"?">)> {};
  struct Climb : infix<Operand, Sum, left(lit<"+">)> {};
  struct Root : rule<create<Holder>(assign<&Holder::sum>(ref<Climb>))> {};
  using entry = Root;
  using ignored = WS;
  using hidden = NOTE;
};

}  // namespace tcondcontract

// A template tail opens on `}`, as a block's end does: it is lexed only
// where a template continuation can stand, so an implied `;` before `}` is
// never read as the start of a tail that ends on a later line.

namespace ttemplatetail {

struct Doc : cursiv::Extends<cursiv::AstNode> {};

struct Base : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct NUM : terminal<some(d)> {};
  struct TplHead : terminal<lit<"`"> + many(cr<"^`$">) + lit<"${">> {};
  struct TplTail : terminal<lit<"}"> + many(cr<"^`">) + lit<"`">> {};
  struct Expr;
  struct Template : rule<ref<TplHead> + ref<Expr> + ref<TplTail>> {};
  struct Expr : rule<(ref<ID> + lit<"="> + ref<Expr>) | ref<Template> |
                     ref<ID> | ref<NUM>> {};
  struct Stmt : rule<ref<Expr> + implied(lit<";">, &lit<"}"> | eof)> {};
  struct Fn
      : rule<kw<"function"> + ref<ID> + lit<"{"> + many(ref<Stmt>) + lit<"}">> {
  };
  struct Root : rule<create<Doc>(many(ref<Fn>)) + eof> {};
  using entry = Root;
  using ignored = WS;
};
}  // namespace ttemplatetail

namespace tcondcontract {
struct Suite : Main {
  // These three forms keep their original start-of-input and gap conditions.
  struct Root
      : rule<ref<Main::Root> | ref<Own::Root> | ref<ttemplatetail::Base::Root> |
             (lit<"spelled:"> + ref<Spelled::Root>) |
             (lit<"classed:"> + ref<Classed::Root>) |
             (lit<"tie:"> + ref<Tie::Root>) |
             (lit<"named:"> + ref<Named::Root>) |
             (lit<"led:"> + ref<Named::Led>) |
             (lit<"held:"> + ref<Named::Held>) |
             (lit<"wrapped:"> + ref<Named::HeldWrapped>) |
             (lit<"quote:"> + ref<Quote::Root>) |
             (lit<"doing:"> + ref<Doing::Root>) |
             (lit<"worded:"> + ref<Worded::Root>) |
             (lit<"listed:"> + ref<Listed::Root>) |
             (lit<"trailing:"> + ref<Trailing::Root>) |
             (lit<"stranded:"> + skip(ignore<Stranded::WS>,
                                      hide<Stranded::NOTE>,
                                      ref<Stranded::Root> + eof)) |
             skip(ignore<Remark::WS>, hide<Remark::REMARK>,
                  ref<Remark::Root> + eof)> {};
  using entry = Root;
};
}  // namespace tcondcontract
