
#include "cursiv/engine/generator/GrammarPrinter.hpp"

#include <barrier>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "support/GrammarDump.hpp"

// Outside the anonymous namespace, so its qualified name is stable across
// compilers when it collides with Dg::ID in one closure.
namespace dumpcol {
struct ID : cursiv::detail::TerminalRule<cursiv::GrammarSpec::some(
                cursiv::GrammarSpec::cr<"0-9">)> {};
struct DumpDup : cursiv::detail::TerminalRule<cursiv::GrammarSpec::some(
                     cursiv::GrammarSpec::cr<"0-9">)> {};
}  // namespace dumpcol
// In the global namespace, its qualified name is its own.
struct DumpDup : cursiv::detail::TerminalRule<cursiv::GrammarSpec::some(
                     cursiv::GrammarSpec::cr<"a-z">)> {};

// The rendering: every shape's spelling, bracketing by precedence, the
// grammar skeleton, and that compiled<> shows the override where declared<>
// shows the base.
namespace dump {

namespace {

void expect(const std::string& got, std::string_view want, const char* what) {
  if (got != want) {
    std::printf("FAIL %s\n  got  [%s]\n  want [%s]\n", what, got.c_str(),
                std::string(want).c_str());
    ++cursiv::test::failures;
  }
}

void contains(const std::string& got, std::string_view part, const char* what) {
  if (got.find(part) == std::string::npos) expect(got, part, what);
}

namespace ast {
struct Node : cursiv::Extends<cursiv::AstNode> {
  boolean many = false;
  string_view name;
  Node* target = nullptr;
};
}  // namespace ast

struct Open {};
struct Close {};

using namespace cursiv;

struct Dg : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<cr<"a-z"> + many(w)> {};
  struct Item : rule<kw<"item"> + assign<&ast::Node::name>(ref<ID>)> {};
  using entry = Item;
  using ignored = WS;
};

struct D2 : cursiv::extends<Dg> {
  using overrides = list<replace<Dg::ID, terminal<cr<"A-Z"> + many(w)>>>;
};

struct R3 : cursiv::GrammarSpec::rule<cursiv::GrammarSpec::create<ast::Node> +
                                      cursiv::GrammarSpec::ref<Dg::ID> +
                                      cursiv::GrammarSpec::ref<dumpcol::ID>> {};
struct R4
    : cursiv::GrammarSpec::rule<cursiv::GrammarSpec::create<ast::Node> +
                                cursiv::GrammarSpec::ref<dumpcol::DumpDup> +
                                cursiv::GrammarSpec::ref<::DumpDup>> {};
struct G3 : cursiv::GrammarSpec {
  using entry = R3;
};
struct G4 : cursiv::GrammarSpec {
  using entry = R4;
};

// data rule, converter-typed terminal, no-skipper grammar.
struct Q : cursiv::GrammarSpec {
  struct NUM : terminal<as<int>(some(d))> {};
  // A converter answering a `ConversionResult`: the rule's value type is still
  // the value, so the header reads `returns float64`, not the wrapper.
  static constexpr auto real_conv = [](std::string_view t) {
    return cursiv::ConversionResult<double>::ok(static_cast<double>(t.size()));
  };
  struct REAL : terminal<as<real_conv>(some(d) + lit<"."> + some(d))> {};
  struct QN : rule<some(ref<NUM>, lit<",">)> {};
  struct R : rule<assign<&ast::Node::name>(ref<QN>) + ref<REAL>> {};
  using entry = R;
};
}  // namespace

// A skip() region held in a shared sub-expression: it prints inline, where it
// stands, not as a rule of its own.
namespace Q2 {
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  static constexpr auto Pair = tight(ref<ID> + lit<":"> + ref<ID>);
  struct Root : rule<kw<"map"> + Pair + kw<"end">> {};
  using entry = Root;
  using ignored = WS;
};
}  // namespace Q2

// ...and one that names its trivia prints the tags it was spelled with.
namespace Q6 {
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct NOTE : terminal<lit<"#"> + many(cr<R"(^\n)">)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Root
      : rule<kw<"map"> +
             skip(ignore<WS>, hide<NOTE>, ref<ID> + lit<":"> + ref<ID>) +
             kw<"end">> {};
  using entry = Root;
  using ignored = WS;
};
}  // namespace Q6

