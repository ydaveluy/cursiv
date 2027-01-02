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
struct Names : cursiv::Extends<cursiv::AstNode> {
  vector<cursiv::AstNode*> of;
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
  // A name that `Test` refuses may be an `a` then a name.
  template <auto Test>
  static constexpr auto split =
      assign<&Holder::sum>(ref<Climb>) + option(lit<"a"> + ref<ID>) +
      option(Test + assign<&Holder::name>(ref<ID>));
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
                 (kw<"given"> + &(lit<"ab"> + lit<"x">)+lit<"a"> + lit<"bx">) |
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
                 (kw<"arrow"> + lit<"->">) | (kw<"split"> + split<!lit<"ab">>) |
                 (kw<"splittext"> + split<!(lit<"ab"> + eof)>) |
                 (kw<"direct"> + (assign<&Holder::sum>(ref<Operand>) |
                                  (lit<"-"> + lit<">">))) |
                 (kw<"climbed"> +
                  (assign<&Holder::sum>(ref<Climb>) | (lit<"-"> + lit<">">)))) +
             eof> {};
};

struct Own : cursiv::GrammarSpec {
  struct LOW : terminal<as<int>(some(cr<"a-z">))> {};
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct Root
      : rule<create<Holder>(&ref<LOW> + assign<&Holder::name>(ref<NAME>)) +
             eof> {};
};

struct Spelled : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  struct Block : rule<lit<"{"> + many(ref<Stmt>) + lit<"}">> {};
  struct Name : rule<ref<ID> + implied(lit<";">, &cr<"}"> | eof)> {};
  struct Stmt : rule<ref<Block> | ref<Name>> {};
  struct Root : rule<create<Doc>(many(ref<Stmt>))> {};
};

struct Classed : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  struct Block : rule<lit<"{"> + many(ref<Stmt>) + cr<"}">> {};
  struct Name : rule<ref<ID> + implied(lit<";">, &cr<"}"> | eof)> {};
  struct Stmt : rule<ref<Block> | ref<Name>> {};
  struct Root : rule<create<Doc>(many(ref<Stmt>))> {};
};

struct Remark : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct REMARK : terminal<ikw<"REM"> + many(cr<R"(^\n)">)> {};
  struct X : terminal<lit<"x">> {};
  struct Root : rule<create<Doc>((lit<"@"> + &kw<"REM"> + ref<X>) |
                                 (lit<"%"> + !kw<"REM"> + ref<X>)) +
                     eof> {};
};

struct Tie : cursiv::GrammarSpec {
  struct Root
      : rule<create<Doc>((&lit<"if"> + kw<"if">) | (lit<"if"> + lit<";">)) +
             eof> {};
};

// A spelling only a condition names, where a pattern reads the same text
// and an empty list may come first.
struct Named : cursiv::GrammarSpec {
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
};

// A statement ends at `;` or at the end of the text: a string is lexed only
// where one may come, not where the end of the text must.
struct Quote : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct STR : terminal<lit<"'"> + many(cr<R"(^'\r\n)">) + lit<"'">> {};
  struct Expr : rule<(ref<ID> | ref<STR>)+many(lit<"'">)> {};
  struct Stmt : rule<(ref<Expr> + lit<";">) | (ref<Expr> + eof)> {};
  struct Root : rule<create<Doc>(many(ref<Stmt>))> {};
};

// A statement ends at `;`, or before the `}` that closes its block: before
// the `while` of a `do`, only a `;` ends it.
struct Doing : cursiv::GrammarSpec {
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
};

// A name the text spells `record` stands for that word where a test names it.
struct Worded : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Word : rule<&lit<"record"> + ref<ID>> {};
  struct Decl : rule<kw<"local"> + ref<ID> + lit<"="> + ref<Word> + lit<"{"> +
                     lit<"}">> {};
  struct Root : rule<create<Doc>(many(ref<Decl>))> {};
};

// An item ends before the next one or before the `<` `/` that closes its list.
struct Listed : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto close = lit<"<"> + lit<"/">;
  struct Item : rule<lit<"*"> + many(ref<ID>) + &(lit<"*"> | close)> {};
  struct List : rule<lit<"<"> + ref<ID> + lit<">"> + many(ref<Item>) + close +
                     ref<ID> + lit<">">> {};
  struct Root : rule<create<Doc>(many(ref<List>))> {};
};

