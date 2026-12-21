// What a grammar declares and what it compiles to: the expression nodes, their
// source, rendering and utilities, word boundaries, documented words, the
// embedded NULs, and a class spelled among bytes and among code points.

#include "cursiv/grammar/Grammar.hpp"

#include <algorithm>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "core/grammar/DerivedGrammar.hpp"
#include "core/grammar/SpellingGrammars.hpp"
#include "core/syntax-tree/DualGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/generator/GrammarPrinter.hpp"
#include "cursiv/engine/generator/TextMate.hpp"
#include "cursiv/engine/grammar/Lower.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/grammar/DefaultGrammarSource.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/GrammarUtils.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/grammar/word_final_in.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "derivebase/generated/Base/Module.hpp"
#include "derivedialect/generated/Dialect/Module.hpp"
#include "deriverule/generated/RuleDialect/Module.hpp"
#include "derivetextdialect/generated/Dialect/Module.hpp"
#include "docswide/generated/G/Module.hpp"
#include "duallr/generated/D2/Module.hpp"
#include "sentblob/generated/Blob/Module.hpp"
#include "sentfree/generated/Free/Module.hpp"
#include "sentword/generated/Word/Module.hpp"
#include "spelldashed/generated/Dashed/Module.hpp"
#include "spellplain/generated/Plain/Module.hpp"
#include "support/GrammarDump.hpp"
#include "support/World.hpp"

// The expression layer: NTTP usability, operator+ flattening, create
// absorption, combinator shapes, directive shapes.
namespace expr {

static_assert(cursiv::engine::gen::dump_type_name<long double>() ==
              "long double");

using namespace cursiv;

namespace ast {
struct Node {
  bool many = false;
  Node* child = nullptr;
};
struct Mid : Node {};
}  // namespace ast

struct R1;

// A complement is the class of the other characters, and a class like any
// other.
static_assert(std::is_same_v<std::remove_const_t<decltype(GrammarSpec::S)>,
                             decltype(~GrammarSpec::s)>);
static_assert(std::is_same_v<std::remove_const_t<decltype(GrammarSpec::W)>,
                             decltype(~GrammarSpec::w)>);
static_assert(std::is_same_v<std::remove_const_t<decltype(GrammarSpec::D)>,
                             decltype(~GrammarSpec::d)>);
static_assert(
    std::is_same_v<std::remove_const_t<decltype(GrammarSpec::S)>,
                   std::remove_const_t<decltype(GrammarSpec::cr<R"(\S)">)>>);
static_assert(
    std::is_same_v<std::remove_const_t<decltype(GrammarSpec::W)>,
                   std::remove_const_t<decltype(GrammarSpec::cr<R"(\W)">)>>);
static_assert(
    std::is_same_v<std::remove_const_t<decltype(GrammarSpec::D)>,
                   std::remove_const_t<decltype(GrammarSpec::cr<R"(\D)">)>>);
static_assert(std::is_same_v<decltype(GrammarSpec::s | GrammarSpec::S),
                             cursiv::detail::AnyChar>);
static_assert(std::is_same_v<decltype(GrammarSpec::w | GrammarSpec::W),
                             cursiv::detail::AnyChar>);
static_assert(std::is_same_v<decltype(GrammarSpec::W | GrammarSpec::w),
                             cursiv::detail::AnyChar>);
static_assert(std::is_same_v<decltype(GrammarSpec::d | GrammarSpec::D),
                             cursiv::detail::AnyChar>);
static_assert(std::is_same_v<decltype(~GrammarSpec::S),
                             std::remove_const_t<decltype(GrammarSpec::s)>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::S), decltype(GrammarSpec::S)>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::W), decltype(GrammarSpec::W)>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::D), decltype(GrammarSpec::D)>);

// An expression as a template argument, round-tripped intact.
template <auto Body>
struct holder {
  static constexpr auto body = Body;
};
using H =
    holder<GrammarSpec::lit<"a"> + GrammarSpec::many(GrammarSpec::cr<"0-9">)>;
static_assert(
    std::is_same_v<decltype(H::body),
                   const decltype(GrammarSpec::lit<"a"> +
                                  GrammarSpec::many(GrammarSpec::cr<"0-9">))>);

// Flattening: one type whatever the parenthesisation.
static_assert(
    std::is_same_v<
        decltype((GrammarSpec::lit<"a"> +
                  GrammarSpec::lit<"b">)+GrammarSpec::lit<"c">),
        detail::Seq<detail::Lit<"a">, detail::Lit<"b">, detail::Lit<"c">>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::lit<"a"> +
                 (GrammarSpec::lit<"b"> + GrammarSpec::lit<"c">)),
        detail::Seq<detail::Lit<"a">, detail::Lit<"b">, detail::Lit<"c">>>);
static_assert(
    std::is_same_v<
        decltype((GrammarSpec::lit<"a"> | GrammarSpec::lit<"b">) |
                 GrammarSpec::lit<"c">),
        detail::Choice<detail::Lit<"a">, detail::Lit<"b">, detail::Lit<"c">>>);

// Absorption: a create in a sequence is the region over the sequence.
static_assert(std::is_same_v<
              decltype(GrammarSpec::lit<"a"> +
                       GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">) +
                       GrammarSpec::lit<"c">),
              detail::Create<ast::Node,
                             detail::Seq<detail::Lit<"a">, detail::Lit<"b">,
                                         detail::Lit<"c">>>>);

// A bare `create<T>` is an expression, the node with the empty payload, and
// the call form names a payload. The empty payload is the identity of
// concatenation.
static_assert(std::is_same_v<decltype(GrammarSpec::create<ast::Node>),
                             const detail::Create<ast::Node, detail::Epsilon>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::create<ast::Node> + GrammarSpec::lit<"b">),
              decltype(GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">))>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::lit<"a"> + GrammarSpec::create<ast::Node>),
              decltype(GrammarSpec::create<ast::Node>(GrammarSpec::lit<"a">))>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::lit<"a"> + GrammarSpec::create<ast::Node> +
                       GrammarSpec::lit<"b">),
              decltype(GrammarSpec::create<ast::Node>(GrammarSpec::lit<"a"> +
                                                      GrammarSpec::lit<"b">))>);
// ...and alone it is the empty alternative, the one thing the call form cannot
// spell: `('a' {X} | {Y})`.
static_assert(
    std::is_same_v<
        decltype((GrammarSpec::lit<"a"> + GrammarSpec::create<ast::Node>) |
                 GrammarSpec::create<ast::Mid>),
        cursiv::detail::Choice<
            cursiv::detail::Create<ast::Node, detail::Lit<"a">>,
            cursiv::detail::Create<ast::Mid, cursiv::detail::Epsilon>>>);

// A create absorbs elements up to the nest that bounds it, and each nest
// absorbs what follows up to the next one. Confluence holds: every
// parenthesisation of the same run yields the same canonical type.
namespace alg {
struct W1 : ast::Node {
  ast::Node* held = nullptr;
};
struct W2 : ast::Node {
  ast::Node* held = nullptr;
};
inline constexpr auto n1 =
    GrammarSpec::nest<W1, &W1::held>(GrammarSpec::lit<"d">);
inline constexpr auto n2 =
    GrammarSpec::nest<W2, &W2::held>(GrammarSpec::lit<"f">);

using One = detail::Seq<
    detail::Create<ast::Node, detail::Seq<detail::Lit<"a">, detail::Lit<"b">,
                                          detail::Lit<"c">>>,
    detail::Nest<W1, &W1::held,
                 detail::Seq<detail::Lit<"d">, detail::Lit<"e">>>>;
static_assert(std::is_same_v<
              decltype(GrammarSpec::lit<"a"> +
                       GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">) +
                       GrammarSpec::lit<"c"> + n1 + GrammarSpec::lit<"e">),
              One>);
static_assert(std::is_same_v<
              decltype((GrammarSpec::lit<"a"> +
                        GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">)) +
                       (GrammarSpec::lit<"c"> + n1 + GrammarSpec::lit<"e">)),
              One>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::lit<"a"> +
                       (GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">) +
                        GrammarSpec::lit<"c">)+(n1 + GrammarSpec::lit<"e">)),
              One>);

using Two = detail::Seq<
    detail::Create<ast::Node, detail::Seq<detail::Lit<"a">, detail::Lit<"b">,
                                          detail::Lit<"c">>>,
    detail::Nest<W1, &W1::held,
                 detail::Seq<detail::Lit<"d">, detail::Lit<"e">>>,
    detail::Nest<W2, &W2::held,
                 detail::Seq<detail::Lit<"f">, detail::Lit<"g">>>>;
static_assert(std::is_same_v<
              decltype(GrammarSpec::lit<"a"> +
                       GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">) +
                       GrammarSpec::lit<"c"> + n1 + GrammarSpec::lit<"e"> + n2 +
                       GrammarSpec::lit<"g">),
              Two>);
static_assert(
    std::is_same_v<
        decltype((GrammarSpec::lit<"a"> +
                  GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">) +
                  GrammarSpec::lit<"c">)+(n1 +
                                          GrammarSpec::lit<
                                              "e">)+(n2 +
                                                     GrammarSpec::lit<"g">)),
        Two>);

// Adoption: nothing creates the head, so the leading element stays bare --
// the node comes from the reference and the nest wraps what it built.
static_assert(
    std::is_same_v<decltype(GrammarSpec::ref<R1> + n1 + GrammarSpec::lit<"e">),
                   detail::Seq<detail::Ref<R1>,
                               detail::Nest<W1, &W1::held,
                                            detail::Seq<detail::Lit<"d">,
                                                        detail::Lit<"e">>>>>);

// Appending past a nest agrees with writing the whole run inside the create
// in one go: absorbing into a region re-folds that region's body.
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::create<ast::Node>(GrammarSpec::lit<"a"> + n1) +
                 GrammarSpec::lit<"e">),
        decltype(GrammarSpec::create<ast::Node>(GrammarSpec::lit<"a"> + n1 +
                                                GrammarSpec::lit<"e">))>);

// Any bracketing of one element run yields the same canonical type, even
// where a group's own elements look bare alone.
static_assert(std::is_same_v<
              decltype(GrammarSpec::lit<"a"> +
                       (GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">) +
                        GrammarSpec::lit<"c"> + n1) +
                       (GrammarSpec::lit<"e"> + n2) + GrammarSpec::lit<"g">),
              Two>);
static_assert(std::is_same_v<
              decltype((GrammarSpec::lit<"a"> +
                        GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">)) +
                       (GrammarSpec::lit<"c"> +
                        GrammarSpec::nest<W1, &W1::held>(
                            GrammarSpec::lit<"d"> + GrammarSpec::lit<"e">))),
              One>);
// A group of bare elements spliced between two nests joins the nest before
// it, one element at a time.
static_assert(
    std::is_same_v<
        decltype(n1 + (GrammarSpec::lit<"e"> + GrammarSpec::lit<"f">)+n2),
        detail::Seq<detail::Nest<W1, &W1::held,
                                 detail::Seq<detail::Lit<"d">, detail::Lit<"e">,
                                             detail::Lit<"f">>>,
                    detail::Nest<W2, &W2::held, detail::Lit<"f">>>>);
// ...and a group ending in a create followed by a group starting bare: the
// create absorbs across the splice, rightwards, with no nest to bound it.
static_assert(std::is_same_v<
              decltype((GrammarSpec::lit<"a"> +
                        GrammarSpec::create<ast::Node>(GrammarSpec::lit<"b">)) +
                       (GrammarSpec::lit<"c"> + GrammarSpec::lit<"d">)),
              detail::Create<ast::Node,
                             detail::Seq<detail::Lit<"a">, detail::Lit<"b">,
                                         detail::Lit<"c">, detail::Lit<"d">>>>);

// A long run written one `+` at a time is one flat sequence, and a run with
// nothing to absorb is not folded again at each `+`: no recursion grows with
// its length.
template <std::size_t... Is>
constexpr auto long_run(std::index_sequence<Is...>) {
  return (... + (static_cast<void>(Is), GrammarSpec::lit<"a">));
}
static_assert(detail::tl_size<detail::ExprShape<decltype(long_run(
                  std::make_index_sequence<600>{}))>::children>::value == 600);
}  // namespace alg

// Combinators, and the separated forms that spell `a (sep a)*`.
static_assert(
    std::is_same_v<decltype(GrammarSpec::option(GrammarSpec::lit<"a">)),
                   detail::Repeat<0, 1, detail::Lit<"a">>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::some(GrammarSpec::lit<"a">)),
              detail::Repeat<1, GrammarSpec::kUnbounded, detail::Lit<"a">>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::many(GrammarSpec::lit<"a">)),
              detail::Repeat<0, GrammarSpec::kUnbounded, detail::Lit<"a">>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::repeat<2, 5>(GrammarSpec::lit<"a">)),
                   detail::Repeat<2, 5, detail::Lit<"a">>>);
// A run inside a run, an option, an item that may be empty and an exact count
// stay as written.
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::many(GrammarSpec::some(GrammarSpec::lit<"a">))),
        detail::Repeat<
            0, GrammarSpec::kUnbounded,
            detail::Repeat<1, GrammarSpec::kUnbounded, detail::Lit<"a">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::some(GrammarSpec::some(GrammarSpec::lit<"a">))),
        detail::Repeat<
            1, GrammarSpec::kUnbounded,
            detail::Repeat<1, GrammarSpec::kUnbounded, detail::Lit<"a">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::option(GrammarSpec::some(GrammarSpec::lit<"a">))),
        detail::Repeat<
            0, 1,
            detail::Repeat<1, GrammarSpec::kUnbounded, detail::Lit<"a">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::many(GrammarSpec::many(GrammarSpec::lit<"a">))),
        detail::Repeat<
            0, GrammarSpec::kUnbounded,
            detail::Repeat<0, GrammarSpec::kUnbounded, detail::Lit<"a">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::some(GrammarSpec::option(GrammarSpec::lit<"a">))),
        detail::Repeat<1, GrammarSpec::kUnbounded,
                       detail::Repeat<0, 1, detail::Lit<"a">>>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::repeat<2>(
                       GrammarSpec::some(GrammarSpec::lit<"a">))),
                   detail::Repeat<2, 2,
                                  detail::Repeat<1, GrammarSpec::kUnbounded,
                                                 detail::Lit<"a">>>>);

// A commit is the item of its quantifier, and in a separated list a later
// item's prefix opens with the separator.
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::many(GrammarSpec::commit(GrammarSpec::lit<"a">,
                                                       GrammarSpec::lit<"b">))),
        detail::Repeat<0, GrammarSpec::kUnbounded,
                       detail::Commit<detail::Lit<"a">, detail::Lit<"b">>>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::repeat<1, 2>(GrammarSpec::commit(
                  GrammarSpec::lit<"a">, GrammarSpec::lit<"b">))),
              detail::Repeat<
                  1, 2, detail::Commit<detail::Lit<"a">, detail::Lit<"b">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::some(GrammarSpec::commit(GrammarSpec::lit<"a">,
                                                       GrammarSpec::lit<"b">),
                                   GrammarSpec::lit<",">)),
        detail::Seq<detail::Lit<"a">, detail::Lit<"b">,
                    detail::Repeat<0, GrammarSpec::kUnbounded,
                                   detail::Commit<detail::Seq<detail::Lit<",">,
                                                              detail::Lit<"a">>,
                                                  detail::Lit<"b">>>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::many(GrammarSpec::commit(GrammarSpec::lit<"a">,
                                                       GrammarSpec::lit<"b">),
                                   GrammarSpec::lit<",">)),
        detail::Repeat<
            0, 1,
            detail::Commit<
                detail::Lit<"a">,
                detail::Seq<
                    detail::Lit<"b">,
                    detail::Repeat<0, GrammarSpec::kUnbounded,
                                   detail::Commit<detail::Seq<detail::Lit<",">,
                                                              detail::Lit<"a">>,
                                                  detail::Lit<"b">>>>>>>);