// An inline rule has no identifier: the dump numbers it like a synthetic one,
// so the printed grammar can still refer back to it.
namespace Q4 {
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Root
      : rule<ref<terminal<some(cr<"0-9">)>> + ref<rule<kw<"("> + kw<")">>>> {};
  using entry = Root;
  using ignored = WS;
};
}  // namespace Q4

namespace Q3 {
struct Expr : cursiv::Extends<cursiv::AstNode> {
  std::string_view text;
};
struct Bin : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  std::string_view op;
  Expr* right = nullptr;
};
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Num : rule<assign<&Q3::Expr::text>(ref<terminal<some(d)>>)> {};
  struct Expr : infix<Num, Bin,
                      levels(left(kw<"*"> | kw<"/">), left(kw<"+"> | kw<"-">),
                             nonassoc(kw<"<">))> {};
  using entry = Expr;
  using ignored = WS;
};
}  // namespace Q3

namespace Q3u {
struct Expr : cursiv::Extends<cursiv::AstNode> {};
struct Num : cursiv::Extends<Expr> {
  string_view text;
};
struct Bin : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  string_view op;
  Expr* right = nullptr;
};
struct Neg : cursiv::Extends<Expr> {
  string_view op;
  Expr* operand = nullptr;
};
struct Fact : cursiv::Extends<Expr> {
  Expr* arg = nullptr;
  string_view bang;
};
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Num : rule<create<Q3u::Num>(
                   assign<&Q3u::Num::text>(ref<terminal<some(d)>>))> {};
  struct Expr : infix<Num, Bin,
                      levels(postfix<&Fact::arg, &Fact::bang>(lit<"!">),
                             prefix<Neg>(lit<"-">), left(lit<"*">))> {};
  using entry = Expr;
  using ignored = WS;
};
// A level of its own class, by class or by members; a table answers the
// common base of the classes its levels build.
static_assert(std::is_same_v<
              decltype(GrammarSpec::levels(
                  GrammarSpec::prefix<Neg>(GrammarSpec::lit<"-">),
                  GrammarSpec::left(GrammarSpec::lit<"*">))),
              detail::Levels<
                  detail::UnaryLevel<Association::Prefix, Neg, &Neg::op,
                                     &Neg::operand, detail::Lit<"-">>,
                  detail::BinaryLevel<Association::Left, detail::Lit<"*">>>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::postfix<&Fact::arg, &Fact::bang>(
                       GrammarSpec::lit<"!">)),
                   detail::Levels<detail::UnaryLevel<Association::Postfix, Fact,
                                                     &Fact::bang, &Fact::arg,
                                                     detail::Lit<"!">>>>);
static_assert(std::is_same_v<cursiv::detail::rule_type_t<G::Expr>, Expr>);
}  // namespace Q3u

// Overridden rules the compiled view finds twice: as an override type (the
// entry, the skipper) and by the name a body spells.
namespace Q5 {
struct SelfBase : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct List : rule<ref<ID> + option(lit<","> + ref<List>)> {};
  using entry = List;
};
struct SelfDerived : cursiv::extends<SelfBase> {
  using overrides = list<
      replace<SelfBase::List, rule<ref<ID> + option(lit<";"> + ref<List>)>>>;
};
struct SkipBase : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<R"( \t)">)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Top : rule<ref<ID> + tight(ref<WS> + ref<ID>)> {};
  using entry = Top;
  using ignored = WS;
};
struct SkipDerived : cursiv::extends<SkipBase> {
  using overrides =
      list<replace<SkipBase::WS, terminal<some(cr<R"( \t\r\n)">)>>>;
};
}  // namespace Q5

