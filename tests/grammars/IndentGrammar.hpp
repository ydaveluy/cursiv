#pragma once

// Blocks by indentation: a statement's suite opens on a deeper line and
// closes on a line back at an enclosing level, one dedent per level.

#include "cursiv/grammar/GrammarSpec.hpp"
#include "grammars/IndentAst.hpp"

namespace tindent {

struct Plain : cursiv::GrammarSpec {
  // A backslash continues the line: the next physical line starts no
  // logical one.
  struct WS : terminal<some(cr<R"( \t\f)">) | (lit<"\\"> + eol)> {};
  // A blank line ends no statement: it is absorbed, and a line of form feeds is
  // blank too. Declared before the trivia newline, so where a state reads both,
  // the byte ends the statement.
  struct NEWLINE : terminal<eol + many(many(cr<R"( \t\f)">) + eol)> {};
  struct NL : terminal<eol> {};
  // A backslash ending a comment is the comment's: the next line is a line.
  struct COMMENT : terminal<lit<"#"> + many(cr<R"(^\r\n)">)> {};
  struct INDENT : terminal<indent> {};
  struct DEDENT : terminal<dedent> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  // A bracketed list too: inside it the indentation says nothing and a
  // newline is a blank, the statement's own newline included.
  struct Item : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  struct Stmt : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) +
                    ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
                      some(append<&ast::Node::body>(ref<Stmt>)) + ref<DEDENT>) |
                     (lit<"["> + some(append<&ast::Node::body>(ref<Item>)) +
                      lit<"]"> + (ref<NEWLINE> | eof)) |
                     (ref<NEWLINE> | eof)))> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
  using entry = Root;
  using ignored = list<WS, NL>;
  using hidden = list<COMMENT>;
  static constexpr auto indent_open = lit<"[">;
  static constexpr auto indent_close = lit<"]">;
  using indent_newline = NEWLINE;
};

// The newline carries the lines of comments as it carries the blank ones, so
// the line the indentation reads is a line of content whatever a comment
// line's run says; a comment ends the statement it follows.
namespace folded {
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<R"( \t)">)> {};
  struct NEWLINE
      : terminal<eol +
                 many(many(cr<R"( \t)">) +
                      option(lit<"#"> + many(cr<R"(^\r\n)">)) + eol) +
                 option(some(cr<R"( \t)">) + eof)> {};
  struct COMMENT : terminal<lit<"#"> + many(cr<R"(^\r\n)">)> {};
  using INDENT = Plain::INDENT;
  using DEDENT = Plain::DEDENT;
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  struct Stmt : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) +
                    ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
                      some(append<&ast::Node::body>(ref<Stmt>)) + ref<DEDENT>) |
                     (ref<NEWLINE> | eof)))> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
  using entry = Root;
  using ignored = WS;
  using hidden = list<COMMENT>;
  using indent_newline = NEWLINE;
};
}  // namespace folded

namespace carried {
struct G : cursiv::GrammarSpec {
  struct NEWLINE : terminal<(lit<"\r\n"> + &lit<"b">) |
                            (lit<"\r"> + &lit<"c">) | (lit<"\n"> + &lit<"d">)> {
  };
  struct NOTE : terminal<through(lit<"/*">, lit<"*/">)> {};
  // The rules read the line's terminal under a scope that does not pass it.
  using ignored = NEWLINE;
  using hidden = NOTE;
  using indent_newline = NEWLINE;
  static constexpr auto indent_newline_in = ref<NOTE>;
  // Two levels whose operators a line end begins.
  struct Name : rule<create<ast::Node>(assign<&ast::Node::name>(lit<"x">))> {};
  struct Levels : infix<Name, ast::Binary,
                        levels(left(ref<NEWLINE> + lit<"d">),
                               left(ref<NEWLINE> + lit<"c">))> {};
  struct Root
      : rule<skip(ignore<>, hide<NOTE>,
                  (create<ast::Node>(lit<"a"> + ref<NEWLINE> + cr<"b-d">) |
                   (lit<"+"> + ref<Levels>) |
                   create<ast::Node>(lit<"?"> +
                                     &(ref<NEWLINE> + cr<"b-d">)+ref<NEWLINE> +
                                     cr<"b-d">)) +
                      eof)> {};
  using entry = Root;
};
}  // namespace carried