// A rule reads a commit as its item and a condition on the exits: every exit
// is guarded by `!prefix` but the one at Max.
namespace commits {
using A = detail::Lit<"a">;
using B = detail::Lit<"b">;
using Stop = detail::Not<detail::Trigger<A>>;
static_assert(
    std::is_same_v<detail::commit_free_t<decltype(GrammarSpec::many(
                       GrammarSpec::commit(A{}, B{})))>,
                   detail::Seq<detail::Repeat<0, GrammarSpec::kUnbounded,
                                              detail::Seq<A, B>>,
                               Stop>>);
static_assert(
    std::is_same_v<detail::commit_free_t<decltype(GrammarSpec::some(
                       GrammarSpec::commit(A{}, B{})))>,
                   detail::Seq<detail::Repeat<1, GrammarSpec::kUnbounded,
                                              detail::Seq<A, B>>,
                               Stop>>);
static_assert(std::is_same_v<detail::commit_free_t<decltype(GrammarSpec::option(
                                 GrammarSpec::commit(A{}, B{})))>,
                             detail::Choice<detail::Seq<A, B>, Stop>>);
static_assert(
    std::is_same_v<
        detail::commit_free_t<decltype(GrammarSpec::flag<&ast::Node::many>(
            GrammarSpec::option(GrammarSpec::commit(A{}, B{}))))>,
        detail::Flag<&ast::Node::many,
                     detail::Choice<detail::Seq<A, B>, Stop>>>);
static_assert(
    std::is_same_v<
        detail::commit_free_t<
            decltype(GrammarSpec::repeat<1, 3>(GrammarSpec::commit(A{}, B{})))>,
        detail::Seq<
            A, B,
            detail::Choice<
                detail::Seq<A, B, detail::Choice<detail::Seq<A, B>, Stop>>,
                Stop>>>);
static_assert(std::is_same_v<
              detail::commit_free_t<
                  decltype(GrammarSpec::lit<"x"> +
                           GrammarSpec::many(GrammarSpec::commit(A{}, B{})) +
                           GrammarSpec::lit<"y">)>,
              detail::Seq<
                  detail::Lit<"x">,
                  detail::Repeat<0, GrammarSpec::kUnbounded, detail::Seq<A, B>>,
                  Stop, detail::Lit<"y">>>);
static_assert(
    std::is_same_v<detail::commit_free_t<decltype(GrammarSpec::lit<"x"> +
                                                  GrammarSpec::lit<"y">)>,
                   detail::Seq<detail::Lit<"x">, detail::Lit<"y">>>);

// ...and stands nowhere else.
static_assert(detail::holds_commit<
              decltype(GrammarSpec::many(GrammarSpec::commit(A{}, B{})))>);
static_assert(!detail::misplaced_commit<
              decltype(GrammarSpec::many(GrammarSpec::commit(A{}, B{})))>);
static_assert(
    !detail::misplaced_commit<decltype(GrammarSpec::lit<"x"> +
                                       GrammarSpec::option(GrammarSpec::some(
                                           GrammarSpec::commit(A{}, B{}),
                                           GrammarSpec::lit<",">)))>);
static_assert(
    detail::misplaced_commit<decltype(GrammarSpec::commit(A{}, B{}))>);
static_assert(detail::misplaced_commit<decltype(GrammarSpec::commit(A{}, B{}) +
                                                GrammarSpec::lit<"x">)>);
static_assert(detail::misplaced_commit<decltype(GrammarSpec::commit(A{}, B{}) |
                                                GrammarSpec::lit<"x">)>);
static_assert(detail::misplaced_commit<
              decltype(GrammarSpec::many(!GrammarSpec::commit(A{}, B{})))>);
static_assert(detail::misplaced_commit<
              decltype(GrammarSpec::repeat<2>(GrammarSpec::commit(A{}, B{})))>);
static_assert(
    !detail::holds_commit<decltype(GrammarSpec::lit<"x"> +
                                   GrammarSpec::many(GrammarSpec::lit<"y">))>);
}  // namespace commits
// `kw<".">` carries a sentinel: a factory is spelled before the grammar's
// `word_boundary` declaration exists to resolve it. Under the default the
// guard cannot fire, so the compiled form is `lit<".">`.
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::some(GrammarSpec::ref<R1>, GrammarSpec::kw<".">)),
        detail::Seq<detail::Ref<R1>,
                    detail::Repeat<
                        0, GrammarSpec::kUnbounded,
                        detail::Seq<detail::Lit<".", false, detail::WordBound>,
                                    detail::Ref<R1>>>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::many(GrammarSpec::ref<R1>, GrammarSpec::kw<".">)),
        detail::Repeat<
            0, 1,
            detail::Seq<
                detail::Ref<R1>,
                detail::Repeat<
                    0, GrammarSpec::kUnbounded,
                    detail::Seq<detail::Lit<".", false, detail::WordBound>,
                                detail::Ref<R1>>>>>>);
static_assert(std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::kw<".">)>,
                             detail::Lit<".", false, detail::WordBound>>);

// `lit<S, G>` is the custom path: the guard is an expression the lexer runs
// right after the text, held in the type exactly as spelled. Unlike `kw<>`,
// nothing checks whether it can fire.
static_assert(
    std::is_same_v<
        std::remove_cv_t<
            decltype(GrammarSpec::lit<"toto", !GrammarSpec::lit<"titi">>)>,
        detail::Lit<"toto", false, detail::Not<detail::Lit<"titi">>>>);
static_assert(
    std::is_same_v<std::remove_cv_t<
                       decltype(GrammarSpec::lit<"a", GrammarSpec::cr<"0-9">>)>,
                   detail::Lit<"a", false, detail::CpSet<0, false, "0-9">>>);

// Classes join into one class from either side, spelled in order.
static_assert(
    std::is_same_v<decltype(GrammarSpec::cr<"a-z_"> | GrammarSpec::uc::L),
                   decltype(GrammarSpec::uc::L | GrammarSpec::cr<"a-z_">)>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::cr<"$"> | GrammarSpec::uc::Nd),
        detail::CpSet<detail::cp_bit(unicode::Property::Nd), false, "$">>);
// The syntax characters are spelled `\xNN`.
static_assert(
    std::is_same_v<decltype(GrammarSpec::cr<R"(+\\-)"> | GrammarSpec::uc::Nd),
                   detail::CpSet<detail::cp_bit(unicode::Property::Nd), false,
                                 "+\\x2d\\x5c">>);

// A union is one class, and `~` complements among all characters, ill-formed
// bytes included: twice gives the class back.
static_assert(
    std::is_same_v<decltype(GrammarSpec::cr<"a-z"> | GrammarSpec::cr<"0-9">),
                   detail::CpSet<0, false, "0-9a-z">>);
static_assert(
    std::is_same_v<decltype(~(GrammarSpec::cr<"a"> | GrammarSpec::cr<"b">)),
                   detail::CpSet<0, true, "ab">>);
static_assert(
    std::is_same_v<decltype(~GrammarSpec::cr<"a"> | GrammarSpec::cr<"b">),
                   detail::CpSet<0, true, "a">>);
static_assert(
    std::is_same_v<decltype(~GrammarSpec::cr<"a"> | ~GrammarSpec::cr<"a-b">),
                   detail::CpSet<0, true, "a">>);
static_assert(
    std::is_same_v<decltype(~GrammarSpec::cr<"ab">),
                   std::remove_cv_t<decltype(GrammarSpec::cr<"^ab">)>>);
static_assert(
    std::is_same_v<decltype(~GrammarSpec::cr<"^ab">),
                   std::remove_cv_t<decltype(GrammarSpec::cr<"ab">)>>);
static_assert(std::is_same_v<decltype(~GrammarSpec::cr<"ab">),
                             detail::CpSet<0, true, "ab">>);
static_assert(std::is_same_v<decltype(~~GrammarSpec::cr<"ab">),
                             detail::CpSet<0, false, "ab">>);
static_assert(std::is_same_v<decltype(~GrammarSpec::cr<R"(\D)">),
                             detail::CpSet<0, false, "0-9">>);
static_assert(std::is_same_v<decltype(~~GrammarSpec::cr<R"(\D)">),
                             detail::CpSet<0, true, "0-9">>);

// A keyword states the boundary only where its spelling ends in the class: its
// last scalar is in it.
using XC = std::remove_cvref_t<decltype(GrammarSpec::uc::XID_Continue)>;
static_assert(detail::word_final_in<"if", XC>());
static_assert(!detail::word_final_in<"(", XC>());
static_assert(detail::word_final_in<"où", XC>());
static_assert(!detail::word_final_in<"→", XC>());
static_assert(
    detail::word_final_in<"IF", detail::CpSet<0, false, "a-z">, true>());
static_assert(!detail::word_final_in<"IF", detail::CpSet<0, false, "a-z">>());
static_assert(detail::word_final_in<
              "été", std::remove_cvref_t<
                         decltype(GrammarSpec::cr<R"(\u{80}-\u{10FFFF})">)>>());
static_assert(!detail::word_final_in<"été", detail::CpSet<0, false, "a-z">>());
static_assert(detail::word_final_in<
              "if+", std::remove_cvref_t<decltype(~GrammarSpec::uc::L)>>());

// Unary ! and & are the lookaheads, and the only `&`: the unordered group is
// `unordered(...)`, whose items stay whole -- a group given as an item is one.
template <class A, class B>
concept binary_and = requires(A a, B b) { a & b; };
static_assert(std::is_same_v<decltype(!GrammarSpec::lit<"a">),
                             detail::Not<detail::Lit<"a">>>);
static_assert(std::is_same_v<decltype(&GrammarSpec::lit<"a">),
                             detail::And<detail::Lit<"a">>>);
static_assert(!binary_and<detail::Lit<"a">, detail::Lit<"b">>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::unordered(GrammarSpec::lit<"a">,
                                                   GrammarSpec::lit<"b">,
                                                   GrammarSpec::lit<"c">)),
                   detail::Unordered<detail::Lit<"a">, detail::Lit<"b">,
                                     detail::Lit<"c">>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::unordered(
            GrammarSpec::unordered(GrammarSpec::lit<"a">,
                                   GrammarSpec::lit<"b">),
            GrammarSpec::lit<"c">)),
        detail::Unordered<detail::Unordered<detail::Lit<"a">, detail::Lit<"b">>,
                          detail::Lit<"c">>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::unordered(
                       GrammarSpec::lit<"a">,
                       GrammarSpec::unordered(GrammarSpec::lit<"b">,
                                              GrammarSpec::lit<"c">))),
                   detail::Unordered<
                       detail::Lit<"a">,
                       detail::Unordered<detail::Lit<"b">, detail::Lit<"c">>>>);
static_assert(std::is_same_v<decltype(GrammarSpec::unordered),
                             decltype(cursiv::GrammarSpec::unordered)>);

// A precedence table: `left`/`right`/`nonassoc` make a table of one, and
// `levels(...)` lists them, tightest-binding first. `>>` joins nothing.
template <class A, class B>
concept shifts = requires(A a, B b) { a >> b; };
static_assert(std::is_same_v<
              decltype(GrammarSpec::levels(
                  GrammarSpec::left(GrammarSpec::lit<"*">),
                  GrammarSpec::right(GrammarSpec::lit<"^">),
                  GrammarSpec::nonassoc(GrammarSpec::lit<"<">))),
              detail::Levels<
                  detail::BinaryLevel<Association::Left, detail::Lit<"*">>,
                  detail::BinaryLevel<Association::Right, detail::Lit<"^">>,
                  detail::BinaryLevel<Association::Non, detail::Lit<"<">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::levels(GrammarSpec::left(GrammarSpec::lit<"+">))),
        decltype(GrammarSpec::left(GrammarSpec::lit<"+">))>);
static_assert(!shifts<decltype(GrammarSpec::left(GrammarSpec::lit<"*">)),
                      decltype(GrammarSpec::left(GrammarSpec::lit<"+">))>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::nonassoc(GrammarSpec::lit<"<">)),
                   detail::Levels<detail::BinaryLevel<Association::Non,
                                                      detail::Lit<"<">>>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::levels(
                  GrammarSpec::left(GrammarSpec::lit<"*">),
                  GrammarSpec::nonassoc(GrammarSpec::lit<"<">))),
              detail::Levels<
                  detail::BinaryLevel<Association::Left, detail::Lit<"*">>,
                  detail::BinaryLevel<Association::Non, detail::Lit<"<">>>>);

// The trivia: a grammar's settings are participles, `ignored` and `hidden`,
// and the tags of a `skip()` region verbs, `ignore<>` and `hide<>`.
static_assert(std::is_same_v<GrammarSpec::ignored, TypeList<>>);
static_assert(std::is_same_v<GrammarSpec::hidden, TypeList<>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::skip(
                  GrammarSpec::ignore<R1>, GrammarSpec::hide<>,
                  GrammarSpec::lit<"a"> + GrammarSpec::lit<"b">)),
              detail::Skip<TypeList<R1>, TypeList<>,
                           detail::Seq<detail::Lit<"a">, detail::Lit<"b">>>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::skip(GrammarSpec::ignore<>,
                                              GrammarSpec::hide<R1>,
                                              GrammarSpec::lit<"a">)),
                   detail::Skip<TypeList<>, TypeList<R1>, detail::Lit<"a">>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::tight(GrammarSpec::lit<"a">)),
                   detail::Skip<TypeList<>, TypeList<>, detail::Lit<"a">>>);

// `as<X>(e)` annotates `e` with a converter: a constant, a type's default
// converter, or a callable. In a rule's body it becomes a data rule over `e`,
// whose callee may still be incomplete.
enum class Kind { one, two };
struct Late;
using detail::Rule;
struct Phrase : Rule<GrammarSpec::lit<"p">> {};
using detail::parts_conv;
using detail::text_conv;
using detail::value_conv;
static_assert(
    std::is_same_v<decltype(GrammarSpec::as<Kind::one>(GrammarSpec::lit<"+">)),
                   detail::As<value_conv<Kind::one>, detail::Lit<"+">>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::as<Kind::two>(GrammarSpec::ref<Late>)),
                   detail::As<value_conv<Kind::two>, detail::Ref<Late>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::as<Kind::one>(GrammarSpec::lit<"+">)),
        decltype(cursiv::GrammarSpec::as<Kind::one>(GrammarSpec::lit<"+">))>);
static_assert(
    std::is_same_v<
        std::remove_cv_t<decltype(Rule<GrammarSpec::as<Kind::one>(
                                      GrammarSpec::ref<Phrase>)>::body)>,
        detail::Ref<Rule<GrammarSpec::ref<Phrase>, value_conv<Kind::one>>>>);
static_assert(
    std::is_same_v<
        std::remove_cv_t<decltype(Rule<GrammarSpec::lit<"x"> +
                                       GrammarSpec::as<Kind::two>(
                                           GrammarSpec::kw<"is"> +
                                           GrammarSpec::kw<"not">)>::body)>,
        detail::Seq<
            detail::Lit<"x">,
            detail::Ref<Rule<GrammarSpec::kw<"is"> + GrammarSpec::kw<"not">,
                             value_conv<Kind::two>>>>>);
static_assert(
    std::is_same_v<cursiv::detail::rule_type_t<
                       Rule<GrammarSpec::kw<"is"> + GrammarSpec::kw<"not">,
                            value_conv<Kind::two>>>,
                   Kind>);
inline constexpr auto first_char = [](std::string_view t) { return t[0]; };
inline constexpr auto part_count = [](Parts p) { return p.size(); };
inline constexpr auto seven = [] { return 7; };
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::as<double>(GrammarSpec::some(GrammarSpec::d))),
        detail::As<double, decltype(GrammarSpec::some(GrammarSpec::d))>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::as<first_char>(GrammarSpec::lit<"x">)),
                   detail::As<text_conv<first_char>, detail::Lit<"x">>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::as<part_count>(GrammarSpec::lit<"x"> +
                                                   GrammarSpec::lit<"y">)),
              detail::As<parts_conv<part_count>,
                         detail::Seq<detail::Lit<"x">, detail::Lit<"y">>>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::as<seven>(GrammarSpec::lit<"x">)),
                   detail::As<text_conv<seven>, detail::Lit<"x">>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::as<true>(GrammarSpec::lit<"x">)),
                   detail::As<value_conv<true>, detail::Lit<"x">>>);
// Around a whole body, the conversion is the rule's own.
static_assert(std::is_same_v<GrammarSpec::terminal<GrammarSpec::as<double>(
                                 GrammarSpec::some(GrammarSpec::d))>,
                             cursiv::detail::TerminalRule<
                                 GrammarSpec::some(GrammarSpec::d), double>>);
static_assert(
    std::is_same_v<
        GrammarSpec::rule<GrammarSpec::as<Kind::one>(GrammarSpec::kw<"plus">)>,
        Rule<GrammarSpec::kw<"plus">, value_conv<Kind::one>>>);
static_assert(std::is_same_v<
              GrammarSpec::rule<GrammarSpec::as<part_count>(
                  GrammarSpec::some(GrammarSpec::d))>,
              Rule<GrammarSpec::some(GrammarSpec::d), parts_conv<part_count>>>);
static_assert(std::is_same_v<
              cursiv::detail::rule_type_t<GrammarSpec::rule<
                  GrammarSpec::as<seven>(GrammarSpec::some(GrammarSpec::d))>>,
              int>);

// `infix<Primary, T, Levels>` climbs over `T::left`, `T::op` and `T::right`
// and builds a `T`, even where a base of `T` declares the members. Naming the
// same three members after the levels spells the same rule.
namespace ast {
struct Operands {
  Node* left = nullptr;
  std::string_view op;
  Node* right = nullptr;
};
struct Binary : Operands {};
}  // namespace ast
static_assert(
    std::is_same_v<
        GrammarSpec::infix<R1, ast::Binary,
                           GrammarSpec::left(GrammarSpec::lit<"+">)>::node_type,
        ast::Binary>);
static_assert(std::is_same_v<
              GrammarSpec::infix<R1, ast::Binary,
                                 GrammarSpec::left(GrammarSpec::lit<"+">)>,
              GrammarSpec::infix<
                  R1, ast::Binary, GrammarSpec::left(GrammarSpec::lit<"+">),
                  &ast::Binary::left, &ast::Binary::op, &ast::Binary::right>>);

// The directives.
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::assign<&ast::Node::child>(GrammarSpec::ref<R1>)),
        detail::Assign<&ast::Node::child, detail::Ref<R1>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::append<&ast::Node::child>(GrammarSpec::ref<R1>)),
        detail::Append<&ast::Node::child, detail::Ref<R1>>>);