// Rules longer than the width a dump is folded to.
namespace Folds {
// A doc's apostrophe is prose, not a quote.
struct Docs : cursiv::GrammarSpec {
  struct Keyword
      : rule<kw<"state">.doc<"opens the machine's block">() |
             kw<"end">.doc<"closes the block">() |
             kw<"initialState">.doc<"names the start">() | kw<"events">> {};
  using entry = Keyword;
};
struct Prose : cursiv::GrammarSpec {
  struct Item : rule<kw<"x">.doc<"a long doc here">() + kw<"y">> {};
  using entry = Item;
};
struct Blank : cursiv::GrammarSpec {
  struct Item : rule<create<ast::Node>(kw<"first">) | create<ast::Node> |
                     create<ast::Node>(kw<"second">)> {};
  using entry = Item;
};
struct Quotes : cursiv::GrammarSpec {
  struct Item
      : rule<lit<"one two"> + cr<"\\t "> + lit<"say 'hi there'"> + kw<"tail">> {
  };
  using entry = Item;
};
struct Classes : cursiv::GrammarSpec {
  struct Item : rule<(~cr<" \""> + kw<"x">) | ((uc::L | cr<" ">)+kw<"y">) |
                     ~cr<"}😀"> | ((kw<"a"> | kw<"b">)+kw<"c">)> {};
  using entry = Item;
};
// Two rules of one name are told apart by their arguments, quotes included.
struct Names : cursiv::GrammarSpec {
  template <str S>
  struct Word : rule<(lit<S> + kw<"first">) | kw<"second">> {};
  struct Root : rule<ref<Word<"x">> + ref<Word<": (">>> {};
  using entry = Root;
};

template <class G>
std::string rule(std::size_t width, std::size_t index = 0) {
  const auto dump = support::dump_indexed<G>(width);
  return dump.text.substr(dump.rules[index].begin, dump.rules[index].size);
}
}  // namespace Folds