// A name ends where no `(` and a word follow it. After `a:` the keyword `is`
// follows it, after `b:` a word that may spell `is`, after `c:` `(` `)`.
struct Trailing : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Name : rule<lit<"<"> + ref<ID> + lit<">"> + !(lit<"("> + ref<ID>)> {};
  struct Root
      : rule<create<Doc>(many((lit<"a:"> + ref<Name> + kw<"is">) |
                              (lit<"b:"> + ref<Name> + ref<ID>) |
                              (lit<"c:"> + ref<Name> + lit<"("> + lit<")">)))> {
  };
};

// An item may stand anywhere, and where a condition that one or two words
// meet finds its first word.
struct Begun : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Item : rule<kw<"fun"> + ref<ID>> {};
  static constexpr auto begins = &(kw<"fun"> | (kw<"fun"> + kw<"interface">));
  struct Root : rule<create<Doc>(some(ref<Item> | (begins + ref<Item>)))> {};
};

// Two readings that parted on the first `c` meet at the `;`, where a condition
// is asked before they part again.
struct Parting : cursiv::GrammarSpec {
  struct Unit
      : rule<create<Sum>(lit<"c">) | create<Holder>(lit<"c"> + lit<"c">)> {};
  struct Units
      : rule<create<Names>(append<&Names::of>(ref<Unit>) + option(lit<"+">))> {
  };
  struct Asked : rule<create<Doc>(lit<";"> + &(lit<"a"> + lit<";">))> {};
  struct Tail : rule<create<Names>(lit<"x"> + append<&Names::of>(ref<Asked>))> {
  };
  static constexpr auto units = append<&Names::of>(ref<Units>);
  static constexpr auto tail = append<&Names::of>(ref<Tail>);
  struct Root
      : rule<create<Names>(
            (units + tail + (lit<"!"> | (lit<"a"> + lit<";">))) |
            (lit<"c"> + units + tail + (lit<"?"> | (lit<"a"> + lit<";">))))> {};
};

// Every way to cut a run of `c` in units asks the same condition at its end.
struct Paired : cursiv::GrammarSpec {
  struct Units : rule<create<Names>(append<&Names::of>(ref<Parting::Unit>) +
                                    option(append<&Names::of>(ref<Units>) +
                                           !(lit<";"> + lit<"b">)))> {};
  struct Root : rule<create<Names>(append<&Names::of>(ref<Units>) + lit<";"> +
                                   option(lit<"c">))> {};
};

// The word read after the name depends on the rule the name ends: `==` where
// it is refused, `=` where it is not known.
struct Reread : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Early : rule<create<Sum>(assign<&Sum::name>(ref<ID>))> {};
  struct Late : rule<create<Holder>(assign<&Holder::name>(ref<ID>))> {};
  struct Earlies : rule<create<Names>(some(append<&Names::of>(ref<Early>)))> {};
  struct Lates : rule<create<Names>(some(append<&Names::of>(ref<Late>)))> {};
  struct Root : rule<(ref<Earlies> + !lit<"=="> + some(lit<"=">)) |
                     (ref<Lates> + some(lit<"=">))> {};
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
};

// A mark opens on the line of the item before it: `[[` on a new line may
// stand for the `[` `[` that a name takes.
struct Marked : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Name
      : rule<create<Sum>(assign<&Sum::name>(ref<ID>) +
                         option(lit<"["> + lit<"["> + ref<ID> + lit<"]"> +
                                assign<&Sum::op>(lit<"]">)))> {};
  struct Mark : rule<create<Holder>(lit<"[["> + assign<&Holder::name>(ref<ID>) +
                                    lit<"]]">)> {};
  struct Item : rule<ref<Mark> | ref<Name>> {};
  struct Root
      : rule<create<Names>(
            append<&Names::of>(ref<Item>) +
            many((!gap::line + append<&Names::of>(ref<Mark>)) |
                 (gap::line + !lit<"[["> + append<&Names::of>(ref<Item>))) +
            lit<";">)> {};
};

// A word on the line of the `-` is read again as a letter, then what follows.
struct Lettered : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct LETTER : terminal<cr<"a-z">> {};
  struct Root
      : rule<create<Holder>(lit<"-"> +
                            option(gap::line + assign<&Holder::name>(ref<ID>)) +
                            ref<LETTER> + option(kw<"b">) + lit<";">)> {};
};