namespace repaired {
inline constexpr auto bracket = [](std::string_view) {
  return std::string_view("[");
};
// Three-byte delimiters can be re-read with two unchanged bytes and one
// typo. The following statement must still see its own newline and level.
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<R"( \t)">)> {};
  struct NEWLINE : terminal<eol> {};
  struct NL : terminal<eol> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  struct Item : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  struct Stmt : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) +
                    ((lit<":"> + ref<NEWLINE> + indent +
                      some(append<&ast::Node::body>(ref<Stmt>)) + dedent) |
                     (lit<"[[["> + some(append<&ast::Node::body>(ref<Item>)) +
                      lit<"]]]"> + (ref<NEWLINE> | eof)) |
                     (ref<NEWLINE> | eof)))> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
  // Behind `$`, indentation tokens that convert what they read: the indent
  // spells a bracket in the text of a data rule, the dedent counts one.
  struct OPEN : terminal<as<bracket>(indent)> {};
  struct CLOSE : terminal<as<std::int64_t{1}>(dedent)> {};
  struct Head : rule<ref<OPEN> + ref<ID>> {};
  struct Converted
      : rule<create<ast::Counted>(
            lit<"$"> + ref<NEWLINE> + assign<&ast::Node::name>(ref<Head>) +
            ref<NEWLINE> + assign<&ast::Counted::dedents>(ref<CLOSE>))> {};
  struct Alternative
      : rule<((lit<"|"> + assign<&ast::Node::name>(ref<ID>)) |
              (assign<&ast::Node::name>(ref<ID>) + lit<"("> + lit<")">)) +
             ref<NEWLINE>> {};
  struct Definition
      : rule<assign<&ast::Node::name>(ref<ID>) + lit<":"> + ref<NEWLINE> +
             indent + some(append<&ast::Node::body>(ref<Alternative>)) +
             dedent> {};
  struct Case
      : rule<ref<Root> | ref<Converted> |
             create<ast::Node>(lit<"%rules"> + ref<NEWLINE> +
                               some(append<&ast::Node::body>(ref<Definition>)) +
                               eof)> {};
  using entry = Case;
  using ignored = list<WS, NL>;
  static constexpr auto indent_open = lit<"[[[">;
  static constexpr auto indent_close = lit<"]]]">;
  using indent_newline = NEWLINE;
};
}  // namespace repaired

// Suites of names, and a last line whose newline the end of input stands for.
// Behind their own opening keyword, suites of keywords: the caret on a suite's
// first line stands attached to the indent's run, which no lexer reads.
namespace synthetic {
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<R"( \t)">)> {};
  struct NEWLINE : terminal<eol + many(many(cr<R"( \t)">) + eol)> {};
  struct COMMENT : terminal<lit<"#"> + many(cr<R"(^\r\n)">)> {};
  using INDENT = Plain::INDENT;
  using DEDENT = Plain::DEDENT;
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Stmt;
  struct Stmt : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) +
                    ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
                      some(append<&ast::Node::body>(ref<Stmt>)) + ref<DEDENT>) |
                     ref<NEWLINE> | eof))> {};
  struct Inner : rule<create<ast::Node>(kw<"pass"> + ref<NEWLINE>)> {};
  struct Top : rule<create<ast::Node>(
                   kw<"top"> + assign<&ast::Node::name>(ref<ID>) + lit<":"> +
                   ref<NEWLINE> + ref<INDENT> +
                   some(append<&ast::Node::body>(ref<Inner>)) + ref<DEDENT>)> {
  };
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
  struct Tops
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Top>)))> {};
  struct Case : rule<ref<Root> | (kw<"suites"> + ref<Tops>)> {};
  using entry = Case;
  using ignored = WS;
  using hidden = list<COMMENT>;
};
}  // namespace synthetic