// A directive leaves hover prose on its token and preserves ordinary
// choices and trivia scopes; only a section operand needs distribution.
static_assert(
    std::is_same_v<decltype(GrammarSpec::assign<&ast::Node::many>(
                       GrammarSpec::lit<"true">.doc<"on">())),
                   detail::Assign<&ast::Node::many,
                                  detail::Doc<detail::Lit<"true">, "on">>>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::assign<&ast::Node::many>(
                       GrammarSpec::lit<"true"> | GrammarSpec::lit<"false">)),
                   detail::Assign<&ast::Node::many,
                                  detail::Choice<detail::Lit<"true">,
                                                 detail::Lit<"false">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::assign<&ast::Node::many>(
            GrammarSpec::tight(GrammarSpec::lit<"true">))),
        detail::Assign<&ast::Node::many, detail::Skip<TypeList<>, TypeList<>,
                                                      detail::Lit<"true">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::flag<&ast::Node::many>(GrammarSpec::kw<"many">)),
        detail::Flag<&ast::Node::many,
                     detail::Lit<"many", false, detail::WordBound>>>);
static_assert(std::is_same_v<
              decltype(GrammarSpec::nest<ast::Node, &ast::Node::child>(
                  GrammarSpec::lit<"x">)),
              detail::Nest<ast::Node, &ast::Node::child, detail::Lit<"x">>>);

// `through` stays one node.
static_assert(
    std::is_same_v<decltype(GrammarSpec::through(GrammarSpec::lit<"/*">,
                                                 GrammarSpec::lit<"*/">)),
                   detail::Through<detail::Lit<"/*">, detail::Lit<"*/">>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::through(GrammarSpec::lit<"/*">,
                                      GrammarSpec::lit<"*/"> +
                                          GrammarSpec::lit<"x">)),
        detail::Through<detail::Lit<"/*">,
                        detail::Seq<detail::Lit<"*/">, detail::Lit<"x">>>>);

// A section is one node; a directive over it applies to the grammar's entry.
static_assert(std::is_same_v<
              decltype(GrammarSpec::section<R1>(GrammarSpec::lit<"<">,
                                                GrammarSpec::lit<">">)),
              detail::Embed<R1, detail::Seq<detail::Lit<"<">, detail::Ref<R1>,
                                            detail::Lit<">">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::assign<&ast::Node::child>(
            GrammarSpec::section<R1>(GrammarSpec::lit<"<">,
                                     GrammarSpec::lit<">">))),
        detail::Embed<
            R1, detail::Seq<detail::Lit<"<">,
                            detail::Assign<&ast::Node::child, detail::Ref<R1>>,
                            detail::Lit<">">>>>);
static_assert(
    std::is_same_v<
        decltype(GrammarSpec::append<&ast::Node::child>(
            GrammarSpec::section<R1>(GrammarSpec::lit<"<">,
                                     GrammarSpec::lit<">">))),
        detail::Embed<
            R1, detail::Seq<detail::Lit<"<">,
                            detail::Append<&ast::Node::child, detail::Ref<R1>>,
                            detail::Lit<">">>>>);

// A class is keyed on its canonical spelling, not on the text it was written
// as: get the spelling wrong and a grammar silently parses a class it never
// declared.
template <cursiv::str Spec>
using CR = std::remove_cv_t<decltype(GrammarSpec::cr<Spec>)>;
template <std::uint64_t M, bool N, cursiv::str Sp>
constexpr std::string_view spelled(detail::CpSet<M, N, Sp>) {
  return Sp.view();
}

// What decides identity is the set, never the source text: the key is the
// set's canonical spelling, so every way of writing a class collapses onto
// one type -- and two different classes never do.

static_assert(std::is_same_v<CR<"a-z">, CR<"za-y">>);
static_assert(std::is_same_v<CR<"a-z">, CR<"a-mn-z">>);
static_assert(std::is_same_v<CR<"a-zA-Z_">, CR<"_A-Za-z">>);
static_assert(std::is_same_v<CR<"0-9">, CR<"0123456789">>);
// A negation twice, and a complement escape inside a negation, are the class
// again.
static_assert(std::is_same_v<decltype(~~GrammarSpec::cr<R"(\x00-\x1f)">),
                             CR<R"(\x00-\x1f)">>);
static_assert(std::is_same_v<CR<R"(^\D)">, CR<"0-9">>);
// Different sets stay different types, including neighbours one byte apart.
static_assert(!std::is_same_v<CR<"a-z">, CR<"a-y">>);
static_assert(!std::is_same_v<CR<"a-z">, CR<"A-Z">>);
static_assert(!std::is_same_v<CR<"a-z">, CR<"^a-z">>);
static_assert(!std::is_same_v<CR<R"(\x00)">, CR<"">>);

// The key is the readable form: the text a backtrace, `nm -C` and a compiler
// diagnostic show.
static_assert(spelled(GrammarSpec::cr<"za-y">) == "a-z");
static_assert(spelled(GrammarSpec::cr<"a-zA-Z0-9_">) == "0-9A-Z_a-z");
static_assert(spelled(GrammarSpec::cr<" \t\r\n\f\v">) == "\\x09-\\x0d ");
static_assert(spelled(GrammarSpec::cr<"^\n\r">) == "\\x0a\\x0d");
// A two-character run spells its characters; three or more spell a range.
static_assert(spelled(GrammarSpec::cr<"ab">) == "ab");
static_assert(spelled(GrammarSpec::cr<"abc">) == "a-c");
// `-`, `^` and `\` are always escaped, so the only bare `-` in a key is a range
// operator.
static_assert(spelled(GrammarSpec::cr<R"(\x2d-\x2f)">) == "\\x2d-/");
// Past ASCII, a scalar is spelled by its width.
static_assert(spelled(GrammarSpec::cr<"é">) == "\\xe9");
static_assert(spelled(GrammarSpec::cr<"€">) == "\\u20ac");
static_assert(spelled(GrammarSpec::cr<"😀">) == "\\u{1f600}");
static_assert(spelled(GrammarSpec::cr<R"(\u{80}-\u{10FFFF})">) ==
              "\\x80-\\u{10ffff}");

static_assert(
    std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::ikw<"and">)>,
                   detail::Lit<"and", true, detail::WordBound>>);

// The generic classes exist and are CpSets (usable by every grammar).
static_assert(
    std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::s)>,
                   std::remove_cv_t<decltype(GrammarSpec::cr<R"(\s)">)>>);
static_assert(!std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::w)>,
                              std::remove_cv_t<decltype(GrammarSpec::d)>>);

// A set's key reads back as that set: every singleton, the ranges around
// the encodings' edges, and 20 000 random sets from one seed.
std::string key_of(const cursiv::detail::ClassRanges& r) {
  std::string out;
  r.spell([&out](char c) { out.push_back(c); });
  return out;
}

bool round_trips(const cursiv::detail::ClassRanges& r) {
  return cursiv::detail::ClassRanges::of(key_of(r)).r == r.r;
}

int sweep_the_round_trip() {
  int bad = 0;
  const auto check = [&bad](cursiv::detail::ClassRanges r) {
    r.merge();
    if (round_trips(r)) return;
    if (++bad <= 5)
      std::printf("FAIL round trip: key [%s]\n", key_of(r).c_str());
  };
  const char32_t edges[] = {0,      1,      0x2c,    0x2d,    0x2e,  0x5b,
                            0x5c,   0x5d,   0x5e,    0x5f,    0x7e,  0x7f,
                            0x80,   0xff,   0x100,   0x7ff,   0x800, 0xd7ff,
                            0xe000, 0xffff, 0x10000, 0x10ffff};
  for (const char32_t lo : edges)
    for (const char32_t hi : edges)
      if (lo <= hi) check({{{lo, hi}}});
  std::uint64_t seed = 0x9e3779b97f4a7c15ull;
  const auto next = [&seed] {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return seed >> 33;
  };
  for (int k = 0; k < 20000; ++k) {
    cursiv::detail::ClassRanges r;
    for (unsigned n = 1 + next() % 6; n-- > 0;) {
      const unsigned span = next() % 4;
      const char32_t top = span == 0   ? 0x80
                           : span == 1 ? 0x800
                           : span == 2 ? 0xd800
                                       : 0x110000;
      char32_t lo = static_cast<char32_t>(next() % top);
      char32_t hi =
          std::min<char32_t>(lo + static_cast<char32_t>(next() % 40), top - 1);
      if (span == 3 && lo >= 0xd800 && lo <= 0xdfff)
        lo = 0xe000, hi = std::max(hi, lo);
      if (hi >= 0xd800 && hi <= 0xdfff) hi = 0xd7ff;
      if (lo <= hi) r.r.push_back({lo, hi});
    }
    check(std::move(r));
  }
  if (bad == 0) std::printf("expr_test: class spelling round trip OK\n");
  return bad;
}

void run() {
  if (sweep_the_round_trip() != 0) ++cursiv::test::failures;
}

}  // namespace expr

namespace source_test {
using namespace cursiv;
using cursiv::engine::gen::dump_wrapped;
using cursiv::engine::gen::GrammarDump;
namespace left {
struct ID : cursiv::detail::TerminalRule<GrammarSpec::lit<"left">> {};
}  // namespace left
namespace right {
struct ID : cursiv::detail::TerminalRule<GrammarSpec::lit<"right">> {};
}  // namespace right
struct Node : AstNode {
  string_view ID;
};
struct G : GrammarSpec {
  struct z : terminal<lit<"ignored">> {};
  struct Atom : rule<ref<left::ID> + ref<right::ID>> {};
  struct Recursive;
  struct Branch : rule<ref<Atom> + option(ref<Recursive>)> {};
  struct Recursive : rule<ref<Branch> | ref<Atom>> {};
  struct TextOnly : rule<assign<&Node::ID>(lit<"ID">) + cr<"z">> {};
  struct Root : rule<ref<Recursive> + ref<TextOnly>> {};
  using entry = Root;
  using ignored = z;
};
struct Overridden : extends<G> {
  using overrides = list<replace<left::ID, terminal<ref<right::ID>>>>;
};

// The same data layout as emitted source, with storage owned by this fixture.
struct Source {
  GrammarDump dump;
  std::string wrapped;
  std::vector<cursiv::detail::GrammarSourceRule> rules;
  explicit Source(GrammarDump value)
      : dump(std::move(value)), wrapped(dump_wrapped(dump.text)) {
    for (const auto& rule : dump.rules)
      rules.push_back(
          {rule.name, std::string_view(dump.text).substr(rule.begin, rule.size),
           rule.dependencies});
  }
  DefaultGrammarSource service() const {
    return DefaultGrammarSource({wrapped, rules});
  }
};

void exact_dependencies_and_cycles() {
  Source fixture(support::dump_indexed<G>());
  const auto source = fixture.service();
  CHECK(source.grammarText() == dump_wrapped(support::dump_compiled<G>()));
  CHECK(source.ruleNames().front() == "Root");
  CHECK(source.ruleText("missing").empty());
  CHECK(source.ruleClosure("missing", cursiv::kNoCancel).empty());

  // Neither the member ID, the quoted ID nor the charset z calls a rule.
  CHECK(source.ruleClosure("TextOnly", cursiv::kNoCancel) ==
        source.ruleText("TextOnly"));
  CHECK(source.ruleText("z").starts_with("terminal z:"));
  CHECK(source.ruleText("source_test::right::ID") ==
        "terminal source_test::right::ID: 'right';");
  const std::string atom =
      std::string(source.ruleText("Atom")) + '\n' +
      std::string(source.ruleText("ID")) + '\n' +
      std::string(source.ruleText("source_test::right::ID"));
  CHECK(source.ruleClosure("Atom", cursiv::kNoCancel) == atom);

  // The diamond reaches Atom twice and the cycle reaches Recursive again;
  // each rule appears only once, in first-encounter order.
  CHECK(source.ruleClosure("Recursive", cursiv::kNoCancel) ==
        std::string(source.ruleText("Recursive")) + '\n' +
            std::string(source.ruleText("Branch")) + '\n' + atom);
}

void overrides_change_the_graph() {
  Source fixture(support::dump_indexed<Overridden>());
  const auto source = fixture.service();
  CHECK(source.ruleClosure("ID", cursiv::kNoCancel) ==
        std::string(source.ruleText("ID")) + '\n' +
            std::string(source.ruleText("source_test::right::ID")));
}
}  // namespace source_test

namespace grammar_source {

void run() {
  source_test::exact_dependencies_and_cycles();
  source_test::overrides_change_the_graph();
}

}  // namespace grammar_source