// A word on the line of the `-` is read again as the start of a `STARRED`.
struct Starred : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct STARRED : terminal<some(cr<"a-z">) + lit<":*">> {};
  struct Root
      : rule<create<Holder>(lit<"-"> +
                            option(gap::line + assign<&Holder::name>(ref<ID>)) +
                            ref<STARRED> + lit<";">)> {};
};
// A token that begins with a blank and the word after that blank are each
// refused in turn: neither is read a second time.
struct Spaced : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct SPACED : terminal<lit<" a">> {};
  struct Name : rule<create<Holder>(assign<&Holder::name>(ref<ID>))> {};
  struct Root : rule<create<Names>(lit<"-"> + append<&Names::of>(ref<Name>) +
                                   ((!(kw<"a"> + ref<ID>)+kw<"a">) |
                                    (!gap::none + ref<SPACED>) |
                                    (gap::line + ref<ID>)) +
                                   lit<";">)> {};
};

// `ab` stands before a `c`, unless both are one word a `c` follows.
struct Halved : cursiv::GrammarSpec {
  struct AB : terminal<cr<"a"> + cr<"b">> {};
  struct MARKED : terminal<cr<"a"> + cr<"b"> + option(lit<"!">)> {};
  struct ABC : terminal<cr<"a"> + cr<"b"> + cr<"c">> {};
  struct C : terminal<cr<"c">> {};
  struct Item : rule<create<Holder>(&(!(ref<ABC> + ref<C>)+ref<MARKED> +
                                      ref<C>)+assign<&Holder::name>(ref<AB>)) |
                     create<Sum>(assign<&Sum::name>(ref<C>))> {};
  struct Root : rule<create<Names>(many(append<&Names::of>(ref<Item>)))> {};
};

// The word in front of a mark is read by three terminals, one of which may take
// the mark.
struct Fronted : cursiv::GrammarSpec {
  struct WORD : terminal<some(w)> {};
  struct NAME : terminal<some(cr<"ab">)> {};
  struct MARKED : terminal<some(cr<"ab">) + option(lit<"!">)> {};
  struct Word : rule<create<Holder>(assign<&Holder::name>(ref<WORD>))> {};
  struct Item
      : rule<create<Holder>(assign<&Holder::name>(ref<NAME>)) |
             create<Sum>(!ref<MARKED> + assign<&Sum::name>(ref<WORD>))> {};
  struct Root
      : rule<create<Names>(&ref<MARKED> + append<&Names::of>(ref<Word>) +
                           (lit<"?"> | lit<"!">)) |
             (gap::none + ref<Item> + lit<"{">)> {};
};

// A clause begins with a name that three terminals read: a call, a name on its
// own or a label.
struct Clauses : cursiv::GrammarSpec {
  struct LABEL : terminal<lit<"a"> + many(cr<"ab">)> {};
  struct NAME : terminal<some(cr<"ab">)> {};
  struct KEY : terminal<some(cr<"a-c">)> {};
  struct Clause
      : rule<create<Holder>(assign<&Holder::name>(ref<KEY>) + lit<"("> +
                            lit<")">) |
             create<Sum>(!kw<"b"> +
                         &(ref<NAME> + lit<";">)+assign<&Sum::name>(ref<KEY>)) |
             create<Holder>(ref<LABEL> + lit<":"> +
                            assign<&Holder::name>(ref<LABEL>))> {};
  struct Root
      : rule<create<Names>(some(append<&Names::of>(ref<Clause>) + lit<";">))> {
  };
};

// A text of names and blanks may stand before a name, but not where a key
// begins it.
struct KeyedText : cursiv::GrammarSpec {
  struct KEY : terminal<some(cr<"b">)> {};
  struct TEXT : terminal<some(cr<" ab">)> {};
  struct NAME : terminal<some(cr<"ab">)> {};
  struct Root
      : rule<create<Holder>(!(ref<KEY> + ref<TEXT>)+option(ref<TEXT>) +
                            assign<&Holder::name>(ref<NAME>) + lit<";">)> {};
};

// A key is the start of a word: the condition before it reads the whole word.
struct KeyAhead : cursiv::GrammarSpec {
  struct KEY : terminal<some(cr<"b">)> {};
  struct WORD : terminal<some(cr<"bc">)> {};
  struct TAIL : terminal<some(cr<"ac">)> {};
  static constexpr auto end =
      append<&Names::of>(create<Holder>(assign<&Holder::name>(lit<"d">)));
  struct Root : rule<create<Names>(
                    some((end + option(&(ref<WORD> + ref<TAIL>)+ref<KEY>)) |
                         (option(&ref<TAIL> + ref<WORD>) + end)))> {};
};