namespace joined {
struct Words : cursiv::GrammarSpec {
  using WS = Plain::WS;
  using NEWLINE = Plain::NEWLINE;
  using NL = Plain::NL;
  using INDENT = Plain::INDENT;
  using DEDENT = Plain::DEDENT;
  using ID = Plain::ID;
};
}  // namespace joined

// A suite a rule opens alone, its items behind: each state inside it has one
// predecessor, down to the rule that read the indent.
namespace single {
struct G : joined::Words {
  struct Head : rule<create<ast::Node>(lit<"%"> + ref<NEWLINE> + ref<INDENT>)> {
  };
  struct Item : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>) +
                                       ref<NEWLINE>)> {};
  struct Root : rule<create<ast::Node>(
                    append<&ast::Node::body>(ref<Head>) +
                    many(append<&ast::Node::body>(ref<Item>)) + ref<DEDENT>)> {
  };
};
}  // namespace single

// One reading freezes before the newline. The other's indent covers bytes,
// but its newline and name are only two real validation tokens: at EOF the
// earlier reading can still repair one semicolon rather than three closers.
namespace validation {
struct G : joined::Words {
  using WS = folded::G::WS;
  using NEWLINE = folded::G::NEWLINE;
  struct First : rule<flag<&ast::Readings::first>(lit<"x">)> {};
  struct Second : rule<flag<&ast::Readings::second>(lit<"x">)> {};
  struct Root
      : rule<(ref<First> + many(lit<"a">) + lit<";"> + ref<NEWLINE> +
              ref<INDENT> + ref<ID> + ref<DEDENT>) |
             (ref<Second> + many(lit<"a">) + ref<NEWLINE> + ref<INDENT> +
              ref<ID> + lit<"!"> + lit<"@"> + lit<"$"> + ref<DEDENT>)> {};
  using entry = Root;
  using ignored = WS;
  using indent_newline = NEWLINE;
};
}  // namespace validation

// A list holds expressions a statement also ends with: the state after one
// reads the statement's newline, a blank inside brackets. Beside them, a
// bracket and a suite one rule opens and its caller closes.
namespace joined {
struct Bracket : cursiv::Extends<ast::Node> {};
struct Suite : cursiv::Extends<ast::Node> {};
struct G : Words {
  struct Expr;
  struct Expr : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) +
                    option(lit<"["> +
                           many(append<&ast::Node::body>(ref<Expr>), lit<",">) +
                           lit<"]">))> {};
  struct Stmt;
  struct Stmt : rule<create<ast::Node>(
                    append<&ast::Node::body>(ref<Expr>) +
                    ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
                      some(append<&ast::Node::body>(ref<Stmt>)) + ref<DEDENT>) |
                     ref<NEWLINE>))> {};
  struct Open
      : rule<create<Bracket>(lit<"["> + assign<&ast::Node::name>(ref<ID>))> {};
  struct Head
      : rule<create<Suite>(kw<"block"> + assign<&ast::Node::name>(ref<ID>) +
                           lit<":"> + ref<NEWLINE> + ref<INDENT>)> {};
  struct Split;
  struct Split
      : rule<create<ast::Node>((append<&ast::Node::body>(ref<Open>) + lit<","> +
                                (kw<"pass"> | (ref<NEWLINE> + kw<"other">)) +
                                lit<"]"> + ref<NEWLINE>) |
                               (append<&ast::Node::body>(ref<Head>) +
                                some(append<&ast::Node::body>(ref<Split>)) +
                                ref<DEDENT>) |
                               (kw<"pass"> + ref<NEWLINE>))> {};
  struct Root : rule<create<ast::Node>(
                    many(append<&ast::Node::body>(ref<Stmt> | ref<Split>)))> {};
  using entry = Root;
  using ignored = list<WS, NL>;
  static constexpr auto indent_open = lit<"[">;
  static constexpr auto indent_close = lit<"]">;
  using indent_newline = NEWLINE;
};
}  // namespace joined

// Statements that only blocks hold: the end of the text stands for the last
// one's newline, then closes the blocks.
namespace nested {
struct G : joined::Words {
  struct Run : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>) +
                                      (ref<NEWLINE> | eof))> {};
  struct Task;
  struct Task
      : rule<create<ast::Node>(
            assign<&ast::Node::name>(ref<ID>) + lit<":"> + ref<NEWLINE> +
            ref<INDENT> + some(append<&ast::Node::body>(ref<Run> | ref<Task>)) +
            ref<DEDENT>)> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Task>)))> {};
};
}  // namespace nested