// Which rule a reference names once a derived grammar has had its say, all
// as `static_assert`s: the resolution is a type function.
namespace grammar_utils {

namespace {

using namespace cursiv;

// The base: one terminal, one rule, one entry.
struct Doc : GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  struct Word : rule<ref<ID>> {};
  struct Root : rule<ref<Word> + many(lit<","> + ref<Word>)> {};
  using entry = Root;
  using ignored = WS;
};

template <class R>
using base_body = std::remove_cv_t<decltype(R::body)>;

// A sequence spliced into a sequence rebuilds flat: what `super` stands for
// does not become a nested part. This says the expected shape without
// respelling the base's own parts.
template <class Body, class... Tail>
struct spliced;
template <class... Bs, class... Tail>
struct spliced<detail::Seq<Bs...>, Tail...> {
  using type = detail::Seq<Bs..., Tail...>;
};
template <class Body, class... Tail>
using spliced_t = typename spliced<Body, Tail...>::type;

// Identity, not a forwarding wrapper: a new type here would double every
// instantiation keyed on the rule, for a grammar that overrides nothing.

using Plain = detail::ResolveOverride<Doc>;

static_assert(std::same_as<Plain::rule<Doc::ID>, Doc::ID>);
static_assert(std::same_as<Plain::rule<Doc::Root>, Doc::Root>);
static_assert(std::same_as<Plain::entry, Doc::Root>);
static_assert(!Plain::overrides<Doc::ID>);
static_assert(!Plain::overrides<Doc::Root>);

struct Wide : extends<Doc> {
  using overrides =
      list<replace<Doc::ID, terminal<cr<"a-zA-Z_$"> + many(w | lit<"$">)>>>;
};

using Wid = detail::ResolveOverride<Wide>;

static_assert(Wid::overrides<Doc::ID>);
// The override is a new type that remembers the rule it stands for: a
// diagnostic names the rule the author wrote.
static_assert(!std::same_as<Wid::rule<Doc::ID>, Doc::ID>);
static_assert(std::same_as<Wid::rule<Doc::ID>::declared, Doc::ID>);
// A terminal stays a terminal -- a kind change is refused where it is spelled.
static_assert(std::same_as<Wid::rule<Doc::ID>::kind, Doc::ID::kind>);
// The body is the override's, and it is not the base's.
static_assert(std::same_as<Wid::body<Doc::ID>,
                           decltype(GrammarSpec::cr<"a-zA-Z_$"> +
                                    GrammarSpec::many(GrammarSpec::w |
                                                      GrammarSpec::lit<"$">))>);
static_assert(!std::same_as<Wid::body<Doc::ID>, Plain::body<Doc::ID>>);
// ...and what nothing restates is still itself, in the same grammar.
static_assert(std::same_as<Wid::rule<Doc::Word>, Doc::Word>);

// Splicing produces the type the same text spelled out produces. A shape the
// splice builds and the DSL never would -- a choice nested inside a choice,
// say -- is a different grammar to everything downstream.

// The three body shapes an override can stand over, as a terminal and as a
// rule: splicing works the same for both.
struct Shapes : GrammarSpec {
  struct SeqT : terminal<lit<"a"> + lit<"b">> {};
  struct SeqR : rule<lit<"a"> + lit<"b">> {};
  struct AltT : terminal<lit<"a"> | lit<"b">> {};
  struct AltR : rule<lit<"a"> | lit<"b">> {};
  struct OneT : terminal<lit<"a">> {};
  struct OneR : rule<lit<"a">> {};
  using entry = SeqR;
};

// ...and what the author would have written instead of overriding.
struct Spelled : GrammarSpec {
  struct SeqThenZ : terminal<lit<"a"> + lit<"b"> + lit<"z">> {};
  struct ZThenSeq : terminal<lit<"z"> + lit<"a"> + lit<"b">> {};
  struct AltThenZ : terminal<(lit<"a"> | lit<"b">)+lit<"z">> {};
  struct SeqOrZ : terminal<(lit<"a"> + lit<"b">) | lit<"z">> {};
  struct AltOrZ : terminal<lit<"a"> | lit<"b"> | lit<"z">> {};
  struct ManyOne : terminal<many(lit<"a">)> {};
  using entry = SeqThenZ;
};

#define CURSIV_OV(NAME, RULE, KIND, ...)                              \
  struct NAME : extends<Shapes> {                                     \
    using overrides = list<replace<Shapes::RULE, KIND<__VA_ARGS__>>>; \
  };

CURSIV_OV(BareT, SeqT, terminal, super)
CURSIV_OV(BareR, AltR, rule, super)
CURSIV_OV(CatSeqT, SeqT, terminal, super + lit<"z">)
CURSIV_OV(CatSeqR, SeqR, rule, super + lit<"z">)
CURSIV_OV(CatAltT, AltT, terminal, super + lit<"z">)
CURSIV_OV(CatAltR, AltR, rule, super + lit<"z">)
CURSIV_OV(PreSeqT, SeqT, terminal, lit<"z"> + super)
CURSIV_OV(AltSeqT, SeqT, terminal, super | lit<"z">)
CURSIV_OV(AltSeqR, SeqR, rule, super | lit<"z">)
CURSIV_OV(AltAltT, AltT, terminal, super | lit<"z">)
CURSIV_OV(AltAltR, AltR, rule, super | lit<"z">)
CURSIV_OV(RepOneR, OneR, rule, many(super))

#undef CURSIV_OV

template <class G, class R>
using eff = typename detail::ResolveOverride<G>::template body<R>;

// Substituting an empty creation must preserve its boundary: the suffix is
// outside `super`, even though spelling `create<N> + suffix` would absorb it.
struct EmptyCreation : GrammarSpec {
  struct Node : AstNode {};
  struct Root : rule<create<Node>> {};
  using entry = Root;
};
struct SuffixedCreation : extends<EmptyCreation> {
  using overrides =
      list<replace<EmptyCreation::Root, rule<super + lit<"suffix">>>>;
};
static_assert(std::same_as<
              eff<SuffixedCreation, EmptyCreation::Root>,
              detail::Seq<detail::Create<EmptyCreation::Node, detail::Epsilon>,
                          detail::Lit<"suffix">>>);

// A bare `super` gives the base body back, whatever its shape.
static_assert(std::same_as<eff<BareT, Shapes::SeqT>, base_body<Shapes::SeqT>>);
static_assert(std::same_as<eff<BareR, Shapes::AltR>, base_body<Shapes::AltR>>);

// Sequence into sequence: it joins, on either side.
static_assert(
    std::same_as<eff<CatSeqT, Shapes::SeqT>, base_body<Spelled::SeqThenZ>>);
static_assert(
    std::same_as<eff<CatSeqR, Shapes::SeqR>, base_body<Spelled::SeqThenZ>>);
static_assert(
    std::same_as<eff<PreSeqT, Shapes::SeqT>, base_body<Spelled::ZThenSeq>>);
// A choice into a sequence is a part, not a join: `(a|b) + z` has two parts.
static_assert(
    std::same_as<eff<CatAltT, Shapes::AltT>, base_body<Spelled::AltThenZ>>);
static_assert(
    std::same_as<eff<CatAltR, Shapes::AltR>, base_body<Spelled::AltThenZ>>);

// Choice into choice: it joins, so the rule keeps three alternatives and not
// two -- a nested choice would change what every walk downstream counts.
static_assert(
    std::same_as<eff<AltAltT, Shapes::AltT>, base_body<Spelled::AltOrZ>>);
static_assert(
    std::same_as<eff<AltAltR, Shapes::AltR>, base_body<Spelled::AltOrZ>>);
// ...and a sequence into a choice is one branch, not three.
static_assert(
    std::same_as<eff<AltSeqT, Shapes::SeqT>, base_body<Spelled::SeqOrZ>>);
static_assert(
    std::same_as<eff<AltSeqR, Shapes::SeqR>, base_body<Spelled::SeqOrZ>>);

// A `super` under a repetition is spliced where it stands.
static_assert(
    std::same_as<eff<RepOneR, Shapes::OneR>, base_body<Spelled::ManyOne>>);

// A terminal and a rule splice the same: splicing depends on the body, not the
// kind, and the override keeps the kind.
static_assert(
    std::same_as<eff<CatSeqT, Shapes::SeqT>, eff<CatSeqR, Shapes::SeqR>>);
static_assert(
    std::same_as<eff<AltAltT, Shapes::AltT>, eff<AltAltR, Shapes::AltR>>);
static_assert(
    std::same_as<detail::ResolveOverride<CatSeqT>::rule<Shapes::SeqT>::kind,
                 Shapes::SeqT::kind>);
static_assert(
    std::same_as<detail::ResolveOverride<CatSeqR>::rule<Shapes::SeqR>::kind,
                 Shapes::SeqR::kind>);

struct Thrice : extends<CatSeqT> {
  using overrides = list<replace<Shapes::SeqT, terminal<super + lit<"y">>>>;
};

struct SpelledTwice : GrammarSpec {
  struct Body : terminal<lit<"a"> + lit<"b"> + lit<"z"> + lit<"y">> {};
  using entry = Body;
};

static_assert(detail::ResolveOverride<Thrice>::overrides<Shapes::SeqT>);
static_assert(
    std::same_as<eff<Thrice, Shapes::SeqT>, base_body<SpelledTwice::Body>>);

// A grandchild that restates nothing still sees what its parents made
// effective: the question is asked of the grammar, and it answers up the chain.
struct Quiet : extends<Thrice> {};

static_assert(detail::ResolveOverride<Quiet>::overrides<Shapes::SeqT>);
static_assert(
    std::same_as<eff<Quiet, Shapes::SeqT>, eff<Thrice, Shapes::SeqT>>);
static_assert(
    std::same_as<detail::ResolveOverride<Quiet>::rule<Shapes::SeqT>,
                 detail::ResolveOverride<Thrice>::rule<Shapes::SeqT>>);

// A diamond is legal while only one side restates the rule; the other's
// silence is not a competing answer. Two would be refused where they join.

struct Untouched : extends<Shapes> {};

struct Merged : extends<CatSeqT, Untouched> {};

static_assert(detail::ResolveOverride<Merged>::overrides<Shapes::SeqT>);
static_assert(
    std::same_as<eff<Merged, Shapes::SeqT>, eff<CatSeqT, Shapes::SeqT>>);
static_assert(
    std::same_as<detail::ResolveOverride<Merged>::rule<Shapes::SeqT>,
                 detail::ResolveOverride<CatSeqT>::rule<Shapes::SeqT>>);
static_assert(std::same_as<detail::ResolveOverride<Merged>::rule<Shapes::AltR>,
                           Shapes::AltR>);

// ...and while both sides reach one override through their common ancestor:
// they restate nothing, so there is one answer and not two.
struct Left : extends<Thrice> {};
struct Right : extends<Thrice> {};
struct Joined : extends<Left, Right> {};

static_assert(detail::ResolveOverride<Joined>::overrides<Shapes::SeqT>);
static_assert(
    std::same_as<eff<Joined, Shapes::SeqT>, eff<Thrice, Shapes::SeqT>>);
static_assert(
    std::same_as<detail::ResolveOverride<Joined>::rule<Shapes::SeqT>,
                 detail::ResolveOverride<Thrice>::rule<Shapes::SeqT>>);

// `Overridden` takes the override's declaration: what the override states of
// itself -- its slot, and the converter the slot carries -- is what the rule
// answers, the base's only where the override restates neither.

struct Tagged;

struct Slotted : extends<Doc> {
  using overrides = list<replace<Doc::ID, terminal<as<Tagged>(super)>>>;
};

static_assert(
    std::same_as<detail::ResolveOverride<Slotted>::rule<Doc::ID>::slot,
                 TypeList<Tagged>>);
static_assert(std::same_as<Plain::rule<Doc::ID>::slot, TypeList<>>);

// Two sides that restate a rule apart join where a grammar restates it once
// more, as the refusal advises: a body with no `super` needs neither side's.
struct Chosen : extends<CatSeqT, PreSeqT> {
  using overrides = list<replace<Shapes::SeqT, terminal<lit<"a">>>>;
};

static_assert(detail::ResolveOverride<Chosen>::overrides<Shapes::SeqT>);
static_assert(std::same_as<eff<Chosen, Shapes::SeqT>, base_body<Shapes::OneT>>);

// ...and where one side states a converter and the other none, the
// restatement states its own.
struct Retagged : extends<Slotted, Wide> {
  using ignored = Doc::WS;
  using overrides = list<replace<Doc::ID, terminal<as<Tagged>(lit<"id">)>>>;
};

static_assert(
    std::same_as<detail::ResolveOverride<Retagged>::rule<Doc::ID>::slot,
                 TypeList<Tagged>>);

// ...and where both sides state one converter apart, it may state none.
struct Twin : extends<Doc> {
  using overrides = list<replace<Doc::ID, terminal<as<Tagged>(super)>>>;
};

struct Twins : extends<Slotted, Twin> {
  using ignored = Doc::WS;
  using overrides = list<replace<Doc::ID, terminal<lit<"id">>>>;
};

static_assert(
    std::same_as<detail::ov::slot_holder<
                     detail::ResolveOverride<Twins>::rule<Doc::ID>>::type::slot,
                 TypeList<Tagged>>);

// A replacement may target a rule outside the entry.
struct Elsewhere : GrammarSpec {
  struct Never : terminal<lit<"never">> {};
};

struct Reaching : extends<Doc> {
  using overrides = list<replace<Elsewhere::Never, terminal<lit<"always">>>>;
};

static_assert(detail::ResolveOverride<Reaching>::overrides<Elsewhere::Never>);
static_assert(!detail::ResolveOverride<Reaching>::overrides<Doc::ID>);
static_assert(
    std::same_as<detail::ResolveOverride<Reaching>::rule<Doc::ID>, Doc::ID>);

struct Made;

struct Built : GrammarSpec {
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  struct Node : rule<create<Made>(ref<ID>)> {};
  using entry = Node;
};

static_assert(std::same_as<detail::ResolveOverride<Built>::body<Built::Node>,
                           detail::Ref<Built::ID>>);

// `MaterializeCreate`: the creation a node rule implies, spelled out first
// in its body.

namespace mk {

struct Node : cursiv::AstNode {
  string_view name;
};

struct G : GrammarSpec {
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  // No alternative heads itself: the rule needs the creation.
  struct Plain : rule<assign<&Node::name>(ref<ID>)> {};
  // Every alternative already heads itself.
  struct Both : rule<create<Node>(lit<"+">) | create<Node>(lit<"1">)> {};
  // One does, one does not.
  struct Mixed : rule<create<Node>(lit<"+">) | assign<&Node::name>(ref<ID>)> {};
  // A rule that builds no node needs none.
  struct Data : rule<ref<ID>> {};
  using entry = Plain;
};

// The same language with the creation spelled out. It shares `G::ID`, so the
// two bodies differ in nothing but where the creation was written.
struct Spelled : GrammarSpec {
  struct Plain : rule<create<Node>(assign<&Node::name>(ref<G::ID>))> {};
  struct Mixed : rule<create<Node>(lit<"+">) |
                      create<Node>(assign<&Node::name>(ref<G::ID>))> {};
  using entry = Plain;
};

using M = detail::Normalize<G>;
using R = detail::ResolveOverride<G>;

// A body's alternatives, each asked whether it heads itself. This is the
// invariant the transformation exists to establish.
template <class B>
inline constexpr bool every_alt_heads = detail::mat::look_heads<B>;
template <class... As>
inline constexpr bool every_alt_heads<detail::Choice<As...>> =
    (detail::mat::look_heads<As> && ...);

// Nothing headed it: the whole alternative becomes the region of one creation.
static_assert(M::rewritten<G::Plain>);
static_assert(
    std::same_as<M::body<G::Plain>, detail::Create<Node, R::body<G::Plain>>>);
// Written or implied, the creation gives one body: a root `create` is
// dropped, so both arrive here needing one.
static_assert(std::same_as<M::body<G::Plain>,
                           detail::Normalize<Spelled>::body<Spelled::Plain>>);

// Every alternative headed itself: nothing to do, and the body is untouched.
static_assert(!M::rewritten<G::Both>);
static_assert(std::same_as<M::body<G::Both>, R::body<G::Both>>);

// One branch needed it: the other keeps the creation it spelled, and the arity
// of the choice does not move -- an alternative in is an alternative out.
static_assert(M::rewritten<G::Mixed>);
static_assert(std::same_as<M::body<G::Mixed>,
                           detail::Normalize<Spelled>::body<Spelled::Mixed>>);

// A rule that builds no node, and a terminal, need none.
static_assert(!M::rewritten<G::Data>);
static_assert(!M::rewritten<G::ID>);
static_assert(std::same_as<M::body<G::ID>, R::body<G::ID>>);

// "Alternative" is not a shape a rule must have: a body that is one sequence
// is one alternative, and it heads itself or it does not.

struct Flat : GrammarSpec {
  struct Sub : rule<create<Node>(ref<G::ID>)> {};
  // Nothing in the sequence heads it.
  struct SeqPlain : rule<lit<"a"> + assign<&Node::name>(ref<G::ID>)> {};
  // A `create` written inside a sequence absorbs its neighbours, so the
  // declared body is already headed -- and being at the root, it is dropped
  // before this reads it, and put back over the same region.
  struct SeqInner : rule<lit<"a"> + create<Node>(ref<G::ID>) + lit<"b">> {};
  // The head comes from the callee, and the rule adopts it.
  struct RefAdopt : rule<ref<Sub>> {};
  // A repetition that may match nothing heads nothing...
  struct RepMany : rule<create<Node> + many(assign<&Node::name>(ref<G::ID>))> {
  };
  using entry = SeqPlain;
};

using F = detail::Normalize<Flat>;
using FR = detail::ResolveOverride<Flat>;

static_assert(F::rewritten<Flat::SeqPlain>);
static_assert(
    std::same_as<
        F::body<Flat::SeqPlain>,
        detail::Create<Node, detail::Seq<detail::Lit<"a">,
                                         detail::Assign<&Node::name,
                                                        detail::Ref<G::ID>>>>>);

// The absorbed create came back over exactly the region it had claimed.
static_assert(std::same_as<F::body<Flat::SeqInner>, base_body<Flat::SeqInner>>);

static_assert(!F::rewritten<Flat::RefAdopt>);
static_assert(std::same_as<F::body<Flat::RefAdopt>, detail::Ref<Flat::Sub>>);

static_assert(F::rewritten<Flat::RepMany>);
// Each further turn of a repetition of a head is a head of its own.
static_assert(
    !detail::mat::look<detail::Repeat<1, 1, detail::Ref<Flat::Sub>>>::inside);
static_assert(detail::mat::look<detail::Repeat<
                  1, GrammarSpec::kUnbounded, detail::Ref<Flat::Sub>>>::inside);

// ...and every one of them heads itself afterwards.
static_assert(every_alt_heads<F::body<Flat::SeqPlain>>);
static_assert(every_alt_heads<F::body<Flat::SeqInner>>);
static_assert(every_alt_heads<F::body<Flat::RefAdopt>>);
static_assert(every_alt_heads<F::body<Flat::RepMany>>);

// A nest makes its wrapper the current node, so the head creation claims
// only what stands before it, and its type is what the head writes.

namespace nst {

// `cursiv::Extends` and not plain inheritance: the deduction walks a node's
// bases through `AstBases`, and a common base it cannot see is a common base
// it answers `void` for.
struct Inner : cursiv::Extends<cursiv::AstNode> {
  string_view name;
};
struct Wrap : cursiv::Extends<Inner> {
  Inner* inner = nullptr;
};

struct G : GrammarSpec {
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  // The head is written, then wrapped.
  struct AN : rule<assign<&Inner::name>(ref<ID>) +
                   nest<Wrap, &Wrap::inner>(lit<"!">)> {};
  // ...and wrapped again on every turn.
  struct ANR : rule<assign<&Inner::name>(ref<ID>) +
                    many(nest<Wrap, &Wrap::inner>(lit<"!">))> {};
  using entry = AN;
};

using M = detail::Normalize<G>;
using R = detail::ResolveOverride<G>;

// The head is the class declaring the members written, an `Inner`; the rule
// returns the wrapper, a `Wrap`.
static_assert(std::same_as<cursiv::detail::rule_type_t<R::rule<G::AN>>, Wrap>);
static_assert(
    std::same_as<
        M::body<G::AN>,
        detail::Seq<detail::Create<Inner, detail::Assign<&Inner::name,
                                                         detail::Ref<G::ID>>>,
                    detail::Nest<Wrap, &Wrap::inner, detail::Lit<"!">>>>);

// A repetition holding a nest sets the same boundary, which the DSL's
// algebra alone would lose.
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::ANR>>, Inner>);
static_assert(
    std::same_as<
        M::body<G::ANR>,
        detail::Seq<detail::Create<Inner, detail::Assign<&Inner::name,
                                                         detail::Ref<G::ID>>>,
                    detail::Repeat<
                        0, static_cast<std::size_t>(-1),
                        detail::Nest<Wrap, &Wrap::inner, detail::Lit<"!">>>>>);

//     A returns A : name=ID | ref<B>;   where B's class derives from A
// One branch writes the head and needs a creation, the other has it built and
// needs none: the alternative, not the rule, is the unit.

struct Sub : cursiv::Extends<Inner> {
  string_view extra;
};
struct Apart : cursiv::Extends<cursiv::AstNode> {
  string_view x;
};

struct Fam : GrammarSpec {
  struct BRule : rule<create<Sub>(assign<&Sub::extra>(ref<G::ID>))> {};
  struct ARule : rule<assign<&Inner::name>(ref<G::ID>) | ref<BRule>> {};
  // The reference leaves the family altogether: the common base is all the
  // rule can answer, and it still bases what the branch builds.
  struct ORule : rule<create<Apart>(assign<&Apart::x>(ref<G::ID>))> {};
  struct Mixed
      : rule<create<Inner>(assign<&Inner::name>(ref<G::ID>)) | ref<ORule>> {};
  using entry = ARule;
};

using FM = detail::Normalize<Fam>;

// The rule answers what both branches are: the class the writes name, and the
// one the callee builds -- their common base, which here is the first.
static_assert(std::same_as<cursiv::detail::rule_type_t<Fam::ARule>, Inner>);

// One branch needs a creation, the other does not. `ref<BRule>` is a head:
// `Inner` bases `Sub`, so the rule adopts what the callee built; wrapping it
// would put a second node over the first.
static_assert(FM::rewritten<Fam::ARule>);
static_assert(
    std::same_as<FM::body<Fam::ARule>,
                 detail::Choice<
                     detail::Create<Inner, detail::Assign<&Inner::name,
                                                          detail::Ref<G::ID>>>,
                     detail::Ref<Fam::BRule>>>);
static_assert(detail::mat::look_heads<FM::body<Fam::ARule>>);

// A branch that leaves the family: the rule can only answer the base both
// share, and a reference to a class it bases is a head all the same.
static_assert(
    std::same_as<cursiv::detail::rule_type_t<Fam::Mixed>, cursiv::AstNode>);
static_assert(!FM::rewritten<Fam::Mixed>);

// `ref<A> + many(nest<&B::a>(...))` where A builds a node: a postfix
// chain. The rule adopts the callee's head and needs no creation.

struct Chain : GrammarSpec {
  struct ARule : rule<create<Inner>(assign<&Inner::name>(ref<G::ID>))> {};
  // The head is adopted...
  struct Post : rule<ref<ARule> + many(nest<&Wrap::inner>(lit<"!">))> {};
  using entry = Post;
};

using CM = detail::Normalize<Chain>;

// The rule answers what both paths are: the node the callee built, and the
// wrapper the chain leaves -- their common base.
static_assert(std::same_as<cursiv::detail::rule_type_t<Chain::Post>, Inner>);

// No creation is needed, and the body is untouched.
static_assert(!CM::rewritten<Chain::Post>);
static_assert(std::same_as<CM::body<Chain::Post>,
                           detail::ResolveOverride<Chain>::body<Chain::Post>>);
static_assert(detail::mat::look_heads<CM::body<Chain::Post>>);

// One head, then a chain of wrappers:
//     [bare...] [Create<T, ...>] Nest<W1, ...> Nest<W2, ...> ...
// Only a nest with nothing in front of it is this stage's to catch.
template <class A>
inline constexpr bool one_head =
    !detail::mat::chain<typename detail::mat::alt_parts<A>::type>::twice &&
    !detail::mat::chain<typename detail::mat::alt_parts<A>::type>::bare;

struct Shape : GrammarSpec {
  // A written head, then two wrappers in a row: the second buries the first.
  struct Two
      : rule<assign<&Inner::name>(ref<G::ID>) + nest<&Wrap::inner>(lit<"!">) +
             nest<&Wrap::inner>(lit<"?">)> {};
  // A head that only a repetition can make, and it must run at least once.
  struct Some : rule<create<Wrap> + some(nest<&Wrap::inner>(lit<"!">))> {};
  using entry = Two;
};

using ShM = detail::Normalize<Shape>;

// One branch of a nested choice, or a call to a rule of the family, is a
// second head:
//   create<N>(a) + (create<N>(b) | 'c')   refused
//   create<N>(a) + (ref<B>       | 'c')   refused, B building a node
//   create<N>(a) + ('c'          | 'd')   legal
static_assert(
    !one_head<detail::Create<
        Inner,
        detail::Seq<detail::Lit<"a">,
                    detail::Choice<detail::Create<Inner, detail::Lit<"b">>,
                                   detail::Lit<"c">>>>>);
static_assert(
    one_head<detail::Create<
        Inner,
        detail::Seq<detail::Lit<"a">,
                    detail::Choice<detail::Lit<"c">, detail::Lit<"d">>>>>);

// A chain of nests is one head and N wrappers: the second nest has the first
// one's wrapper in front of it, which is a current node like any other.
static_assert(one_head<ShM::body<Shape::Two>>);
static_assert(
    std::same_as<
        ShM::body<Shape::Two>,
        detail::Seq<detail::Create<Inner, detail::Assign<&Inner::name,
                                                         detail::Ref<G::ID>>>,
                    detail::Nest<Wrap, &Wrap::inner, detail::Lit<"!">>,
                    detail::Nest<Wrap, &Wrap::inner, detail::Lit<"?">>>>);

// ...and the shape holds after the stage for the ones seen above.
static_assert(one_head<ShM::body<Shape::Some>>);
static_assert(one_head<FM::body<Fam::ARule>>);
static_assert(one_head<CM::body<Chain::Post>>);

// `nest<T, &T::f>` names the wrapper; `nest<&T::f>` lets the member name it.
// A pointer to member already says which class it belongs to.

struct Two : GrammarSpec {
  struct Long : rule<assign<&Inner::name>(ref<G::ID>) +
                     nest<Wrap, &Wrap::inner>(lit<"!">)> {};
  struct Short
      : rule<assign<&Inner::name>(ref<G::ID>) + nest<&Wrap::inner>(lit<"!">)> {
  };
  using entry = Long;
};

// The same node, so everything downstream reads one shape.
static_assert(std::same_as<base_body<Two::Long>, base_body<Two::Short>>);
static_assert(std::same_as<detail::Normalize<Two>::body<Two::Long>,
                           detail::Normalize<Two>::body<Two::Short>>);

// A member declared in a base names that base: `&Wrap::name` is an
// `Inner` member, so the short form deduces `Inner`.
static_assert(std::same_as<
              decltype(GrammarSpec::nest<&Wrap::name>(GrammarSpec::lit<"!">)),
              detail::Nest<Inner, &Wrap::name, detail::Lit<"!">>>);
static_assert(std::same_as<decltype(GrammarSpec::nest<Wrap, &Wrap::name>(
                               GrammarSpec::lit<"!">)),
                           detail::Nest<Wrap, &Wrap::name, detail::Lit<"!">>>);

// ...and the other way round. Where the rule's answer is the common base of
// a choice, a branch that writes a derived class's members builds that
// class: the rule's type is not in its family, so the writes decide.
struct Split : GrammarSpec {
  struct Deep
      : rule<create<Inner>(lit<"b">) | assign<&Wrap::inner>(ref<G::ID>)> {};
  using entry = Deep;
};

using SM = detail::Normalize<Split>;

static_assert(std::same_as<cursiv::detail::rule_type_t<Split::Deep>, Inner>);
static_assert(
    std::same_as<
        SM::body<Split::Deep>,
        detail::Choice<
            detail::Create<Inner, detail::Lit<"b">>,
            detail::Create<Wrap,
                           detail::Assign<&Wrap::inner, detail::Ref<G::ID>>>>>);

// Every alternative heads itself afterwards, wrapper or not.
static_assert(detail::mat::look_heads<M::body<G::AN>>);
static_assert(detail::mat::look_heads<M::body<G::ANR>>);

}  // namespace nst

// A head built in a choice, then wrapped by nests: the rule hands back
// whatever a path ends on, so its type is their common base.
namespace hand {

struct Base : cursiv::Extends<cursiv::AstNode> {};
struct Leaf : cursiv::Extends<Base> {
  string_view name;
};
struct Leafy : cursiv::Extends<Leaf> {};
struct Paren : cursiv::Extends<Base> {
  Base* inner = nullptr;
};
struct Call : cursiv::Extends<Base> {
  Base* callee = nullptr;
};
struct Mid : cursiv::Extends<Base> {};
struct Dot : cursiv::Extends<Mid> {
  Base* object = nullptr;
};
struct Bang : cursiv::Extends<Mid> {
  Base* operand = nullptr;
};

struct G : GrammarSpec {
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  static constexpr auto Head =
      create<Leaf>(assign<&Leaf::name>(ref<ID>)) |
      create<Paren>(lit<"("> + assign<&Paren::inner>(ref<ID>) + lit<")">);
  // No wrap, or one per turn.
  struct Many : rule<Head + many(nest<Call, &Call::callee>(lit<"!">))> {};
  // At least one wrap.
  struct Some : rule<Head + some(nest<Call, &Call::callee>(lit<"!">))> {};
  // A turn that wraps nothing hands the head on.
  struct SomeOr
      : rule<Head + some(nest<Call, &Call::callee>(lit<"!">) | lit<";">)> {};
  // One of two wrappers, always: what they share.
  static constexpr auto Either =
      nest<Dot, &Dot::object>(lit<".">) | nest<Bang, &Bang::operand>(lit<"?">);
  struct Wrapped : rule<Head + Either> {};
  // The same over a node adopted, which the wrapper buries.
  struct AdoptedWrapped : rule<ref<Many> + Either> {};
  // And over the rule's own creation, which never stands alone.
  struct RootWrapped
      : rule<create<Leaf>(assign<&Leaf::name>(ref<ID>)) + Either> {};
  // The head is the node a call adopts, or the one a write implies.
  struct LeafRule : rule<assign<&Leaf::name>(ref<ID>)> {};
  struct AdoptMany
      : rule<ref<LeafRule> + many(nest<Call, &Call::callee>(lit<"!">))> {};
  struct AdoptSome
      : rule<ref<LeafRule> + some(nest<Call, &Call::callee>(lit<"!">))> {};
  struct WroteMany : rule<assign<&Leaf::name>(ref<ID>) +
                          many(nest<Call, &Call::callee>(lit<"!">))> {};
  // A member answers the class that declares it, whichever class names it.
  struct Named : rule<assign<&Leafy::name>(ref<ID>)> {};
  struct Stated : rule<create<Leafy>(assign<&Leafy::name>(ref<ID>))> {};
  using entry = Many;
};
using R = detail::ResolveOverride<G>;

static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::Many>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::Some>>, Call>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::SomeOr>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::Wrapped>>, Mid>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::AdoptedWrapped>>, Mid>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::RootWrapped>>, Mid>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::AdoptMany>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::AdoptSome>>, Call>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::WroteMany>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::Named>>, Leaf>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<R::rule<G::Stated>>, Leafy>);
// Its head is still the class it creates.
static_assert(
    std::same_as<
        detail::Normalize<G>::body<G::RootWrapped>,
        detail::Seq<detail::Create<
                        Leaf, detail::Assign<&Leaf::name, detail::Ref<G::ID>>>,
                    std::remove_cvref_t<decltype(G::Either)>>>);

}  // namespace hand