void run() {
  expect(support::dump_expr<decltype(GrammarSpec::kw<"let"> +
                                     GrammarSpec::lit<"x"> +
                                     GrammarSpec::ikw<"or">)>(),
         R"("let" 'x' "or"~)", "tokens");
  expect(support::dump_expr<decltype(GrammarSpec::cr<"a-zA-Z_">)>(),
         "[A-Z_a-z]", "class");
  expect(support::dump_expr<decltype(GrammarSpec::cr<"À-ÿ">)>(),
         "\\p{\\xc0-\\xff}", "scalars");
  expect(support::dump_expr<decltype(GrammarSpec::any)>(), ".",
         "every character");
  expect(support::dump_expr<decltype(GrammarSpec::byte)>(), "\\C", "a byte");
  expect(support::dump_expr<decltype(cursiv::GrammarSpec::eof)>(), "!.",
         "the end");
  expect(support::dump_expr<decltype(!GrammarSpec::byte)>(), "!\\C", "no byte");
  expect(support::dump_expr<decltype(~GrammarSpec::cr<"a">)>(), "\\p{^a}",
         "complemented scalars");
  expect(support::dump_expr<decltype(~GrammarSpec::cr<"}😀">)>(),
         R"(\p{^\}\u{1f600}})", "literal and escape closing braces");
  expect(
      support::dump_expr<decltype(GrammarSpec::uc::L | GrammarSpec::cr<"|">)>(),
      R"(\p{L\|})", "literal property separator");
  expect(
      support::dump_expr<decltype(GrammarSpec::uc::L | GrammarSpec::uc::Nd)>(),
      "\\p{L|Nd}", "properties");
  expect(
      support::dump_expr<decltype((
          GrammarSpec::kw<"a"> | GrammarSpec::kw<"b">)+GrammarSpec::kw<"c">)>(),
      R"(("a" | "b") "c")", "brackets");
  expect(
      support::dump_expr<decltype(GrammarSpec::many(GrammarSpec::kw<"a">))>(),
      "\"a\"*", "many");
  // A keyword prints in double quotes where it ends in a word character, in
  // single quotes where it does not.
  expect(support::dump_expr<decltype(GrammarSpec::some(
             GrammarSpec::kw<"a">, GrammarSpec::kw<",">))>(),
         R"("a" (',' "a")*)", "separated");
  expect(support::dump_expr<decltype(GrammarSpec::repeat<2, 5>(
             GrammarSpec::kw<"a">))>(),
         "\"a\"{2,5}", "bounded");
  expect(
      support::dump_expr<decltype(!GrammarSpec::kw<"a"> + GrammarSpec::any)>(),
      "!\"a\" .", "lookahead");
  expect(support::dump_expr<decltype(GrammarSpec::unordered(
             GrammarSpec::kw<"x">, GrammarSpec::kw<"y">))>(),
         R"(unordered("x", "y"))", "unordered");
  // A group given as an item prints as one, and a choice needs no brackets
  // between the commas.
  expect(support::dump_expr<decltype(GrammarSpec::unordered(
             GrammarSpec::unordered(GrammarSpec::kw<"x">, GrammarSpec::kw<"y">),
             GrammarSpec::kw<"z"> | GrammarSpec::kw<"w">))>(),
         R"(unordered(unordered("x", "y"), "z" | "w"))", "nested unordered");
  expect(support::dump_expr<decltype(GrammarSpec::assign<&ast::Node::name>(
             GrammarSpec::ref<Dg::ID>))>(),
         "name=ID", "assign");
  expect(support::dump_expr<decltype(GrammarSpec::flag<&ast::Node::many>(
             GrammarSpec::kw<"many">))>(),
         "many?=\"many\"", "flag");
  expect(support::dump_expr<decltype(GrammarSpec::create<ast::Node>(
             GrammarSpec::kw<"n"> + GrammarSpec::any))>(),
         "{Node} \"n\" .", "region");
  expect(support::dump_expr<
             decltype(GrammarSpec::nest<ast::Node, &ast::Node::target>(
                 GrammarSpec::kw<".">))>(),
         "{Node.target=} '.'", "nest");

  expect(support::dump_declared<Q4::G>(),
         "grammar G skip WS word [0-9A-Z_a-z];\n"
         "entry data Root: $0 $1;\n"
         "terminal WS: \\s+;\n"
         "terminal $0: [0-9]+;\n"
         "data $1: '(' ')';",
         "inline rules named");

  namespace gen = cursiv::engine::gen;
  auto image = gen::grammar_image<gen::View<Dg>>();
  expect(gen::GrammarPrinter(image).dump().text,
         "grammar Dg skip WS word [0-9A-Z_a-z];\n"
         "entry Item returns Node: {Node} \"item\" name=ID;\n"
         "terminal WS: \\s+;\n"
         "terminal ID: [a-z] [0-9A-Z_a-z]*;\n",
         "declared grammar");

  // The override's body stands under the same rule name.
  expect(support::dump_declared<D2>(),
         "grammar D2 skip WS word [0-9A-Z_a-z];\n"
         "entry Item returns Node: {Node} \"item\" name=ID;\n"
         "terminal WS: \\s+;\n"
         "terminal ID: [A-Z] [0-9A-Z_a-z]*;",
         "compiled grammar with override");

  // The positive lookahead.
  expect(support::dump_expr<decltype(&GrammarSpec::lit<"a">)>(), "&'a'", "and");

  // Prefix and postfix bind apart: a directive moved across a repetition is a
  // visible diff.
  expect(support::dump_expr<decltype(GrammarSpec::assign<&ast::Node::name>(
             GrammarSpec::many(GrammarSpec::ref<Dg::ID>)))>(),
         "name=ID*", "label of many");
  expect(
      support::dump_expr<decltype(GrammarSpec::many(
          GrammarSpec::assign<&ast::Node::name>(GrammarSpec::ref<Dg::ID>)))>(),
      "(name=ID)*", "many of label");
  expect(
      support::dump_expr<decltype(!GrammarSpec::many(GrammarSpec::kw<"a">))>(),
      "!\"a\"*", "not of many");
  expect(support::dump_expr<decltype(GrammarSpec::many(!GrammarSpec::kw<"a"> +
                                                       GrammarSpec::any))>(),
         "(!\"a\" .)*", "many of lookahead");

  // Three shapes that print as the source that builds them.
  expect(
      support::dump_expr<decltype(GrammarSpec::implied(GrammarSpec::lit<";">,
                                                       GrammarSpec::gap::line) |
                                  GrammarSpec::lit<"}">)>(),
      "implied(';', gap::line) | '}'", "implied in a wider choice");
  expect(support::dump_expr<decltype(GrammarSpec::some(
             GrammarSpec::many(GrammarSpec::lit<"a">)))>(),
         "('a'*)+", "repetition of a repetition");
  expect(support::dump_expr<detail::commit_free_t<
             decltype(GrammarSpec::many(GrammarSpec::commit(
                          GrammarSpec::lit<"a">, GrammarSpec::lit<"b">)) +
                      GrammarSpec::lit<"c">)>>(),
         "('a' 'b')* !'a' 'c'", "commit");
  expect(support::dump_expr<decltype(GrammarSpec::mark<Open>(GrammarSpec::some(
                                         GrammarSpec::lit<"=">)) +
                                     GrammarSpec::same<Close>)>(),
         "mark<Open>('='+) same<Close>", "tagged runs");

  // An infix rule prints the node it builds and the three members it writes,
  // which nothing else in the dump says, then its levels.
  expect(support::dump_declared<Q3::G>(),
         "grammar G skip WS word [0-9A-Z_a-z];\n"
         "entry infix Expr returns Bin(left, op, right) on Num: "
         "levels(left('*' | '/'), left('+' | '-'), nonassoc('<'));\n"
         "terminal WS: \\s+;\n"
         "Num returns Expr: {Expr} text=$0;\n"
         "terminal $0: [0-9]+;",
         "infix rule");
  // A prefix or postfix level stays in the table with the node it builds.
  expect(support::dump_declared<Q3u::G>(),
         "grammar G skip WS word [0-9A-Z_a-z];\n"
         "entry infix Expr returns Bin(left, op, right) on Num: "
         "levels(postfix Fact(arg, bang)('!'), prefix Neg(op, operand)('-'), "
         "left('*'));\n"
         "terminal WS: \\s+;\n"
         "Num returns Num: {Num} text=$0;\n"
         "terminal $0: [0-9]+;",
         "infix rule with unary levels");

  // A skip() region prints as written, inline where it stands.
  contains(support::dump_declared<Q2::G>(), R"("map" tight(ID ':' ID) "end")",
           "skip region inline");
  contains(support::dump_declared<Q6::G>(),
           R"("map" skip(ignore<WS>, hide<NOTE>, ID ':' ID) "end")",
           "skip region tags");

  // A nest does not absorb its sequence: composite payloads are bracketed.
  expect(support::dump_expr<
             decltype(GrammarSpec::lit<"a"> +
                      GrammarSpec::nest<ast::Node, &ast::Node::target>(
                          GrammarSpec::lit<"b"> + GrammarSpec::lit<"c">))>(),
         "'a' {Node.target=} ('b' 'c')", "nest bounded");

  // Two rules named ID in one grammar: the second keeps its qualified name.
  expect(support::dump_declared<G3>(),
         "grammar G3 word [0-9A-Z_a-z];\n"
         "entry R3 returns Node: {Node} ID dumpcol::ID;\n"
         "terminal ID: [a-z] [0-9A-Z_a-z]*;\n"
         "terminal dumpcol::ID: [0-9]+;",
         "name collision");
  // ...and one whose qualified name is taken too gets one spelled from the
  // global scope.
  expect(support::dump_declared<G4>(),
         "grammar G4 word [0-9A-Z_a-z];\n"
         "entry R4 returns Node: {Node} DumpDup ::DumpDup;\n"
         "terminal DumpDup: [0-9]+;\n"
         "terminal ::DumpDup: [a-z]+;",
         "global name collision");

  using Same = std::remove_cvref_t<decltype(GrammarSpec::ref<::DumpDup>)>;
  gen::GrammarPrinter printer(image);
  std::string names;
  for (const auto* ref :
       {&gen::kNode<gen::View<Dg>, Same>, &gen::kNode<gen::View<D2>, Same>,
        &gen::kNode<gen::View<Q>, Same>, &gen::kNode<gen::View<Q4::G>, Same>})
    names += printer.spell(image.node(*ref)) + ' ';
  expect(names, "DumpDup ::DumpDup ::DumpDup#2 ::DumpDup#3 ",
         "numbered name collisions");

  // data header, a converter-typed terminal, a skipperless grammar head --
  // and a ConversionResult converter, whose rule returns the value.
  expect(support::dump_declared<Q>(),
         "grammar Q word [0-9A-Z_a-z];\n"
         "entry R returns Node: {Node} name=QN REAL;\n"
         "data QN: NUM (',' NUM)*;\n"
         "terminal REAL returns float64: [0-9]+ '.' [0-9]+;\n"
         "terminal NUM returns int32: [0-9]+;",
         "data and returns");

  // An overridden rule is one rule, under its own name, whether the view
  // finds it as an override type or by the name a body spells.
  expect(support::dump_declared<Q5::SelfDerived>(),
         "grammar SelfDerived word [0-9A-Z_a-z];\n"
         "entry data List: ID (';' List)?;\n"
         "terminal ID: [a-z]+;",
         "overridden entry");
  expect(support::dump_declared<Q5::SkipDerived>(),
         "grammar SkipDerived skip WS word [0-9A-Z_a-z];\n"
         "entry data Top: ID tight(WS ID);\n"
         "terminal WS: [\\t\\n\\r ]+;\n"
         "terminal ID: [a-z]+;",
         "overridden skipper");

  // Each top-level alternative starts a line.
  expect(Folds::rule<Folds::Docs>(92),
         "entry data Keyword: /** opens the machine's block */ \"state\"\n"
         "    | /** closes the block */ \"end\"\n"
         "    | /** names the start */ \"initialState\"\n"
         "    | \"events\";",
         "fold past a doc's apostrophe");
  expect(Folds::rule<Folds::Prose>(16),
         "entry data Item: /**\n"
         "      a long doc\n"
         "      here */\n"
         "      \"x\" \"y\";",
         "fold fills a doc's prose");
  expect(Folds::rule<Folds::Blank>(40),
         "entry Item returns Node: {Node} \"first\"\n"
         "    | {Node}\n"
         "    | {Node} \"second\";",
         "fold an alternative that reads nothing");
  // A space a quote or a class spells is never a break.
  expect(Folds::rule<Folds::Quotes>(12),
         "entry data Item: 'one two'\n"
         "      [\\t ]\n"
         "      'say \\'hi there\\''\n"
         "      \"tail\";",
         "fold keeps quotes and classes whole");
  expect(Folds::rule<Folds::Classes>(16),
         "entry data Item: \\p{^ \"}\n"
         "      \"x\"\n"
         "    | \\p{L } \"y\"\n"
         "    | \\p{^\\}\\u{1f600}}\n"
         "    | (\"a\" |\n"
         "      \"b\") \"c\";",
         "fold keeps property classes whole");
  const auto named = support::dump_indexed<Folds::Names>().rules[2].name;
  expect(Folds::rule<Folds::Names>(20),
         "entry data Root: Word\n      " + named + ";",
         "fold keeps the quotes of a name whole");
  expect(Folds::rule<Folds::Names>(20, 2),
         "data " + named + ": ': ('\n      \"first\"\n    | \"second\";",
         "fold past a colon in a name");
  expect(support::dump_expr<
             decltype(GrammarSpec::kw<"close">.doc<"Ends */ here.">())>(),
         R"(/** Ends *\/ here. */ "close")",
         "a delimiter in the prose stays inside the comment");
}

}  // namespace dump