// A word stands behind its first letter, which is no word of its own.
struct KeyedWord : cursiv::GrammarSpec {
  struct WORD : terminal<some(cr<"abc">)> {};
  struct OTHER : terminal<some(cr<"ac">)> {};
  struct Root : rule<create<Holder>(option(&lit<"b"> + ref<WORD>) +
                                    assign<&Holder::name>(lit<"d">)) |
                     create<Sum>(option(!ref<WORD> + ref<OTHER>) +
                                 assign<&Sum::name>(lit<"d">))> {};
};
struct AskedWord : cursiv::GrammarSpec {
  struct WORD : terminal<some(cr<"ab">)> {};
  struct START : terminal<some(cr<"ac">)> {};
  struct END : terminal<some(cr<"b">)> {};
  struct Root : rule<create<Holder>(!(ref<WORD> + lit<"b">)+ref<START> +
                                    assign<&Holder::name>(ref<END>)) |
                     create<Sum>(&(lit<"a"> +
                                   lit<"d">)+assign<&Sum::name>(ref<WORD>))> {};
};
struct WordAgain : cursiv::GrammarSpec {
  struct LEAD : terminal<some(cr<"ab">)> {};
  struct WORD : terminal<some(cr<"a">)> {};
  struct START : terminal<some(cr<"b">)> {};
  struct One : rule<create<Holder>(
                        &ref<LEAD> + ref<START> +
                        option(&ref<WORD> + assign<&Holder::name>(ref<WORD>))) |
                    create<Sum>(lit<"d"> + assign<&Sum::name>(ref<LEAD>))> {};
  struct Root : rule<create<Names>(some(append<&Names::of>(ref<One>)))> {};
};

// An alternative whose condition refuses a word is not asked again about the
// letter that begins it, wherever its condition stands.
struct Letters : cursiv::GrammarSpec {
  struct WORD : terminal<some(cr<"abc">)> {};
  struct OTHER : terminal<some(cr<"ac">)> {};
  struct Letter : rule<create<Sum>(assign<&Sum::name>(lit<"d">))> {};
  struct Before : rule<ref<Letter> + &lit<"b">> {};
  struct Ended : rule<create<Names>(
                     (append<&Names::of>(ref<Before>) + ref<WORD> + lit<"d">) |
                     (append<&Names::of>(ref<Letter>) + !ref<WORD> +
                      ref<OTHER> + lit<"d">))> {};
  struct Denied
      : rule<create<Holder>(!ref<WORD> + assign<&Holder::name>(lit<"b">) +
                            lit<"c"> + lit<"d">) |
             create<Sum>(&lit<"b"> + assign<&Sum::name>(ref<WORD>) +
                         lit<"d">)> {};
};

// The mark before a `c` tells which word follows it: the condition between
// them starts from the word that its own mark lets come.
struct Numbered : cursiv::GrammarSpec {
  struct WORD : terminal<some(cr<"cd">)> {};
  template <auto Test>
  struct Name : rule<create<Sum>(assign<&Sum::name>(lit<"c">) + Test)> {};
  template <auto Test>
  static constexpr auto marked = create<Names>(
      (lit<"1"> + append<&Names::of>(ref<Name<Test>>) + ref<WORD>) |
      (lit<"2"> + append<&Names::of>(ref<Name<Test>>) + lit<"cc"> + lit<"cc">));
  struct Pair : rule<marked<&(lit<"cc"> + lit<"cc">)>> {};
  struct NoWord : rule<marked<!(lit<"cc"> + ref<WORD>)>> {};
};

// A block that never closes is no token: the condition that reads one holds.
struct Unclosed : cursiv::GrammarSpec {
  struct BLOCK : terminal<lit<"{"> + many(ref<BLOCK> | cr<"^{}">) + lit<"}">> {
  };
  struct TAG : terminal<lit<"{"> + some(cr<"a-z">)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Root
      : rule<create<Sum>(&lit<"{x"> + assign<&Sum::name>(ref<TAG>) + lit<".">) |
             create<Holder>(!(ref<BLOCK> + lit<".">)+lit<"{"> +
                            assign<&Holder::name>(ref<ID>) + lit<";">)> {};
};