// The rules that take one another's answer answer once, together: the work
// follows the rules and their references, never the paths through them.
namespace paths {

struct Leaf : cursiv::Extends<cursiv::AstNode> {
  string_view text;
};

// Forks that join again, then close a cycle, ending on `End`.
template <auto End>
struct Diamond : GrammarSpec {
  template <int I>
  struct A;
  template <int I>
  struct B;
  template <int I, bool Last = (I == 12)>
  struct R : rule<ref<A<I>> | ref<B<I>>> {};
  template <int I>
  struct R<I, true> : rule<End | (lit<"("> + ref<R<0>> + lit<")">)> {};
  template <int I>
  struct A : rule<lit<"a"> + ref<R<I + 1>>> {};
  template <int I>
  struct B : rule<lit<"b"> + ref<R<I + 1>>> {};
  using entry = R<0>;
};
using NodeDiamond = Diamond<GrammarSpec::create<Leaf>(
    GrammarSpec::assign<&Leaf::text>(GrammarSpec::lit<"x">))>;
using DataDiamond = Diamond<GrammarSpec::lit<"x">>;
static_assert(
    std::same_as<cursiv::detail::rule_type_t<NodeDiamond::R<0>>, Leaf>);
static_assert(cursiv::detail::is_node_rule<NodeDiamond::A<3>>);
static_assert(cursiv::detail::is_data_rule<DataDiamond::A<3>>);
static_assert(std::same_as<cursiv::detail::rule_type_t<DataDiamond::R<0>>,
                           std::string_view>);

// A member access wraps a primary, which holds any expression: the access
// adopts nothing, so a target takes only what an access and a name build.
struct Value : cursiv::Extends<cursiv::AstNode> {};
struct Place : cursiv::Extends<Value> {};
struct Name : cursiv::Extends<Place> {
  string_view name;
};
struct Member : cursiv::Extends<Place> {
  Value* object = nullptr;
  string_view member;
};
struct Number : cursiv::Extends<Value> {
  string_view digits;
};
struct Targets : GrammarSpec {
  struct Expression;
  struct NameRef : rule<create<Name>(assign<&Name::name>(lit<"n">))> {};
  struct Primary
      : rule<create<Number>(assign<&Number::digits>(lit<"1">)) | ref<NameRef> |
             (lit<"("> + ref<Expression> + lit<")">)> {};
  struct Access
      : rule<ref<Primary> + nest<Member, &Member::object>(
                                lit<"."> + assign<&Member::member>(lit<"m">))> {
  };
  struct Expression : rule<ref<Access> | ref<Primary>> {};
  struct Target : rule<ref<Access> | ref<NameRef>> {};
  using entry = Target;
};
static_assert(
    std::same_as<cursiv::detail::rule_type_t<Targets::Target>, Place>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<Targets::Expression>, Value>);

struct Clique : GrammarSpec {
  template <int I>
  struct C;
  template <int J>
  static constexpr auto call = option(lit<"("> + ref<C<J % 4>> + lit<")">);
  template <int I>
  struct C : rule<lit<"c"> + call<I + 1> + call<I + 2> + call<I + 3>> {};
  using entry = C<0>;
};
static_assert(cursiv::detail::is_data_rule<Clique::C<0>> &&
              cursiv::detail::is_data_rule<Clique::C<3>>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<Clique::C<1>>, std::string_view>);

struct Ring : GrammarSpec {
  template <int I, bool Last = (I == 3)>
  struct L : rule<ref<L<I + 1>> | (lit<"-"> + ref<L<I + 1>>)> {};
  template <int I>
  struct L<I, true> : rule<create<Leaf>(assign<&Leaf::text>(lit<"x">)) |
                           (lit<"("> + ref<L<0>> + lit<")">)> {};
  using entry = L<0>;
};
static_assert(std::same_as<cursiv::detail::rule_type_t<Ring::L<0>>, Leaf>);
static_assert(std::same_as<cursiv::detail::rule_type_t<Ring::L<1>>, Leaf>);
static_assert(std::same_as<cursiv::detail::rule_type_t<Ring::L<2>>, Leaf>);

}  // namespace paths

// After the transformation every node rule adopts: its element is a pure
// label, in every grammar.

static_assert(!every_alt_heads<R::body<G::Plain>>);
static_assert(!every_alt_heads<R::body<G::Mixed>>);

static_assert(every_alt_heads<M::body<G::Plain>>);
static_assert(every_alt_heads<M::body<G::Both>>);
static_assert(every_alt_heads<M::body<G::Mixed>>);

// An override restates the body; the creation is needed on what the grammar
// compiles, not on what the base declared.

struct Restated : extends<G> {
  using overrides = list<replace<G::Plain, rule<create<Node>(lit<"x">)>>>;
};

// The creation is needed on the body the grammar compiles: the override's, not
// the base's -- and the answer heads itself either way.
static_assert(std::same_as<detail::Normalize<Restated>::body<G::Plain>,
                           detail::Create<Node, detail::Lit<"x">>>);
static_assert(!std::same_as<detail::Normalize<Restated>::body<G::Plain>,
                            M::body<G::Plain>>);
static_assert(every_alt_heads<detail::Normalize<Restated>::body<G::Plain>>);

}  // namespace mk

// The public surface, answered again by every stage: a transformation of a
// grammar is a grammar.

namespace api {

struct Node : cursiv::AstNode {
  string_view name;
};

struct Base : GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct DOC : terminal<lit<"//"> + many(cr<R"(^\n)">)> {};
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  struct Root : rule<assign<&Node::name>(ref<ID>)> {};
  using entry = Root;
  using ignored = WS;
  using hidden = list<DOC>;
  static constexpr auto word_boundary = cr<"a-zA-Z0-9_">;
};

// The separator is a rule like any other, so a derived grammar restates it
// by overriding it -- and the resolution has to reach it, not only the rules
// the entry names.
struct Wider : extends<Base> {
  using overrides =
      list<replace<Base::WS, terminal<some(s | lit<"\\">)>>,
           replace<Base::DOC, terminal<lit<"#"> + many(cr<R"(^\n)">)>>>;
};

using P0 = detail::ResolveOverride<Base>;
using P1 = detail::ResolveOverride<Wider>;
using M0 = detail::MaterializeCreate<P0>;
using M1 = detail::MaterializeCreate<P1>;

// `ignored` may be a rule or a list; it comes out a list either way.
static_assert(std::same_as<P0::ignored, TypeList<Base::WS>>);
static_assert(std::same_as<P0::hidden, TypeList<Base::DOC>>);
static_assert(std::same_as<P0::entry, Base::Root>);