// The grammar dumps may run on several threads at once: each reads
// an image of its own, which fills itself as the printer reads it.
namespace grammar_dump {

namespace {

struct Item : cursiv::Extends<cursiv::AstNode> {};

// Each rule calls the next, so a dump writes one rule after another.
struct Chain : cursiv::GrammarSpec {
  template <int I>
  struct R : rule<ref<R<I - 1>>> {};
  using entry = R<24>;
};

template <>
struct Chain::R<0> : Chain::rule<Chain::create<Item>(Chain::kw<"item">)> {};

void concurrent_dumps_read_the_same_grammar() {
  constexpr std::size_t kThreads = 8;
  std::vector<std::string> dumps(kThreads);
  std::barrier start(static_cast<std::ptrdiff_t>(kThreads));
  {
    std::vector<std::jthread> threads;
    for (std::size_t t = 0; t < kThreads; ++t)
      threads.emplace_back([&, t] {
        start.arrive_and_wait();
        for (int n = 0; n < 10; ++n) dumps[t] = support::dump_declared<Chain>();
      });
  }
  const std::string expected = support::dump_declared<Chain>();
  CHECK(expected.find("item") != std::string::npos);
  for (const std::string& dump : dumps) CHECK(dump == expected);
}

}  // namespace

void run() { concurrent_dumps_read_the_same_grammar(); }

}  // namespace grammar_dump

int main() {
  dump::run();
  grammar_dump::run();
  return cursiv::test::report("GrammarPrinter_test");
}