// What a condition reads where blocks close. A last statement holds an empty
// node before a star or the end of the text. Behind `led`, a line may begin
// with what closed the one before.
namespace tested {
struct G : joined::Words {
  static constexpr auto star = lit<"*">;
  struct Last : rule<create<ast::Node>(&(star | eof))> {};
  struct Stmt;
  struct Stmt
      : rule<create<ast::Node>(assign<&ast::Node::name>(star) + ref<NEWLINE>) |
             create<ast::Node>(
                 assign<&ast::Node::name>(ref<ID>) +
                 ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
                   some(append<&ast::Node::body>(ref<Stmt>)) + ref<DEDENT>) |
                  (ref<NEWLINE> +
                   (append<&ast::Node::body>(ref<Last>) | !(star | eof)))))> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
  struct Mark : rule<create<ast::Node>((!lit<";">) | lit<";">)> {};
  struct Lead : rule<create<ast::Node>(option(ref<NEWLINE>) +
                                       append<&ast::Node::body>(ref<Mark>))> {};
  struct Led;
  struct Led : rule<create<ast::Node>(
                   append<&ast::Node::body>(ref<Lead>) +
                   assign<&ast::Node::name>(ref<ID>) +
                   ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
                     some(append<&ast::Node::body>(ref<Led>)) + ref<DEDENT>) |
                    lit<";"> | eof))> {};
  struct No : rule<create<ast::Node>(append<&ast::Node::body>(ref<Mark>))> {};
  struct Shut;
  struct Shut
      : rule<create<ast::Node>(
            assign<&ast::Node::name>(ref<ID>) +
            ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
              some(append<&ast::Node::body>(ref<Shut>)) +
              option(&eof + append<&ast::Node::body>(ref<Mark>)) +
              option(!eof + append<&ast::Node::body>(ref<No>)) + ref<DEDENT>) |
             (lit<"*"> + ref<NEWLINE> + ref<INDENT> +
              some(append<&ast::Node::body>(ref<Shut>)) + !eof + ref<DEDENT>) |
             (ref<NEWLINE> | eof)))> {};
  struct Shuts
      : rule<create<ast::Node>(some(append<&ast::Node::body>(ref<Shut>)))> {};
};
}  // namespace tested

// A bracket a condition guards: `a[b]` is a list, `a [b]` refuses the
// bracket, which then opens nothing.
namespace guarded {
struct G : joined::Words {
  struct Stmt;
  struct Item : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  struct Stmt
      : rule<create<ast::Node>(
            assign<&ast::Node::name>(ref<ID>) +
            ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
              some(append<&ast::Node::body>(ref<Stmt>)) + ref<DEDENT>) |
             (gap::none + lit<"["> + some(append<&ast::Node::body>(ref<Item>)) +
              lit<"]"> + (ref<NEWLINE> | eof)) |
             (ref<NEWLINE> | eof)))> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
  using entry = Root;
  using ignored = list<WS, NL>;
  static constexpr auto indent_open = lit<"[">;
  static constexpr auto indent_close = lit<"]">;
  using indent_newline = NEWLINE;
};
}  // namespace guarded

// A line of words and its line break end a paragraph, or open a definition
// where the next line is deeper: the two readings share the line break, and
// only the indentation after it tells them apart.
namespace fork {
struct Term : cursiv::Extends<ast::Node> {};
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<R"( \t)">)> {};
  struct EOL : terminal<eol + many(many(cr<R"( \t)">) + eol)> {};
  using INDENT = Plain::INDENT;
  using DEDENT = Plain::DEDENT;
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Text : rule<some(ref<ID>)> {};
  struct Key : rule<some(ref<ID>)> {};
  struct Item;
  struct Para : rule<create<ast::Node>(assign<&ast::Node::name>(ref<Text>) +
                                       ref<EOL>)> {};
  struct Def : rule<create<Term>(
                   assign<&ast::Node::name>(ref<Key>) + ref<EOL> + ref<INDENT> +
                   some(append<&ast::Node::body>(ref<Item>)) + ref<DEDENT>)> {};
  struct Item : rule<ref<Def> | ref<Para>> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Item>)))> {};
  using entry = Root;
  using ignored = WS;
};
}  // namespace fork