// Dashes stand apart from the name before them, as an item of their own, or
// else join it: two terminals read them.
struct Dashed : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct APART : terminal<some(cr<"-+">)> {};
  struct JOINED : terminal<lit<"-"> + many(lit<"-">)> {};
  struct Name : rule<create<Holder>(assign<&Holder::name>(ref<ID>))> {};
  struct Dash : rule<create<Holder>(assign<&Holder::name>(ref<APART>))> {};
  struct Left : rule<ref<Name> + !gap::none> {};
  struct Root
      : rule<create<Names>(
            ((append<&Names::of>(ref<Left>) + append<&Names::of>(ref<Dash>)) |
             (append<&Names::of>(ref<Name>) + ref<JOINED>)) +
            append<&Names::of>(ref<Name>) + lit<";">)> {};
};

// The first alternative tests a word as one terminal and reads it as another,
// which the others read too.
struct Sided : cursiv::GrammarSpec {
  struct WORD : terminal<some(cr<"a-z">)> {};
  struct DASHED : terminal<some(cr<"a-z-">)> {};
  struct ASKED : terminal<some(cr<"a-z">) + option(lit<"?">)> {};
  struct Marked
      : rule<create<Names>(&ref<WORD> + ref<DASHED> + lit<"!">) |
             create<Holder>(assign<&Holder::name>(ref<WORD>)) |
             create<Sum>(assign<&Sum::name>(ref<DASHED>) + lit<"!">)> {};
  struct Bare : rule<create<Names>(&ref<ASKED> + ref<WORD>) |
                     create<Holder>(assign<&Holder::name>(ref<ASKED>))> {};
};

// An item asks that the whole word is lower case, and the name beside it reads
// the start of any word.
struct Asked : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct LOWER : terminal<some(cr<"a-z">)> {};
  struct WORD : terminal<some(cr<"a-zA-Z">)> {};
  struct DASHED : terminal<some(cr<"a-z-">)> {};
  struct Item : rule<create<Names>(&ref<LOWER> + ref<WORD> + lit<"!">) |
                     create<Holder>(assign<&Holder::name>(ref<DASHED>))> {};
  struct Root : rule<create<Holder>(assign<&Holder::name>(ref<NAME>)) |
                     create<Names>(append<&Names::of>(ref<Item>))> {};
};

// The words of a pair may be read past the blank after them, and the `a` that
// ends the pair starts where a word would.
struct Stretched : cursiv::GrammarSpec {
  struct WORD : terminal<cr<"a-z"> + option(lit<" "> + cr<"a-z">)> {};
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct Word : rule<create<Holder>(assign<&Holder::name>(ref<WORD>))> {};
  struct Words : rule<create<Names>(append<&Names::of>(ref<Word>) +
                                    option(append<&Names::of>(ref<Word>)))> {};
  struct Root : rule<create<Names>(
                    lit<"-"> +
                    many(append<&Names::of>(ref<Words>) +
                         ((!gap::line + lit<"a">) | (gap::line + lit<"a">) |
                          (&ref<NAME> + lit<"a">))) +
                    lit<";">)> {};
};

// A `<` opens a flag where a `>` comes later on its line, else it compares.
struct Flagged : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct FLAG
      : terminal<lit<"<"> + some(cr<"a-z">) + &(many(cr<"^\n">) + lit<">">)> {};
  struct Item
      : rule<create<Holder>(assign<&Holder::name>(ref<FLAG> | ref<ID>)) |
             create<Sum>(assign<&Sum::op>(lit<"<"> | lit<">">))> {};
  struct Root : rule<create<Names>(some(append<&Names::of>(ref<Item>)))> {};
};

// `++` ends an expression on its line only: after a line it begins the next
// statement, past the implied `;`.
struct Lined : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Sums;
  struct Unary : rule<create<Sum>(assign<&Sum::name>(ref<ID>)) |
                      create<Sum>(assign<&Sum::op>(lit<"+"> | lit<"++">) +
                                  assign<&Sum::right>(ref<Unary>))> {};
  struct Ended : rule<ref<Sums>> {};
  struct Post : rule<create<Sum>(assign<&Sum::left>(ref<Ended>) + !gap::line +
                                 assign<&Sum::op>(lit<"++">))> {};
  struct Add : rule<create<Sum>(assign<&Sum::left>(ref<Sums>) +
                                assign<&Sum::op>(lit<"+">) +
                                assign<&Sum::right>(ref<Unary>))> {};
  struct Sums : rule<ref<Add> | ref<Post> | ref<Unary>> {};
  struct Stmt : rule<ref<Sums> + implied(lit<";">, gap::line | eof)> {};
  struct Root : rule<create<Names>(some(append<&Names::of>(ref<Stmt>)))> {};
};