// An override reaches the skipper: both lists carry the override's type, not
// the declared rule, and it still names the rule it stands for.
static_assert(!std::same_as<P1::ignored, P0::ignored>);
static_assert(!std::same_as<P1::hidden, P0::hidden>);
static_assert(P1::overrides<Base::WS>);
static_assert(P1::overrides<Base::DOC>);
static_assert(std::same_as<P1::ignored, TypeList<P1::rule<Base::WS>>>);
static_assert(std::same_as<P1::hidden, TypeList<P1::rule<Base::DOC>>>);
static_assert(std::same_as<P1::rule<Base::WS>::declared, Base::WS>);
// ...and what nothing restates is still itself.
static_assert(std::same_as<P1::entry, Base::Root>);

// `str` has no `operator==` -- it is a class NTTP, and equal keys
// are the same template argument. The class the key denotes says it.
static_assert(
    std::same_as<decltype(P0::word_boundary), decltype(P1::word_boundary)>);

// The second stage hands the surface on -- and hands on what it did. An entry
// whose body still implied its creation would make the stage a matter of
// which way you asked.

// The two ways to ask agree, and that is the whole contract.
static_assert(std::same_as<std::remove_cv_t<decltype(M0::entry::body)>,
                           M0::body<Base::Root>>);
// So the entry is a new type, not the rule that came in, and it says what it
// stands for at the stage before.
static_assert(!std::same_as<M0::entry, P0::entry>);
static_assert(std::same_as<M0::entry::declared, P0::entry>);
// ...while its identity is untouched: a rule stays the kind it was declared.
static_assert(std::same_as<M0::entry::kind, Base::Root::kind>);

// A root `create` in a stage's body is meant: `rule_body_t` drops one from
// a declared body, so a stage's body is read through the stage.
static_assert(!std::same_as<cursiv::detail::rule_body_t<M0::entry>,
                            M0::body<Base::Root>>);

// The skipper's rules are terminals: they build no node and need nothing, so
// they come through as themselves.
static_assert(std::same_as<M0::ignored, P0::ignored>);
static_assert(std::same_as<M0::hidden, P0::hidden>);
static_assert(
    std::same_as<decltype(M0::word_boundary), decltype(P0::word_boundary)>);

static_assert(std::same_as<M1::ignored, P1::ignored>);
static_assert(std::same_as<M1::hidden, P1::hidden>);

// ...and it is still the stage that materialises: the entry needed a head.
static_assert(M0::rewritten<Base::Root>);
static_assert(
    std::same_as<M0::body<Base::Root>,
                 detail::Create<Node, detail::Assign<&Node::name,
                                                     detail::Ref<Base::ID>>>>);

// A third stage could be written against either: what a stage publishes is
// what a grammar publishes, so the chain has no last link by construction.
using M2 = detail::MaterializeCreate<M0>;
static_assert(std::same_as<M2::ignored, P0::ignored>);
static_assert(std::same_as<M2::body<Base::Root>, M0::body<Base::Root>>);
// Running it again changes nothing -- not even the rule's identity: every
// alternative already heads itself, so there is nothing to create.
static_assert(!M2::rewritten<Base::Root>);
static_assert(std::same_as<M2::entry, M0::entry>);

}  // namespace api

}  // namespace

void run() {
  // Every check above is a `static_assert`.
}

}  // namespace grammar_utils

// The two ways a literal is guarded: `kw<S>` takes the grammar's
// `word_boundary`, `lit<S, G>` applies `G` as spelled.
namespace grammar_spec {

namespace {

using namespace cursiv;

// `kw<>` carries a sentinel, not a decision: which characters bound a token
// is what a grammar declares, and none is in scope at a factory.
static_assert(std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::kw<"if">)>,
                             detail::Lit<"if", false, detail::WordBound>>);
static_assert(std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::kw<"[">)>,
                             detail::Lit<"[", false, detail::WordBound>>);
static_assert(std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::ikw<"if">)>,
                             detail::Lit<"if", true, detail::WordBound>>);

// `lit<S>` has no guard: the node parameter stays void where none was handed.
static_assert(
    std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::lit<"toto">)>,
                   detail::Lit<"toto">>);

const cursiv::Parser& spellplain() {
  return support::parser_of<&tspell::generated::Plain::createParser>();
}
const cursiv::Parser& spelldashed() {
  return support::parser_of<&tspell::generated::Dashed::createParser>();
}

bool parses(const cursiv::Parser& engine, std::string_view text) {
  const cursiv::ParseResult r = engine.parse(text, cursiv::kNoCancel);
  return r.accepted && !r.cst().recovered();
}

// The guard exists only where the text can run into the boundary class:
// `kw<"[">` accepts `[abc` unless the grammar puts `[` in its boundary.

void the_word_final_rule() {
  // '[' is in no usual boundary, so the keyword carries no guard...
  CHECK(support::dump_compiled<tspell::Default>().find("'[' NAME") !=
        std::string::npos);
  // ...nor where the declared class is digits, which '[' is not...
  CHECK(support::dump_compiled<tspell::Digits>().find("'[' NAME") !=
        std::string::npos);
  // ...and it gains one exactly where the class admits it.
  CHECK(support::dump_compiled<tspell::Bracketed>().find("\"[\"\\b[[a-z]") !=
        std::string::npos);
}

void the_declared_class_decides() {
  CHECK(parses(spellplain(), "if x"));
  CHECK(parses(spelldashed(), "if x"));
  CHECK(parses(spellplain(), "if-x"));    // '-' ends the token here
  CHECK(!parses(spelldashed(), "if-x"));  // ...and does not there
  // The guard is a boundary, not a separator: `_` is a word character in both.
  CHECK(!parses(spellplain(), "if_x"));
  CHECK(!parses(spelldashed(), "if_x"));
}

// Dropping the guard that cannot fire is what keeps `kw<"(">` and `lit<"(">`
// one element row -- per grammar, the only scope in which that is true.

struct Fused : cursiv::GrammarSpec {
  struct A : rule<kw<"("> + lit<"("> + kw<"if">> {};
  using entry = A;
};
struct Kept : cursiv::GrammarSpec {
  static constexpr auto word_boundary = cr<"(a-z">;
  struct A : rule<kw<"("> + lit<"("> + kw<"if">> {};
  using entry = A;
};

void the_hub_fuses_what_cannot_fire() {
  // Two spellings of '(' that no parse can tell apart are one matcher, and
  // the dump is where the fusion shows.
  CHECK(support::dump_compiled<Fused>().find("'(' '(' \"if\"") !=
        std::string::npos);
  // ...and a boundary that admits '(' tells them apart, so the `kw` keeps its
  // guard and no fusion happens. Same three elements, two answers: the
  // boundary decides, never the spelling.
  CHECK(support::dump_compiled<Kept>().find("'(' '(' \"if\"") ==
        std::string::npos);
}

// The level table is read outside the body walk, by the climb and by the
// element table: it goes through the same resolution, or `kw<"*">` would keep
// a guard the grammar dropped and stop matching `2*3`.

void an_operator_is_resolved_too() {
  CHECK(support::dump_compiled<tspell::Calc>().find(
            "levels(left('*'), left('+'))") != std::string::npos);
}

// ...and the same from the other side: an `ikw<>` with no letter that
// has another case is the `kw<>` of its spelling, the same node.
static_assert(cursiv::detail::holds_a_letter<"if">());
static_assert(cursiv::detail::holds_a_letter<"IF">());
static_assert(!cursiv::detail::holds_a_letter<"==">());
static_assert(!cursiv::detail::holds_a_letter<"5">());
static_assert(
    std::same_as<std::remove_cvref_t<decltype(cursiv::GrammarSpec::ikw<"==">)>,
                 std::remove_cvref_t<decltype(cursiv::GrammarSpec::kw<"==">)>>);
static_assert(!std::same_as<
              std::remove_cvref_t<decltype(cursiv::GrammarSpec::ikw<"if">)>,
              std::remove_cvref_t<decltype(cursiv::GrammarSpec::kw<"if">)>>);
// A letter is any character with another case, ASCII or not.
static_assert(cursiv::detail::holds_a_letter<"ΣΟΦΊΑ">());
static_assert(!cursiv::detail::holds_a_letter<"中文">());
// Under a class not closed under case, every case of the last letter asks.
static_assert(cursiv::detail::word_final_in("ÉTÉ", 0, false, "a-zé", true));
static_assert(!cursiv::detail::word_final_in("ÉTÉ", 0, false, "a-zé", false));

}  // namespace

void run() {
  the_word_final_rule();
  the_declared_class_decides();
  the_hub_fuses_what_cannot_fire();
  an_operator_is_resolved_too();
}

}  // namespace grammar_spec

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
    ++failures;
  }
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

}  // namespace

namespace {
struct R3 : cursiv::GrammarSpec::rule<cursiv::GrammarSpec::create<ast::Node> +
                                      cursiv::GrammarSpec::ref<Dg::ID> +
                                      cursiv::GrammarSpec::ref<dumpcol::ID>> {};
struct R4
    : cursiv::GrammarSpec::rule<cursiv::GrammarSpec::create<ast::Node> +
                                cursiv::GrammarSpec::ref<dumpcol::DumpDup> +
                                cursiv::GrammarSpec::ref<::DumpDup>> {};

// data rule, converter-typed terminal, no-skipper grammar.
struct Q : cursiv::GrammarSpec {
  struct NUM : terminal<as<int>(some(d))> {};
  // A converter answering the positioned result: the rule's value type is
  // still the value, so the header reads `returns float64`, not the wrapper.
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
struct Bin {
  Bin* left = nullptr;
  std::string_view op;
  Bin* right = nullptr;
};
struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Num : terminal<some(d)> {};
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
  const auto braced = support::dump_expr<decltype(~GrammarSpec::cr<"}😀">)>();
  expect(braced, R"(\p{^\}\u{1f600}})", "literal and escape closing braces");
  expect(cursiv::engine::gen::dump_wrapped("Item: " + braced + " | 'a';", 12),
         "Item: " + braced + "\n    | 'a';\n",
         "alternative after a closing brace");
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
         "grammar G skip WS;\n"
         "entry data Root: $0 $1;\n"
         "terminal WS: \\s+;\n"
         "terminal $0: [0-9]+;\n"
         "data $1: '(' ')';",
         "inline rules named");

  namespace gen = cursiv::engine::gen;
  auto image = gen::grammar_image<gen::View<Dg>>();
  gen::GrammarPrinter printer(image);
  expect(printer.render().text,
         "grammar Dg skip WS;\n"
         "entry Item returns Node: {Node} \"item\" name=ID;\n"
         "terminal WS: \\s+;\n"
         "terminal ID: [a-z] [0-9A-Z_a-z]*;",
         "declared grammar");

  // The override's body stands under the same rule name.
  expect(support::dump_compiled<D2>(),
         "grammar D2 skip WS;\n"
         "entry Item returns Node: {Node} \"item\" name=ID;\n"
         "terminal WS: \\s+;\n"
         "terminal ID: [A-Z] [0-9A-Z_a-z]*;",
         "compiled grammar with override");

  // closure(): one rule, and a rule with everything it reaches.
  expect(printer.closure(image.rule(gen::kRule<gen::View<Dg>, Dg::ID>)),
         "terminal ID: [a-z] [0-9A-Z_a-z]*;", "rule");
  expect(printer.closure(image.rule(gen::kRule<gen::View<Dg>, Dg::Item>)),
         "Item returns Node: {Node} \"item\" name=ID;\n"
         "terminal ID: [a-z] [0-9A-Z_a-z]*;",
         "closure");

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
  {
    const std::string g = support::dump_declared<Q3::G>();
    expect(g.find("infix Expr returns Bin(left, op, right) on Num: "
                  "levels(left('*' | '/'), left('+' | '-'), "
                  "nonassoc('<'));") != std::string::npos
               ? "y"
               : g.c_str(),
           "y", "infix header");
    // The closure of an infix rule reaches its primary.
    expect(support::dump_closure<Q3::G, Q3::G::Expr>(),
           "infix Expr returns Bin(left, op, right) on Num: "
           "levels(left('*' | '/'), left('+' | '-'), nonassoc('<'));\n"
           "terminal Num: [0-9]+;",
           "infix rule alone");
    // A prefix or postfix level stays in the table with the node it builds.
    expect(support::dump_closure<Q3u::G, Q3u::G::Expr>(),
           "infix Expr returns Bin(left, op, right) on Num: "
           "levels(postfix Fact(arg, bang)('!'), prefix Neg(op, operand)('-'), "
           "left('*'));\n"
           "Num returns Num: {Num} text=$0;\n"
           "terminal $0: [0-9]+;",
           "infix rule with unary levels");
  }

  // A skip() region prints as written, inline where it stands.
  {
    const std::string g = support::dump_declared<Q2::G>();
    expect(g.find(R"("map" tight(ID ':' ID) "end")") != std::string::npos
               ? "y"
               : g.c_str(),
           "y", "skip region inline");
    const std::string tagged = support::dump_declared<Q6::G>();
    expect(
        tagged.find(R"("map" skip(ignore<WS>, hide<NOTE>, ID ':' ID) "end")") !=
                std::string::npos
            ? "y"
            : tagged.c_str(),
        "y", "skip region tags");
  }

  // A nest does not absorb its sequence: composite payloads are bracketed.
  expect(support::dump_expr<
             decltype(GrammarSpec::lit<"a"> +
                      GrammarSpec::nest<ast::Node, &ast::Node::target>(
                          GrammarSpec::lit<"b"> + GrammarSpec::lit<"c">))>(),
         "'a' {Node.target=} ('b' 'c')", "nest bounded");

  // Two rules named ID in one closure: the second keeps its qualified name.
  expect(support::dump_closure<Dg, R3>(),
         "R3 returns Node: {Node} ID dumpcol::ID;\n"
         "terminal ID: [a-z] [0-9A-Z_a-z]*;\n"
         "terminal dumpcol::ID: [0-9]+;",
         "name collision");
  // ...and one whose qualified name is taken too gets one spelled from the
  // global scope.
  expect(support::dump_closure<Dg, R4>(),
         "R4 returns Node: {Node} DumpDup ::DumpDup;\n"
         "terminal DumpDup: [0-9]+;\n"
         "terminal ::DumpDup: [a-z]+;",
         "global name collision");

  using Same = std::remove_cvref_t<decltype(GrammarSpec::ref<::DumpDup>)>;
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
         "grammar Q;\n"
         "entry R returns Node: {Node} name=QN REAL;\n"
         "data QN: NUM (',' NUM)*;\n"
         "terminal REAL returns float64: [0-9]+ '.' [0-9]+;\n"
         "terminal NUM returns int32: [0-9]+;",
         "data and returns");

  // An overridden rule is one rule, under its own name, whether the view
  // finds it as an override type or by the name a body spells.
  expect(support::dump_compiled<Q5::SelfDerived>(),
         "grammar SelfDerived;\n"
         "entry data List: ID (';' List)?;\n"
         "terminal ID: [a-z]+;",
         "overridden entry");
  expect(support::dump_compiled<Q5::SkipDerived>(),
         "grammar SkipDerived skip WS;\n"
         "entry data Top: ID tight(WS ID);\n"
         "terminal WS: [\\t\\n\\r ]+;\n"
         "terminal ID: [a-z]+;",
         "overridden skipper");

  // Folding: stable, in the library, shared with the golden.
  expect(cursiv::engine::gen::dump_wrapped("Item: 'a' / 'b';\n", 92),
         "Item: 'a' / 'b';\n", "wrap short");
  // A doc's apostrophe is prose, not a quote.
  expect(cursiv::engine::gen::dump_wrapped(
             "Keyword: /** opens the machine's block */ 'state' | /** closes "
             "the block */ 'end' | /** names the start */ 'initialState' | "
             "'events';\n"),
         "Keyword: /** opens the machine's block */ 'state'\n"
         "    | /** closes the block */ 'end'\n"
         "    | /** names the start */ 'initialState'\n"
         "    | 'events';\n",
         "wrap past a doc's apostrophe");
  // A space a quote or a class spells is never a break; a doc's prose is.
  expect(cursiv::engine::gen::dump_wrapped(
             "Item: 'one two' [\\t ] \"say \\\"hi there\\\"\" tail;\n", 12),
         "Item: 'one two'\n"
         "      [\\t ]\n"
         "      \"say \\\"hi there\\\"\"\n"
         "      tail;\n",
         "wrap keeps quotes and classes whole");
  // A class of properties spells its scalars bare, a quote and a space too.
  expect(cursiv::engine::gen::dump_wrapped(
             "Item: \\p{^\\x0a\"\\x5c} x | \\p{L \\xa0} 'y';\n", 16),
         "Item: \\p{^\\x0a\"\\x5c}\n"
         "      x\n"
         "    | \\p{L \\xa0}\n"
         "      'y';\n",
         "wrap keeps property classes whole");
  expect(cursiv::engine::gen::dump_wrapped("Item: /** a long doc here */ x;\n",
                                           16),
         "Item: /** a long\n"
         "      doc here\n"
         "      */ x;\n",
         "wrap fills a doc's prose");
  expect(support::dump_expr<
             decltype(GrammarSpec::kw<"close">.doc<"Ends */ here.">())>(),
         R"(/** Ends *\/ here. */ "close")",
         "a delimiter in the prose stays inside the comment");
}

}  // namespace dump