// Two heads read the same down a whole suite and told apart by the mark after
// it: past what a look-ahead reads, the graph reads the suite.
namespace marked {
struct G : joined::Words {
  struct Stmt;
  struct Plus : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  struct Minus : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  static constexpr auto suite = lit<":"> + ref<NEWLINE> + ref<INDENT> +
                                some(append<&ast::Node::body>(ref<Stmt>)) +
                                ref<DEDENT>;
  struct Stmt
      : rule<create<ast::Node>(
            (append<&ast::Node::body>(ref<Plus>) + suite + lit<"+"> +
             (ref<NEWLINE> | eof)) |
            (append<&ast::Node::body>(ref<Minus>) + suite + lit<"-"> +
             (ref<NEWLINE> | eof)) |
            (assign<&ast::Node::name>(ref<ID>) + (ref<NEWLINE> | eof)))> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
};
}  // namespace marked

// A head the mark after its suite tells, over a line read as `a b` or as
// `ab`: the longer token stands, however many levels closed before the line.
namespace apart {
struct G : joined::Words {
  struct Stmt;
  struct Head : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  static constexpr auto suite = lit<":"> + ref<NEWLINE> + ref<INDENT> +
                                some(append<&ast::Node::body>(ref<Stmt>)) +
                                ref<DEDENT>;
  struct Stmt
      : rule<create<ast::Node>(
            (append<&ast::Node::body>(ref<Head>) + lit<"="> + lit<"a"> +
             lit<"b"> + ref<NEWLINE>) |
            (append<&ast::Node::body>(ref<Head>) + suite + lit<"+"> +
             ref<NEWLINE>) |
            (assign<&ast::Node::name>(ref<ID>) +
             (suite | (option(lit<"="> + lit<"ab">) + ref<NEWLINE>))))> {};
  struct Root
      : rule<create<ast::Node>(many(append<&ast::Node::body>(ref<Stmt>)))> {};
};
}  // namespace apart

// Two heads read the same over a deep block and the pick after it, told apart
// by the mark at the end; the pick reads `a b` or the longer `ab`.
namespace picked {
struct G : marked::G {
  struct Line;
  struct Line : rule<ref<ID> + ref<NEWLINE> +
                     option(ref<INDENT> + some(ref<Line>) + ref<DEDENT>)> {};
  struct First : rule<create<ast::Node>(assign<&ast::Node::name>(lit<"x">))> {};
  struct Pick : rule<create<ast::Node>((append<&ast::Node::body>(ref<First>) +
                                        lit<"q"> + lit<"a"> + lit<"b">) |
                                       (assign<&ast::Node::name>(lit<"x">) +
                                        lit<"q"> + lit<"ab">))> {};
  static constexpr auto rest = ref<NEWLINE> + ref<INDENT> + some(ref<Line>) +
                               ref<DEDENT> +
                               append<&ast::Node::body>(ref<Pick>);
  struct Root : rule<create<ast::Node>(
                    (append<&ast::Node::body>(ref<Plus>) + rest + lit<"!">) |
                    (append<&ast::Node::body>(ref<Minus>) + rest + lit<"?">))> {
  };
};
}  // namespace picked