// The word after a `d` may end its item, begin the next, or be the letter that
// a condition refuses before another word.
struct Linked : cursiv::GrammarSpec {
  struct AS : terminal<some(cr<"a">)> {};
  struct WORD : terminal<some(cr<"ac">)> {};
  struct Leaf : rule<create<Sum>(assign<&Sum::name>(lit<"d">))> {};
  struct Word : rule<create<Holder>(assign<&Holder::name>(ref<WORD>))> {};
  static constexpr auto leaf = append<&Names::of>(ref<Leaf>);
  static constexpr auto word = append<&Names::of>(ref<Word>);
  struct Marked : rule<create<Sum>(option(&(ref<AS> + lit<"d">)+lit<"c">) +
                                   assign<&Sum::left>(ref<Leaf>)) |
                       create<Names>(option(word) + leaf + word)> {};
  struct Lettered : rule<create<Sum>(!ref<AS> + assign<&Sum::op>(lit<"a">)) |
                         create<Names>(word + leaf + option(word))> {};
  struct Ended : rule<create<Names>(option(word) + leaf +
                                    option(!ref<WORD> + lit<"c">))> {};
  struct Root : rule<create<Names>(some(append<&Names::of>(ref<Marked>)))> {};
  struct Endings : rule<create<Names>(some(append<&Names::of>(ref<Ended>)))> {};
  struct Letters
      : rule<create<Names>(some(append<&Names::of>(ref<Lettered>)))> {};
};

// A condition refuses a text to its own alternative only: the one beside it
// reads that text otherwise.
struct Beside : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct WS : terminal<some(s)> {};
  static constexpr auto name = assign<&Holder::name>(lit<"b">);
  struct Choice
      : rule<create<Holder>(((!lit<"ab"> + lit<"+">) | lit<"a">)+name)> {};
  struct Optional
      : rule<create<Holder>(option(!lit<"ab"> + lit<"+">) + lit<"a"> + name)> {
  };
  struct Turns : rule<create<Holder>(many(!lit<"--"> + lit<"+">) +
                                     some(lit<"-">) + name)> {};
  struct Word
      : rule<create<Holder>(option(!ref<ID> + lit<"b">) + lit<"bc"> + name)> {};
  // `Test` holds on a name, and what follows may read it in parts.
  template <auto Test>
  struct Parts
      : rule<create<Holder>(
            (Test + (!lit<"ab"> + ref<ID> | lit<"a"> + name) + lit<"(">) |
            (lit<"a"> + lit<"x">))> {};
  struct Named
      : rule<create<Holder>(option(&ref<ID> + lit<"bc">) + some(lit<"b">))> {};
  struct Both : rule<create<Holder>(option((&ref<ID> + lit<"-">) | name) +
                                    !lit<"ba"> + ref<ID>)> {};
  // A refusal holds first in a condition, and first in a scope.
  struct Refusing : rule<create<Holder>(
                        &(!lit<"ab"> + lit<"a"> + lit<"b">)+lit<"a"> + name)> {
  };
  struct Unended : rule<create<Holder>(lit<"a"> + tight(!eof + name))> {};
  // A condition may start with a repetition and end with the text.
  struct ToEnd : rule<create<Holder>(ref<ID> + &(many(lit<";">) + eof) +
                                     many(lit<";"> | ref<ID>))> {};
  struct NotToEnd
      : rule<create<Holder>(!(many(lit<"a">) + eof) + some(ref<ID>))> {};
  // A name may follow: a word only the condition names inserts nothing.
  struct Implying
      : rule<create<Holder>((ref<ID> + option(ref<ID> + lit<"!">) +
                             implied(lit<";">, gap::line | &kw<"end"> | eof) +
                             option(name)) |
                            (lit<"-"> + kw<"end">))> {};
  // So where the same rule stands before that word elsewhere.
  struct Ended
      : rule<ref<ID> + option(ref<ID>) + implied(lit<";">, &kw<"end">)> {};
  struct ImplyingTwice
      : rule<create<Holder>((ref<Ended> + assign<&Holder::name>(ref<ID>)) |
                            (lit<"["> + some(ref<Ended>) + kw<"end">))> {};
  // A word the condition asks for is read in parts where it may not follow,
  // whatever follows the same rule elsewhere.
  struct BC : terminal<some(cr<"bc">)> {};
  struct Parted : rule<option(lit<"c"> + lit<"b">)> {};
  struct Wanted : rule<ref<Parted> + &(ref<BC> | lit<"x">)> {};
  struct WantedTwice
      : rule<create<Holder>((lit<"("> + ref<Wanted> + lit<"x">) |
                            (lit<"["> + ref<Wanted> + ref<BC>))> {};
  // What a refused token begins is not offered after the text before it.
  struct Pairing : rule<create<Holder>(!(ref<ID> + ref<ID>)+lit<"ab"> +
                                       option(lit<"ba"> | lit<"-">))> {};
  struct Joining
      : rule<create<Holder>(!lit<"+"> + !(lit<"+-"> | lit<"->">)+lit<"-"> +
                            (lit<">>"> | lit<"--">))> {};
};