// The one `Grammar` over the generated metadata: a documented word answers its
// prose from any spelling it matches, and only from those.
namespace default_grammar {

namespace {

void expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL %s\n", what);
    ++cursiv::test::failures;
  }
}

// The text the tree holds over the `nth` leaf spelling `word`.
std::string_view use_doc(const cursiv::Parser& parser, std::string_view text,
                         std::string_view word, unsigned nth = 0) {
  const cursiv::ParseResult read = parser.parse(text, cursiv::kNoCancel);
  const cursiv::Cst& cst = read.cst();
  for (cursiv::NodeId id = 0; id < cst.size(); ++id)
    if (cst[id].subtreeSize == 1 && cst.text(id) == word && nth-- == 0)
      return parser.getGrammar().recordDoc(cst[id]);
  return {};
}

void words_with_a_text_per_use(const cursiv::Parser& parser) {
  const auto is = [&](std::string_view text, std::string_view word,
                      std::string_view doc, const char* what,
                      unsigned nth = 0) {
    expect(use_doc(parser, text, word, nth) == doc, what);
  };
  is("twin a!", "twin", "First twin.", "a rule's own text, the start shared");
  is("twin a?", "twin", "Second twin.", "the other rule's own text");
  is("twice a twice", "twice", "Opens.", "a first use in one rule");
  is("twice a twice", "twice", "Closes.", "a second use in one rule", 1);
  is("use twin high", "twin", "", "a use with no text");
  is("use twin high", "high", "High.", "an arm of a data rule");
  is("use twin low", "low", "Low.", "the other arm");
  is("use twin named", "named", "Named.", "a use that writes a member");
  is("use twin opt high", "opt", std::string_view("May\0be.", 7),
     "an optional use");
  is("use twin rep rep high", "rep", "Again.", "a repeated use", 1);
  is("other opt rep high low named", "opt", "Perhaps.", "another optional use");
  is("other opt rep high low named", "rep", "Once more.", "another use");
  is("other opt rep high low named", "high", "Tall.", "a use in a sequence");
  is("use twin HiGh", "HiGh", "High.",
     "a folded word keeps the data rule's meaning");
  is("other enable high low named", "enable", "Allows this declaration.",
     "an exact use beside a folded terminal");
  is("other HiGh low named", "HiGh", "Tall.",
     "the same spelling keeps the other rule's meaning");
  is("other opt rep high low named", "named", "Called.", "another member use");
  is("ahead rep rep a", "rep", "Ahead.", "a use a condition reads first");
  is("ahead rep rep a", "rep", "Ahead.",
     "its next turn, which the condition read too", 1);
  is("state x", "state", "", "a word with one text is left to its spelling");
  const cursiv::Grammar& g = parser.getGrammar();
  expect(g.spellingDoc("enable").empty(),
         "the exact spelling matches both documented meanings");
  expect(g.spellingDoc("HiGh").empty(),
         "a folded spelling with two meanings has no shared text");
  expect(g.spellingDoc("twin").empty(),
         "a word with several texts has none of its own");
  const cursiv::ParseResult low =
      parser.parse("use twin low", cursiv::kNoCancel);
  const auto* const word = low.valueAs<tdual::Word>();
  expect(word != nullptr && word->name == "low",
         "a data rule's value keeps its text");
  const cursiv::ParseResult named =
      parser.parse("use twin named", cursiv::kNoCancel);
  const auto* const member = named.valueAs<tdual::Word>();
  expect(member != nullptr && member->name == "named",
         "a write keeps its value");
}

void documented_words(const cursiv::Parser& parser) {
  const cursiv::Grammar& g = parser.getGrammar();
  expect(g.spellingDoc("events") == "Opens the events.", "events");
  expect(g.spellingDoc("EvEnTs") == "Opens the events.",
         "a folded word answers any case it matches");
  expect(g.spellingDoc("state") == "Names a state.", "state");
  expect(g.spellingDoc("STATE").empty(),
         "an exact word answers its own spelling alone");
  expect(g.spellingDoc("x").empty(), "a name spells no word");
  expect(g.spellingFolds("ENABLE") && g.spellingDoc("EnAbLe") == "Turns it on.",
         "a folded alternative keeps its own documentation");
  expect(!g.spellingFolds("off") && g.spellingDoc("off") == "Turns it off." &&
             g.spellingDoc("OFF").empty(),
         "a case-sensitive alternative answers only its spelling");
  expect(g.spellingDoc("signal").empty(),
         "several texts for the same alternative stay ambiguous");
  const auto mixed = parser.parse("ENABLE x", cursiv::kNoCancel);
  const auto* const word = mixed.valueAs<tdual::Word>();
  expect(mixed.accepted && mixed.diagnostics.empty() && word &&
             word->mode == tdual::Mode::enable,
         "a named terminal converts its folded alternative to an enumerator");
  const auto exact = parser.parse("off x", cursiv::kNoCancel);
  const auto* const off = exact.valueAs<tdual::Word>();
  expect(off && off->mode == tdual::Mode::off && exact.diagnostics.empty(),
         "the exact alternative converts with its declared case");
  for (const auto& [text, mode] :
       {std::pair{"mode SIGNAL x", tdual::Mode::signal},
        std::pair{"mode Slow x", tdual::Mode::slow},
        std::pair{"pace SIGNAL x", tdual::Mode::signal},
        std::pair{"gate SLOW x", tdual::Mode::slow},
        std::pair{"gate off x", tdual::Mode::off},
        std::pair{"loop SLOW x", tdual::Mode::slow},
        std::pair{"cross SLOW x", tdual::Mode::slow},
        std::pair{"bounce SIGNAL x", tdual::Mode::signal},
        std::pair{"bounce sLOW x", tdual::Mode::slow},
        std::pair{"split [SLOW]", tdual::Mode::slow},
        std::pair{"split [OFF]", tdual::Mode::off},
        std::pair{"split [SIGNAL]", tdual::Mode::signal},
        std::pair{"split [ENABLE]", tdual::Mode::enable},
        std::pair{"mixed SLOW x", tdual::Mode::slow},
        std::pair{"marked SLOW x", tdual::Mode::slow},
        std::pair{"version [V1]", tdual::Mode::v1},
        std::pair{"version [t C1]", tdual::Mode::c1},
        std::pair{"version [y B1]", tdual::Mode::b1},
        std::pair{"version [e K1E1]", tdual::Mode::k1e1},
        std::pair{"version [Q1Z]", tdual::Mode::q1z},
        std::pair{"version [a V東]", tdual::Mode::v東},
        std::pair{"version [a vÉ]", tdual::Mode::vÉ},
        std::pair{"version [w D1]", tdual::Mode::d1},
        std::pair{"version [x F1]", tdual::Mode::f1},
        std::pair{"version [u G1]", tdual::Mode::g1}}) {
    const auto read = parser.parse(text, cursiv::kNoCancel);
    const auto* const moded = read.valueAs<tdual::Word>();
    expect(read.diagnostics.empty() && moded && moded->mode == mode,
           "folded literals name an enumerator in any case, however many a "
           "path reads");
  }
  for (const auto* const text :
       {"SLOW x", "bounce SLOW x", "split [UNSET]", "mixed oFF x",
        "version [y BX]", "version [a VÉ]"}) {
    const auto mismatch = parser.parse(text, cursiv::kNoCancel);
    expect(mismatch.accepted && !mismatch.diagnostics.empty(),
           "a token read but by folded literals names an enumerator in its own "
           "case");
  }
  const auto named = parser.parse("version [o N1]", cursiv::kNoCancel);
  const auto* const kept = named.valueAs<tdual::Word>();
  expect(named.diagnostics.empty() && kept && kept->name == "N1",
         "a token no enum reads keeps the case it is written in");
  expect(g.spellingDoc(std::string_view("a\0b", 3)) ==
             std::string_view("binary\0literal", 14),
         "a spelling and its documentation keep embedded NULs");
  expect(cursiv::engine::gen::textmate_keyword_match({{"東京"}, {"β"}, {"+"}},
                                                     {.scalars = "a-z$"}) ==
             R"((?<![$a-z])(東京|β))",
         "TextMate includes keywords written with Unicode letters");
  expect(cursiv::engine::gen::textmate_keyword_match({{"if", true}},
                                                     {.scalars = R"(&\[\])"}) ==
             R"((?<![\&\[\]])([iI][fF]))",
         "TextMate escapes metacharacters in word boundaries");
  expect(cursiv::engine::gen::textmate_keyword_match({{"end"}, {"end!"}},
                                                     {.scalars = "a-z"}) ==
             R"((?<![a-z])(end!|end(?![a-z])))",
         "only a word ending in the word class checks its right boundary");
  expect(cursiv::engine::gen::textmate_keyword_match(
             {{"ss", true}, {"Σ", true}}, {}) == "([sS][sS]|[Σσς])",
         "TextMate captures a folded word using the lexer's scalar cases");
  expect(cursiv::engine::gen::textmate_keyword_match({{"K", true}, {"k!"}}, {})
             .starts_with("(k!|"),
         "TextMate matches k! before the folded Kelvin sign");
  expect(
      cursiv::engine::gen::with_keyword_match(
          R"({"repositor\u0079":{"keywords":{"\u006datch":"old","name":"keep"}}})",
          "new") ==
          R"({"repositor\u0079":{"keywords":{"\u006datch":"new","name":"keep"}}})",
      "TextMate updates an escaped path and preserves neighbouring settings");
  for (const std::string_view broken :
       {R"({"repository":{"keywords":{"match":"old"}} "name":"x"})",
        R"({"repository":{"keywords":{"match":"old",}}})",
        R"({"repository":{"keywords":{"match":"old"}}} x)",
        R"({"repository":{"keywords":{"match" "old"}}})",
        R"({"repository":{"keywords":{"match":"old","n":tru}}})",
        "{\"name\":\"caf\xE9\",\"repository\":{\"keywords\":{\"match\":\"old\"}"
        "}}"})
    expect(!cursiv::engine::gen::with_keyword_match(broken, "new"),
           "TextMate refuses text that is not JSON");
  expect(
      cursiv::engine::gen::with_keyword_match(
          R"( {"a":[1,-2.5e3,true,null,{}],"repository":{"keywords":{"match":"o\"ld"}}} )",
          "new") ==
          R"( {"a":[1,-2.5e3,true,null,{}],"repository":{"keywords":{"match":"new"}}} )",
      "TextMate reads every kind of JSON value");
  expect(parser.parse("EVENTS x", cursiv::kNoCancel).accepted,
         "the folded word parses");
  const char bytes[] = {'E', 'V', 'E', 'N', 'T', 'S', ' ', 'x', '!'};
  const std::string_view view(bytes, 8);
  const cursiv::ParseResult bounded = parser.parse(view, cursiv::kNoCancel);
  expect(bounded.accepted && !bounded.cst().recovered(),
         "a view needs no terminator");
  expect(bounded.cst().text().data() == bytes, "the view's bytes are borrowed");
  expect(parser.parse({}, cursiv::kNoCancel).cst().text().empty(),
         "an empty view needs no backing byte");
}

// A token the grammar spells is a literal wherever it is read, alone in a data
// rule too; a named terminal's text is not, even spelled like a keyword.
void literal_leaves(const cursiv::Parser& parser) {
  // Whether the first leaf spelling `word` is a literal; empty for none.
  const auto literal = [&](std::string_view text,
                           std::string_view word) -> std::optional<bool> {
    const cursiv::ParseResult read = parser.parse(text, cursiv::kNoCancel);
    const cursiv::Cst& cst = read.cst();
    for (cursiv::NodeId id = 0; id < cst.size(); ++id)
      if (cst[id].subtreeSize == 1 && cst.text(id) == word)
        return parser.getGrammar().recordIsLiteral(cst[id]);
    return std::nullopt;
  };
  expect(literal("twin a!", "twin") == true, "a keyword");
  expect(literal("twin a!", "!") == true, "punctuation");
  expect(literal("use twin high", "high") == true,
         "a keyword a data rule reads alone");
  expect(literal("use twin named", "named") == true,
         "a keyword that writes a member");
  expect(literal("twin a!", "a") == false, "a name");
  expect(literal("twin state!", "state") == false,
         "a name spelled like a keyword");
  expect(literal("# note\nstate a", "# note") == false, "a comment");
  const cursiv::ParseResult read = parser.parse("twin a!", cursiv::kNoCancel);
  expect(
      !parser.getGrammar().recordIsLiteral(read.cst()[read.cst().entryRoot()]),
      "a record with children");
}

struct FoldedChoices : cursiv::GrammarSpec {
  struct One : terminal<ikw<"one">> {};
  struct Either : terminal<ikw<"two"> | ikw<"three">> {};
  struct Mixed : terminal<ikw<"fold"> | kw<"Exact">> {};
  struct Punct : terminal<ikw<"word"> | lit<"!">> {};
  struct Plain : terminal<lit<"!"> | lit<"?">> {};
  struct Cycled : terminal<ikw<"loop"> | ref<Cycled>> {};
  struct Root : rule<ref<One> | ref<Either> | ref<Mixed> | ref<Punct> |
                     ref<Plain> | ref<Cycled>> {};
  using entry = Root;
};

// Folded words fold whole unless an exact word has cased letters; mixed
// terminals keep guarded words only where an enum reads them.
void terminal_fold_marks() {
  using namespace cursiv::engine;
  auto image = gen::grammar_image<gen::View<tdual::Versioned>>();
  const gen::Cfg cfg = gen::lower(image, gen::kLowerDesc<tdual::Versioned>);
  // The fold mark on the leaf of terminal `name`: 0 for none, 1 for the
  // whole token, else its set of folded words plus 2.
  const auto fold = [](const gen::Cfg& cfg, std::string_view name) {
    for (const gen::Terminal& t : cfg.terminals) {
      if (t.name != name) continue;
      for (auto e = t.entry; e != gen::kNone; e = cfg.entries[e].before)
        if (const RowDesc& row = *cfg.rows[cfg.entries[e].action];
            row.kind == WriteKind::fold)
          return row.fold;
    }
    return std::uint16_t{0};
  };
  for (const auto* const name : {"Classed", "Anything", "DTok", "FTok", "GTok"})
    expect(fold(cfg, name) >= 2,
           "an enum reads its token's folded words, however it is reached");
  expect(fold(cfg, "Named") == 0, "no enum reads its token's folded words");

  auto choicesImage = gen::grammar_image<gen::View<FoldedChoices>>();
  const gen::Cfg choices =
      gen::lower(choicesImage, gen::kLowerDesc<FoldedChoices>);
  expect(fold(choices, "One") == 1, "an isolated folded word folds whole");
  expect(fold(choices, "Either") == 1,
         "an exhaustive folded choice folds whole");
  expect(fold(choices, "Mixed") == 0,
         "an exact cased alternative prevents whole folding");
  expect(fold(choices, "Punct") == 1,
         "an uncased exact alternative preserves whole folding");
  expect(fold(choices, "Plain") == 0,
         "exact uncased alternatives alone do not fold");
  expect(fold(choices, "Cycled") == 1,
         "folded literals reached through a cycle fold whole");
}

}  // namespace

void run() {
  const auto parser = tdual::generated::D2::createParser();
  documented_words(*parser);
  words_with_a_text_per_use(*parser);
  literal_leaves(*parser);
  terminal_fold_marks();
}

}  // namespace default_grammar

// Prose is not a name: nine words at 8 KiB each pass the 16 bits a table's
// names are indexed in, and every one still answers its own.
namespace wide_docs {

void check(const cursiv::Parser& parser) {
  const cursiv::Grammar& g = parser.getGrammar();
  for (unsigned k = 0; k < 9; ++k) {
    const std::string word = "k" + std::to_string(k);
    const auto doc = g.spellingDoc(word);
    CHECK(doc.size() == 8192);
    CHECK(doc.substr(0, 8) == "01234567");
  }
  CHECK(parser.parse("k0 k4 k8", cursiv::kNoCancel).accepted);
}

void run() { check(*tdocs::generated::G::createParser()); }

}  // namespace wide_docs