// The bracket, newline and suite cases use the same lexical policy. Behind
// `lead`, deeper lines before the first statement: a newline after a `#`
// comment, then `;` lines a token of content reads from the line's start.
// Behind `loose`, a body that may stand indented, with suites that take a
// bare newline as a statement.
struct G : Plain {
  struct LEAD : terminal<some(many(cr<R"( \t)">) + lit<";"> +
                              many(cr<R"(^\r\n)">) + eol)> {};
  struct Loose;
  struct Loose
      : rule<create<ast::Node>(
            assign<&ast::Node::name>(ref<ID>) +
            ((lit<":"> + ref<NEWLINE> + ref<INDENT> +
              some(append<&ast::Node::body>(ref<Loose>) | ref<NEWLINE>) +
              ref<DEDENT>) |
             ref<NEWLINE> | eof))> {};
  static constexpr auto loose = some(append<&ast::Node::body>(ref<Loose>));
  struct LINE : terminal<eol + many(lit<"~">)> {};
  struct GAP : terminal<some(cr<R"( 	)">)> {};
  struct Blind : rule<flag<&ast::Readings::first>(lit<"x">)> {};
  struct Block : rule<flag<&ast::Readings::second>(lit<"x">)> {};
  static constexpr auto lines =
      tight((ref<Blind> + lit<"c"> + ref<LINE> + ref<GAP> + lit<"d"> +
             ref<LINE> + lit<"a"> + lit<"b">) |
            (ref<Block> + lit<"c"> + ref<NEWLINE> + ref<INDENT> + lit<"d"> +
             ref<NEWLINE> + ref<DEDENT> + lit<"ab">));
  struct Case
      : rule<ref<Plain::Root> | (kw<"joined"> + ref<joined::G::Root>) |
             (kw<"guarded"> + ref<guarded::G::Root>) |
             (kw<"nested"> + ref<nested::G::Root>) |
             (kw<"tested"> + ref<tested::G::Root>) |
             (kw<"led"> + create<ast::Node>(many(
                              append<&ast::Node::body>(ref<tested::G::Led>)))) |
             (kw<"single"> + ref<single::G::Root>) |
             (kw<"lead"> + ref<NEWLINE> + option(ref<NEWLINE>) +
              option(ref<LEAD>) + ref<Plain::Root>) |
             (kw<"lines"> + ref<NEWLINE> + lines) |
             (kw<"loose"> + ref<NEWLINE> + option(ref<NEWLINE>) +
              create<ast::Node>((ref<INDENT> + loose + ref<DEDENT>) | loose))> {
  };
  using entry = Case;
};