// The text after a `d` ends the item where the next one begins with a mark a
// condition then refuses: the item is read again with that text.
struct Resumed : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct DASH : terminal<lit<"-">> {};
  struct LINK : terminal<through(lit<"-">, lit<"-">)> {};
  struct NINES : terminal<some(cr<"9">)> {};
  struct AS : terminal<some(cr<"a">)> {};
  struct WORD : terminal<some(cr<"ab">)> {};
  struct NUM : terminal<some(cr<"89">)> {};
  struct DASHED : terminal<lit<"-"> + some(cr<"a">)> {};
  struct DASHES : terminal<some(cr<R"(\-a)">)> {};
  struct OTHER : terminal<!kw<"a"> + some(cr<"ab">)> {};
  struct LAST : terminal<lit<"-"> + eof> {};
  struct Leaf : rule<create<Sum>(assign<&Sum::name>(lit<"d">))> {};
  static constexpr auto leaf = append<&Names::of>(ref<Leaf>);
  template <auto Mark, auto Test, auto Rest>
  struct Item
      : rule<create<Sum>(option(Mark) + assign<&Sum::left>(ref<Leaf>) + !Test) |
             create<Names>(leaf + Rest)> {};
  template <typename Of>
  struct List : rule<create<Names>(some(append<&Names::of>(ref<Of>)))> {};
  // A trivia stands before the token refused.
  using Dashed = List<Item<lit<"-a">, lit<"a">, ref<DASHED>>>;
  // The mark is told past its end.
  using Late =
      List<Item<lit<"a", &lit<"b">> + lit<"b">, ref<AS>, ref<AS> + lit<"b">>>;
  using Guarded = List<Item<lit<"a">, lit<"a">, ref<OTHER>>>;
  // The condition reads the text of the mark as another token.
  using Last = List<Item<ref<LAST>, (lit<"-"> + eof), ref<DASHES>>>;
  // The condition may read nothing.
  using Lined = List<Item<kw<"b">, (lit<"-"> | gap::line), ref<WORD>>>;
  using Blank = List<Item<kw<"b">, (option(lit<"-">) + gap::line), ref<WORD>>>;
  // A word one alternative reads as its own is a name for the other, whose
  // condition names it and holds.
  template <auto Own, auto Name>
  struct Contextual : rule<create<Sum>(assign<&Sum::left>(ref<Leaf>) + Own) |
                           create<Names>(leaf + Name)> {};
  static constexpr auto call = kw<"b"> + lit<"-">;
  static constexpr auto pair = kw<"b"> + ref<WORD>;
  using Called = List<Contextual<&call + call, !call + ref<WORD>>>;
  using Broken = List<
      Contextual<!gap::line + kw<"b">, ((!kw<"b">) | gap::line) + ref<WORD>>>;
  using Paired =
      List<Contextual<!pair + kw<"b">, &pair + ref<WORD> + ref<WORD>>>;
  // A trivia is read again, then a token whose text is another trivia.
  struct Tight
      : rule<create<Sum>(tight(assign<&Sum::left>(ref<Leaf>) + !lit<"--">)) |
             create<Names>(leaf + ref<NUM>)> {};
  struct Linked
      : rule<create<Names>(append<&Names::of>(ref<Tight>) + ref<DASHES>) |
             ref<Leaf>> {};
};

}  // namespace tcondcontract

// A template tail opens on `}`, as a block's end does: it is lexed only
// where a template continuation can stand, so an implied `;` before `}` is
// never read as the start of a tail that ends on a later line.