// The view's length ends the document. An embedded NUL is content, and no
// terminator is required after the view.
namespace compiler {

namespace {

const cursiv::Parser& sentblob() {
  return support::parser_of<&tsent::generated::Blob::createParser>();
}
const cursiv::Parser& sentword() {
  return support::parser_of<&tsent::generated::Word::createParser>();
}
const cursiv::Parser& sentfree() {
  return support::parser_of<&tsent::generated::Free::createParser>();
}

// A document with a NUL embedded, counted among its bytes.
[[nodiscard]] std::string doc(std::string_view a, std::string_view b) {
  std::string s(a);
  s.push_back('\0');
  s.append(b);
  return s;
}

[[nodiscard]] bool parses(const cursiv::Parser& engine, std::string_view text) {
  const cursiv::ParseResult r = engine.parse(text, cursiv::kNoCancel);
  return r.accepted && !r.cst().recovered();
}

// The text of the first leaf, which is the token every check below is about.
[[nodiscard]] std::string first_leaf(const cursiv::Parser& engine,
                                     std::string_view text) {
  const cursiv::ParseResult r = engine.parse(text, cursiv::kNoCancel);
  if (!r.accepted) return "<refused>";
  const cursiv::Cst& cst = r.cst();
  for (cursiv::NodeId i = 0; i < cst.size(); ++i)
    if (cst[i].subtreeSize == 1) return std::string(cst.text(i));
  return "<no leaf>";
}

void a_bounded_view_is_borrowed_without_a_terminator() {
  const char bytes[] = {'a', 'b', 'c', ';', '!'};
  const std::string_view text(bytes, 4);
  cursiv::Cst cst(text);
  CHECK(cst.text().data() == bytes && cst.text() == text);
  CHECK(parses(sentblob(), text));
  CHECK(parses(sentword(), text));
  CHECK(first_leaf(sentword(), text) == "abc");
  // The semicolon just outside this view must not finish the document.
  CHECK(!parses(sentword(), text.substr(0, 3)));
  auto exact = std::make_unique<char[]>(text.size());
  std::copy(text.begin(), text.end(), exact.get());
  cst.reset(std::string_view(exact.get(), text.size()));
  CHECK(cst.text().data() == exact.get() && cst.text() == text);
  CHECK(parses(sentword(), cst.text()));
  cst.reset(std::string_view{});
  CHECK(cst.text().empty());
  CHECK(cst.text().data() != nullptr);
}

// A negated class admits every other byte, including NUL. The run crosses
// NULs until the semicolon or the view's end.

void a_class_that_admits_nul_crosses_it() {
  const std::string d = doc("ab", "cd;");
  // Accepted, and the token is the five bytes before the `;`, the embedded NUL
  // among them. Read the byte as an end and the run would stop at 2 and the
  // document be refused on a `\0` the grammar plainly allows.
  CHECK(parses(sentblob(), d));
  CHECK(first_leaf(sentblob(), d) == doc("ab", "cd"));
  CHECK(first_leaf(sentblob(), d).size() == 5);
  // A token that is nothing but a NUL: one byte of content.
  const std::string only = doc("", ";");
  CHECK(only.size() == 2);
  CHECK(parses(sentblob(), only));
  CHECK(first_leaf(sentblob(), only).size() == 1);
  CHECK(first_leaf(sentblob(), only)[0] == '\0');

  // Several NULs in one run.
  std::string many = doc("a", "b");
  many = doc(many, "c;");  // "a\0b\0c;"
  CHECK(many.size() == 6);
  CHECK(parses(sentblob(), many));
  CHECK(first_leaf(sentblob(), many).size() == 5);

  // Without the closing `;` the run reaches
  // the end of the document and the rule refuses -- it does not read on.
  CHECK(!parses(sentblob(), doc("ab", "cd")));
}

void a_class_that_refuses_nul_stops_on_it() {
  // The run ends on the embedded byte -- exactly where the bounded loop ended
  // it -- so the `;` is not where the rule wants it and the document refuses.
  CHECK(!parses(sentword(), doc("ab", "cd;")));
  // ...and the same bytes without the NUL are accepted, which is what makes
  // the refusal above about the byte and not about the shape.
  CHECK(parses(sentword(), "abcd;"));
  CHECK(first_leaf(sentword(), "abcd;") == "abcd");
  // A run that reaches the view's end is a complete token.
  CHECK(!parses(sentword(), "abcd"));  // the run ends, the `;` is missing
  // Trivia refuses it too -- `s` is space/tab/newline and holds no NUL, so the
  // skip run stops on the byte instead of crossing it.
  CHECK(parses(sentword(), "  abcd ;"));
  CHECK(!parses(sentword(), doc("  ", "abcd;")));
}

void any_takes_the_byte_and_stops_at_the_end() {
  // `any` is a width, and a NUL is one byte wide: three of them cross it.
  CHECK(parses(sentfree(), doc("a", "b!")));
  CHECK(first_leaf(sentfree(), doc("a", "b!")).size() == 3);
  // ...and `any` still fails where there is nothing left, which is what keeps
  // `eof` meaning "no bytes left" rather than "a NUL stands here".
  CHECK(!parses(sentfree(), "ab!"));
  CHECK(!parses(sentfree(), doc("a", "b")));
}

// The test has its own grammar: an example language would compile the longest
// grammar of the tree again, and the test is about the engine at the byte.

// A quoted run whose class admits the byte, as a JSON string's does.
void a_quoted_run_takes_the_byte() {
  // The token is the five bytes of `"x\0y"`, NUL included -- not the two the
  // string would have if the byte ended it.
  const std::string d = doc("\"x", "y\"");
  CHECK(d.size() == 5);
  CHECK(parses(sentword(), d));
  CHECK(first_leaf(sentword(), d) == d);
  // ...and the byte outside the quotes still starts nothing.
  CHECK(!parses(sentword(), doc("\"xy\"", "")));
}

// A run up to a literal closer, and one up to end of line: the two shapes a
// block and a line comment take. The closer is searched for, so a byte inside
// the run does not stop the search.
void a_run_up_to_a_closer_takes_the_byte() {
  CHECK(parses(sentword(), doc("/* a", "b */ name;")));
  // The line comment's closer is zero width, which is the other arm of the
  // same run.
  CHECK(parses(sentword(), doc("// a", "b\nname;")));
}

}  // namespace

void run() {
  a_bounded_view_is_borrowed_without_a_terminator();
  a_class_that_admits_nul_crosses_it();
  a_class_that_refuses_nul_stops_on_it();
  any_takes_the_byte_and_stops_at_the_end();
  a_quoted_run_takes_the_byte();
  a_run_up_to_a_closer_takes_the_byte();
}

}  // namespace compiler

// A class is a set of scalars, whatever it is spelled with.
namespace spec_scalar {

namespace {

using namespace cursiv;
using cursiv::engine::gen::CharClass;

bool holds(const CharClass& c, char32_t cp) { return c.has(cp); }

template <std::uint64_t M, bool N, str S>
CharClass points(detail::CpSet<M, N, S>) {
  return CharClass::of(M, N, S.view());
}

bool same_below(const CharClass& a, const CharClass& b, char32_t end) {
  for (char32_t cp = 0; cp < end; ++cp)
    if (holds(a, cp) != holds(b, cp)) return false;
  return true;
}

void a_spelling_reads_as_scalars() {
  const auto wide = CharClass::of(0, true, R"('\\\r\n\u2028)");
  CHECK(!holds(wide, U'\\') && !holds(wide, U'\r') && holds(wide, U'r') &&
        !holds(wide, 0x2028));
  CHECK(wide.invalid);
  const auto wideSign = CharClass::of(0, false, R"(\u00e9+\\-)");
  CHECK(holds(wideSign, U'\\') && holds(wideSign, U'-') &&
        holds(wideSign, 0xE9));
  CHECK(!wideSign.invalid);
}

// A union reads as the spelling that holds them all.
void a_union_reads_as_one_spelling() {
  CHECK(same_below(points(GrammarSpec::cr<R"(+\\-)"> | GrammarSpec::cr<R"(é)">),
                   points(GrammarSpec::cr<R"(é+\\-)">), 0x100));
  CHECK(same_below(points(GrammarSpec::cr<R"(\\-^a)"> | GrammarSpec::uc::Nd),
                   points(GrammarSpec::cr<R"(\\-^aé)"> | GrammarSpec::uc::Nd),
                   0xE9));
  const auto outside = points(~GrammarSpec::cr<R"(-\\^)">);
  CHECK(!holds(outside, U'\\') && !holds(outside, U'-') &&
        !holds(outside, U'^') && holds(outside, U'a'));
}

// Whether a class of code points holds exactly `in` among `probe`.
template <std::uint64_t M, bool N, str S>
bool holds_exactly(detail::CpSet<M, N, S> set, std::u32string_view probe,
                   std::u32string_view in) {
  const CharClass c = points(set);
  for (const char32_t cp : probe)
    if (holds(c, cp) != (in.find(cp) != std::u32string_view::npos))
      return false;
  return true;
}

// Each side of a union reads as it did alone: a literal `-` at the seam opens
// no range, and a `\0` before a digit stays NUL.
void a_union_reads_each_side_as_alone() {
  CHECK(holds_exactly(GrammarSpec::cr<R"(é\0)"> | GrammarSpec::cr<"1ü">,
                      std::u32string_view(U"\u00e9\0\u00011\u00fc", 5),
                      std::u32string_view(U"\u00e9\0\u00fc1", 4)));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é-)"> | GrammarSpec::cr<R"(ü)">,
                      U"\u00e9-\u00ea\u00fc", U"\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é)"> | GrammarSpec::cr<R"(-ü)">,
                      U"\u00e9-\u00ea\u00fc", U"\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é-)"> | GrammarSpec::cr<R"(-ü)">,
                      U"\u00e9-\u00ea\u00fc", U"\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(aé-)"> | GrammarSpec::cr<"z">,
                      U"a\u00e9-mz", U"a\u00e9-z"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é\\)"> | GrammarSpec::cr<R"(x41ü)">,
                      U"\u00e9\\x41A\u00fc", U"\u00e9\\x41\u00fc"));
  using Joined = decltype(GrammarSpec::cr<R"(é-)"> | GrammarSpec::cr<R"(ü)">);
  CHECK(detail::word_class<Joined>::has(U'-'));
  CHECK(!detail::word_class<Joined>::has(U'\u00ea'));
  // A dash after a range already read alone: the seam leaves it as spelled.
  CHECK(holds_exactly(GrammarSpec::cr<R"(à-é)"> | GrammarSpec::cr<R"(-ü)">,
                      U"\u00e0\u00e5\u00e9-\u00ea\u00fc",
                      U"\u00e0\u00e5\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(à-é-)"> | GrammarSpec::cr<R"(ü)">,
                      U"\u00e0\u00e5\u00e9-\u00ea\u00fc",
                      U"\u00e0\u00e5\u00e9-\u00fc"));
}

// `'\'` escapes its closing quote and stays open; `'\\'` closes.
void a_wide_string_body_excludes_the_backslash(const Parser& parser) {
  const ParseResult open = parser.parse("'\\'", cursiv::kNoCancel);
  CHECK(!(open.accepted && open.diagnostics.empty()));
  const ParseResult closed = parser.parse("'\\\\'", cursiv::kNoCancel);
  CHECK(closed.accepted && closed.diagnostics.empty());
}

}  // namespace

void run() {
  a_spelling_reads_as_scalars();
  a_union_reads_as_one_spelling();
  a_union_reads_each_side_as_alone();
  a_wide_string_body_excludes_the_backslash(
      *tdual::generated::D2::createParser());
}

}  // namespace spec_scalar

// A dialect reads its base's documents as the base does, and what only it
// spells into the base's tree.
namespace derived {

namespace {

const tderive::ast::Doc* doc_of(const cursiv::ParseResult& r) {
  return r.accepted && !r.cst().recovered() ? r.valueAs<tderive::ast::Doc>()
                                            : nullptr;
}

void a_dialect_reads_what_its_base_reads() {
  const auto base = tderive::generated::Base::createParser();
  const auto dialect = tderive::generated::Dialect::createParser();
  for (const cursiv::Parser* p : {base.get(), dialect.get()}) {
    const cursiv::ParseResult r =
        p->parse("a = 1\nb = 22\n", cursiv::kNoCancel);
    const tderive::ast::Doc* doc = doc_of(r);
    CHECK(doc != nullptr && doc->items.size() == 2);
    CHECK(doc != nullptr && doc->items[1]->name == "b" &&
          doc->items[1]->value == 22);
  }
}

void only_the_dialect_reads_its_own_spellings() {
  constexpr std::string_view text = "a = 0x1f # hex\nb = 2\n";
  const auto base = tderive::generated::Base::createParser();
  CHECK(doc_of(base->parse(text, cursiv::kNoCancel)) == nullptr);
  const auto dialect = tderive::generated::Dialect::createParser();
  const cursiv::ParseResult r = dialect->parse(text, cursiv::kNoCancel);
  const tderive::ast::Doc* doc = doc_of(r);
  CHECK(doc != nullptr && doc->items.size() == 2);
  CHECK(doc != nullptr && doc->items[0]->value == 31);
}

// A dialect adds an alternative to a node rule of its base: the new one builds
// a class derived from the rule's, and the base's own alternative stays.
void a_dialect_adds_an_alternative_to_a_node_rule() {
  constexpr std::string_view text = "*a = 1\nb = 22\n";
  const auto base = tderive::generated::Base::createParser();
  CHECK(doc_of(base->parse(text, cursiv::kNoCancel)) == nullptr);
  const auto dialect = tderive::generated::RuleDialect::createParser();
  const cursiv::ParseResult r = dialect->parse(text, cursiv::kNoCancel);
  const tderive::ast::Doc* doc = doc_of(r);
  CHECK(doc != nullptr && doc->items.size() == 2);
  CHECK(doc != nullptr &&
        doc->items[0]->type == &cursiv::kAstTypeTag<tderive::ast::Starred> &&
        doc->items[0]->name == "a" && doc->items[0]->value == 1);
  CHECK(doc != nullptr &&
        doc->items[1]->type == &cursiv::kAstTypeTag<tderive::ast::Item> &&
        doc->items[1]->name == "b" && doc->items[1]->value == 22);
}

// A refusal in a rule asks the terminal the grammar in force spells, not the
// one its base declared.
void a_refusal_asks_the_dialects_terminal() {
  const auto base = tderive::generated::Base::createParser();
  const auto dialect = tderive::generated::Dialect::createParser();
  const auto reads = [](const cursiv::Parser& p, std::string_view text) {
    return doc_of(p.parse(text, cursiv::kNoCancel)) != nullptr;
  };
  CHECK(!reads(*base, "let = 1\n") && reads(*base, "var = 1\n"));
  CHECK(reads(*dialect, "let = 1\n") && !reads(*dialect, "var = 1\n"));
  CHECK(reads(*dialect, "variant = 1\n") && reads(*dialect, "letter = 1\n"));
}

// A literal's guard asks the terminal the grammar in force spells too: `in`
// runs into a letter under the base, and into a digit as well under the
// dialect.
void a_literal_guard_asks_the_dialects_terminal() {
  const auto clean = [](const cursiv::Parser& p, std::string_view text) {
    const std::string source = "guard:" + std::string(text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    return r.accepted && r.diagnostics.empty();
  };
  const auto base = tderive::generated::Base::createParser();
  const auto dialect = tderive::generated::Dialect::createParser();
  CHECK(clean(*base, "in1") && clean(*base, "in 1") && !clean(*base, "ina"));
  CHECK(!clean(*dialect, "in1") && clean(*dialect, "in 1") &&
        !clean(*dialect, "ina"));
}

// The text a data rule joins reads each part through the converter the
// dialect restated.
void a_joined_part_runs_the_dialects_converter() {
  const auto paths = [](const cursiv::Parser& p, std::string_view text) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* doc = static_cast<const ttext::ast::Doc*>(r.value);
    return r.accepted && r.diagnostics.empty() && doc != nullptr &&
                   doc->paths.size() == 1
               ? std::string(doc->paths[0])
               : std::string("<none>");
  };
  const auto parser = ttext::generated::Dialect::createParser();
  CHECK(paths(*parser, "@@ab.@@cd") == "ab.cd");
  CHECK(paths(*parser, "old") == "canonical");
  CHECK(paths(*parser, "new") == "new");
  CHECK(paths(*parser, "last") == "last");
}

// A case-insensitive base makes its dialects case-insensitive: the keyword in
// any case, beyond ASCII too, and the punctuation as it is.
void a_dialect_inherits_case_insensitivity() {
  const auto reads = [](const cursiv::Parser& p, std::string_view text) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    return r.accepted && r.diagnostics.empty();
  };
  const std::unique_ptr<cursiv::Parser> parser =
      ttext::generated::Dialect::createParser();
  CHECK(reads(*parser, "début: @@ab.@@cd"));
  CHECK(reads(*parser, "DÉBUT: @@ab.@@cd"));
  CHECK(reads(*parser, "Début : @@ab.@@cd"));
  CHECK(!reads(*parser, "DÉBUTS: @@ab.@@cd"));
  CHECK(!reads(*parser, "DEBUT: @@ab.@@cd"));
  CHECK(reads(*parser, "@@ab.@@cd [raw]"));
  CHECK(!reads(*parser, "@@ab.@@cd [RAW]"));
  // The tree's readers fold the keyword too.
  CHECK(parser->getGrammar().spellingFolds("début"));
  CHECK(!parser->getGrammar().spellingFolds(":"));
}

}  // namespace

void run() {
  a_dialect_reads_what_its_base_reads();
  a_dialect_inherits_case_insensitivity();
  only_the_dialect_reads_its_own_spellings();
  a_dialect_adds_an_alternative_to_a_node_rule();
  a_refusal_asks_the_dialects_terminal();
  a_literal_guard_asks_the_dialects_terminal();
  a_joined_part_runs_the_dialects_converter();
}

}  // namespace derived

int main() {
  expr::run();
  grammar_source::run();
  grammar_utils::run();
  grammar_spec::run();
  dump::run();
  default_grammar::run();
  wide_docs::run();
  compiler::run();
  spec_scalar::run();
  derived::run();
  return cursiv::test::report("grammar");
}