namespace folded {
// Behind `crlf`, a blank that reads CR LF alone, and behind `touch` and
// `parted`, tests of the gap, alone or in a condition: inside brackets a lone
// LF is a blank all the same, which a gap holds with the comments around it.
struct Cases : G {
  struct CRLF : terminal<lit<"\r\n">> {};
  struct NOTE : terminal<lit<"/*"> + many(cr<"^*">) + lit<"*/">> {};
  struct Chunk : terminal<some(cr<R"(^"{})">)> {};
  struct Quote : rule<lit<"\"">> {};
  struct Word : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  // Tried as an ID, then read again as itself.
  struct NAME : terminal<some(cr<"a-zA-Z">)> {};
  struct Name : rule<create<ast::Node>(assign<&ast::Node::name>(ref<NAME>))> {};
  static constexpr auto text = many(
      ref<Chunk> | (lit<"{"> + append<&ast::Node::body>(ref<Word>) + lit<"}">));
  // Both readings of the opening quote survive until the closing delimiter.
  static constexpr auto quoted =
      tight((assign<&ast::Node::name>(ref<Quote>) + text + lit<"\"">) |
            (lit<"\""> + text + lit<"}">));
  // After a tilde the mark may belong to the loop or to its guarded caller.
  struct Empty
      : rule<create<ast::Node>(option(assign<&ast::Node::name>(lit<"~">) +
                                      many(lit<"!"> | lit<"?"> | lit<";">)))> {
  };
  struct Case
      : rule<ref<G::Root> | (kw<"validation"> + ref<validation::G::Root>) |
             (kw<"quoted"> +
              create<ast::Node>(
                  ref<NEWLINE> + indent +
                  (quoted | (lit<"("> + quoted + lit<")">)) + ref<NEWLINE> +
                  append<&ast::Node::body>(ref<Word>) + ref<NEWLINE> + dedent +
                  append<&ast::Node::body>(ref<Word>))) |
             (kw<"crlf"> +
              skip(ignore<WS, CRLF>, hide<>,
                   create<ast::Node>(lit<"("> +
                                     append<&ast::Node::body>(ref<Word>) +
                                     lit<")"> + ref<NEWLINE>))) |
             (kw<"doubled"> +
              skip(ignore<WS>, hide<COMMENT, NOTE>,
                   create<ast::Node>(
                       lit<"("> +
                       append<&ast::Node::body>(
                           create<ast::Node>(assign<&ast::Node::name>(ref<ID>) +
                                             option(lit<"."> + ref<ID>))) +
                       append<&ast::Node::body>(create<ast::Node>(
                           (gap::none + assign<&ast::Node::name>(lit<">>">)) |
                           (assign<&ast::Node::name>(lit<">">) + lit<">">))) +
                       lit<")"> + ref<NEWLINE>))) |
             (kw<"listed"> +
              create<ast::Node>(
                  lit<"("> +
                  many(&ref<ID> + append<&ast::Node::body>(ref<Name>)) +
                  lit<")"> + ref<NEWLINE>)) |
             (kw<"labeled"> +
              create<ast::Node>(
                  lit<"("> +
                  many(append<&ast::Node::body>(ref<Word>) |
                       (&kw<"a"> + append<&ast::Node::body>(ref<Name>) +
                        lit<":">)) +
                  lit<")"> + ref<NEWLINE>)) |
             (kw<"bared"> +
              create<ast::Node>(
                  lit<"("> +
                  skip(ignore<WS>, hide<>,
                       many(append<&ast::Node::body>(ref<Word>) + lit<",">)) +
                  append<&ast::Node::body>(ref<Word>) + lit<")"> +
                  ref<NEWLINE>)) |
             (kw<"parted"> +
              create<ast::Node>(lit<"("> + append<&ast::Node::body>(ref<Word>) +
                                !(gap::none + lit<")">)+lit<")"> +
                                ref<NEWLINE>)) |
             (kw<"touch"> +
              skip(ignore<WS>, hide<COMMENT, NOTE>,
                   create<ast::Node>(
                       lit<"("> + append<&ast::Node::body>(ref<Word>) +
                       append<&ast::Node::body>(ref<Empty>) +
                       ((gap::none + lit<"!">) | (gap::is(eol) + lit<"?">) |
                        (gap::has(lit<"*/\n/*">) + lit<";">) |
                        (implied(lit<"@">,
                                 gap::is(eol) + &(lit<"%"> + lit<"%">)) +
                         lit<"%"> + lit<"%">)) +
                       lit<")"> + ref<NEWLINE>)))> {};
  using entry = Case;
  static constexpr auto indent_open = lit<"(">;
  static constexpr auto indent_close = lit<")">;
};
}  // namespace folded

// Readings the text decides only far on, over a token that two terminals read:
// each of the two sees the line starts as the other does.
namespace tied {
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<R"( \t)">)> {};
  struct NEWLINE : terminal<eol> {};
  using INDENT = Plain::INDENT;
  using DEDENT = Plain::DEDENT;
  struct One : terminal<some(cr<"A">)> {};
  struct Two : terminal<some(cr<"A">)> {};
  struct HeadOne : rule<lit<"h">> {};
  struct HeadTwo : rule<lit<"h">> {};
  struct Suite : rule<((ref<One> + many(lit<"+">) + lit<"%">) |
                       (ref<Two> + many(lit<"+">) + lit<"&">)) +
                      lit<":"> + ref<NEWLINE> + ref<INDENT> + lit<"b"> +
                      ref<NEWLINE> + ref<DEDENT>> {};
  struct Root : rule<create<ast::Node>(
                    (ref<HeadOne> + ref<NEWLINE> + ref<Suite> + lit<"!">) |
                    (ref<HeadTwo> + ref<NEWLINE> + ref<Suite> + lit<"?">))> {};
  using entry = Root;
  using ignored = WS;
  using indent_newline = NEWLINE;
};
}  // namespace tied