namespace ttemplatetail {

struct Doc : cursiv::Extends<cursiv::AstNode> {};

struct Base : cursiv::GrammarSpec {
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
             (lit<"begun:"> + ref<Begun::Root>) |
             (lit<"parting:"> + ref<Parting::Root>) |
             (lit<"paired:"> + ref<Paired::Root>) |
             (lit<"reread:"> + ref<Reread::Root>) |
             (lit<"stranded:"> + skip(ignore<Stranded::WS>,
                                      hide<Stranded::NOTE>,
                                      ref<Stranded::Root> + eof)) |
             (lit<"marked:"> + ref<Marked::Root>) |
             (lit<"lettered:"> + ref<Lettered::Root>) |
             (lit<"starred:"> + ref<Starred::Root>) |
             (lit<"spaced:"> + ref<Spaced::Root>) |
             (lit<"halved:"> + ref<Halved::Root>) |
             (lit<"fronted:"> + ref<Fronted::Root>) |
             (lit<"clauses:"> + ref<Clauses::Root>) |
             (lit<"keyedtext:"> + ref<KeyedText::Root>) |
             (lit<"keyahead:"> + ref<KeyAhead::Root>) |
             (lit<"keyedword:"> + ref<KeyedWord::Root>) |
             (lit<"askedword:"> + ref<AskedWord::Root>) |
             (lit<"ended:"> + ref<Letters::Ended>) |
             (lit<"denied:"> + ref<Letters::Denied>) |
             (lit<"numbered:"> + ref<Numbered::Pair>) |
             (lit<"noword:"> + ref<Numbered::NoWord>) |
             (lit<"unclosed:"> + ref<Unclosed::Root>) |
             (lit<"wordagain:"> + ref<WordAgain::Root>) |
             (lit<"dashed:"> + ref<Dashed::Root>) |
             (lit<"sided:"> + ref<Sided::Marked>) |
             (lit<"bare:"> + ref<Sided::Bare>) |
             (lit<"asked:"> + ref<Asked::Root>) |
             (lit<"stretched:"> + ref<Stretched::Root>) |
             (lit<"flagged:"> + ref<Flagged::Root>) |
             (lit<"lined:"> + ref<Lined::Root>) |
             (lit<"linked:"> + ref<Linked::Root>) |
             (lit<"letters:"> + ref<Linked::Letters>) |
             (lit<"finals:"> + ref<Linked::Endings>) |
             (lit<"choice:"> + ref<Beside::Choice>) |
             (lit<"signed:"> + ref<Beside::Optional>) |
             (lit<"turns:"> + ref<Beside::Turns>) |
             (lit<"word:"> + ref<Beside::Word>) |
             (lit<"parts:"> +
              ref<Beside::Parts<&(ref<Beside::ID> + lit<"(">)>>) |
             (lit<"partsone:"> + ref<Beside::Parts<&ref<Beside::ID>>>) |
             (lit<"partsnot:"> + ref<Beside::Parts<!lit<"cd">>>) |
             (lit<"onlynamed:"> + ref<Beside::Named>) |
             (lit<"bothrefuse:"> + ref<Beside::Both>) |
             (lit<"refusing:"> + ref<Beside::Refusing>) |
             (lit<"unended:"> + ref<Beside::Unended>) |
             (lit<"toend:"> + ref<Beside::ToEnd>) |
             (lit<"nottoend:"> + ref<Beside::NotToEnd>) |
             (lit<"implying:"> + ref<Beside::Implying>) |
             (lit<"implyingtwice:"> + ref<Beside::ImplyingTwice>) |
             (lit<"wantedtwice:"> + ref<Beside::WantedTwice>) |
             (lit<"pairing:"> + ref<Beside::Pairing>) |
             (lit<"joining:"> + ref<Beside::Joining>) |
             (lit<"dashes:"> + skip(ignore<Resumed::WS, Resumed::DASH>, hide<>,
                                    ref<Resumed::Dashed> + eof)) |
             (lit<"late:"> + ref<Resumed::Late>) |
             (lit<"guarded:"> + ref<Resumed::Guarded>) |
             (lit<"last:"> + ref<Resumed::Last>) |
             (lit<"called:"> + ref<Resumed::Called>) |
             (lit<"broken:"> + ref<Resumed::Broken>) |
             (lit<"twowords:"> + ref<Resumed::Paired>) |
             (lit<"onlines:"> + ref<Resumed::Lined>) |
             (lit<"voids:"> + ref<Resumed::Blank>) |
             (lit<"links:"> + skip(ignore<Resumed::LINK>, hide<Resumed::NINES>,
                                   ref<Resumed::List<Resumed::Linked>> + eof)) |
             skip(ignore<Remark::WS>, hide<Remark::REMARK>,
                  ref<Remark::Root> + eof)> {};
  using entry = Root;
};
}  // namespace tcondcontract