// A head the first arm reads with its suite, the second as a document name,
// read the same to the end. The end implies a `;` after the first arm's last
// line: the dedent the end gives is refused first, as the parser refuses it.
namespace ending {
struct G : joined::Words {
  struct Line : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) +
                    (ref<NEWLINE> | !eof | implied(lit<";">, eof)))> {};
  struct Bare : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>) +
                                       (ref<NEWLINE> | eof))> {};
  struct Head : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) + lit<":"> +
                    ref<NEWLINE> + ref<INDENT> +
                    some(append<&ast::Node::body>(ref<Line>)) + ref<DEDENT>)> {
  };
  struct Name : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>))> {};
  struct Root
      : rule<create<ast::Node>(append<&ast::Node::body>(ref<Head>) |
                               (append<&ast::Node::body>(ref<Name>) + lit<":"> +
                                ref<NEWLINE> + ref<INDENT> +
                                some(append<&ast::Node::body>(ref<Bare>)) +
                                ref<DEDENT>))> {};
};
}  // namespace ending

// A directive takes no suite: the deeper lines after it are no quote of the
// document's, which `!indent` refuses as `!ref<INDENT>` does.
namespace bare {
struct G : joined::Words {
  struct Line : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>) +
                                       ref<NEWLINE>)> {};
  struct Directive
      : rule<create<ast::Node>(kw<"dir"> + assign<&ast::Node::name>(ref<ID>) +
                               ref<NEWLINE> + !indent)> {};
  struct Quote : rule<create<ast::Node>(
                     ref<INDENT> + some(append<&ast::Node::body>(ref<Line>)) +
                     ref<DEDENT>)> {};
  struct Root : rule<create<ast::Node>(some(append<&ast::Node::body>(
                    ref<Directive> | ref<Line> | ref<Quote>)))> {};
};
}  // namespace bare

// A suite of names and strings.
namespace texts {
struct G : joined::Words {
  struct TEXT : terminal<lit<"\""> + many(cr<R"(^"\n)">) + lit<"\"">> {};
  struct Line
      : rule<create<ast::Node>(assign<&ast::Node::name>(ref<ID>) +
                               option(ref<TEXT>) + (ref<NEWLINE> | eof))> {};
  struct Root : rule<create<ast::Node>(
                    assign<&ast::Node::name>(ref<ID>) + lit<":"> +
                    ref<NEWLINE> + ref<INDENT> +
                    some(append<&ast::Node::body>(ref<Line>)) + ref<DEDENT>)> {
  };
};
}  // namespace texts

namespace synthetic {
struct Cases : G {
  struct FirstLine : rule<flag<&ast::Readings::first>(ref<NEWLINE>)> {};
  struct SecondLine : rule<flag<&ast::Readings::second>(ref<NEWLINE>)> {};
  static constexpr auto closings =
      ref<NEWLINE> + indent + lit<"b"> + ref<NEWLINE> + indent + lit<"c"> +
      ((ref<FirstLine> + dedent + dedent + lit<"d">) |
       (ref<SecondLine> + dedent + lit<"d"> + ref<NEWLINE> + dedent +
        lit<"e">));
  // A dedent with no gap before it, or one behind an implied token.
  static constexpr auto gapped =
      create<ast::Node>(assign<&ast::Node::name>(ref<ID>) + lit<":"> +
                        ref<NEWLINE> + indent + ref<ID> + ref<NEWLINE> +
                        ((gap::none + dedent + lit<"!">) |
                         (implied(lit<";">, gap::none) + dedent + lit<"?">)));
  struct Case : rule<ref<G::Case> | (kw<"fork"> + ref<fork::G::Root>) |
                     (kw<"gapped"> + gapped) | (kw<"closings"> + closings) |
                     (kw<"tied"> + ref<tied::G::Root>) |
                     (kw<"marked"> + ref<marked::G::Root>) |
                     (kw<"apart"> + ref<apart::G::Root>) |
                     (kw<"picked"> + ref<picked::G::Root>) |
                     (kw<"ending"> + ref<ending::G::Root>) |
                     (kw<"bare"> + ref<bare::G::Root>) |
                     (kw<"shut"> + ref<tested::G::Shuts>) |
                     (kw<"texts"> + ref<texts::G::Root>)> {};
  using entry = Case;
};
}  // namespace synthetic

}  // namespace tindent
