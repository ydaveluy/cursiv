// The expression layer: NTTP usability, operator+ flattening, create
// absorption, combinator shapes, directive shapes.

#include "cursiv/grammar/expr.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/ImageOf.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/word_final_in.hpp"
#include "cursiv/utils/ctstring.hpp"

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

// `leading` and `trailing` spell one more optional separator at that end,
// inside the optional list; a committed list commits on its first prefix.
template <class A, class B>
constexpr bool alike(A, B) {
  return std::is_same_v<A, B>;
}
struct ListEnds : GrammarSpec {
  static constexpr auto sep = lit<",">;
  static constexpr auto end = option(sep);
  static constexpr auto list = some(ref<R1>, sep);
  static_assert(alike(some(ref<R1>, sep, leading), end + list));
  static_assert(alike(some(ref<R1>, sep, trailing), list + end));
  static_assert(alike(some(ref<R1>, sep, leading, trailing), end + list + end));
  static_assert(alike(many(ref<R1>, sep, leading), option(end + list)));
  static_assert(alike(many(ref<R1>, sep, trailing), option(list + end)));
  static_assert(alike(many(ref<R1>, sep, leading, trailing),
                      option(end + list + end)));

  static constexpr auto a = lit<"a">;
  static constexpr auto b = lit<"b">;
  static constexpr auto item = commit(a, b);
  static constexpr auto rest = many(commit(sep + a, b));
  static_assert(alike(some(item, sep, leading), end + a + b + rest));
  static_assert(alike(some(item, sep, trailing), a + b + rest + end));
  static_assert(alike(many(item, sep, leading),
                      option(commit(end + a, b + rest))));
  static_assert(alike(many(item, sep, trailing),
                      option(commit(a, b + rest + end))));
};

// Several words are the alternatives they spell.
struct SeveralWords : GrammarSpec {
  static_assert(alike(kw<"a", "b", "[">, kw<"a"> | kw<"b"> | kw<"[">));
  static_assert(alike(ikw<"a", "b", "[">, ikw<"a"> | ikw<"b"> | ikw<"[">));
};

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
template <std::uint64_t M, bool N, str Word>
consteval bool ends_in(std::string_view spelling,
                       detail::CpSet<M, N, Word> /*word*/,
                       bool folded = false) {
  return detail::word_final_in(spelling, M, N, Word.view(), folded);
}
static_assert(ends_in("if", XC{}) && !ends_in("(", XC{}));
static_assert(ends_in("où", XC{}) && !ends_in("→", XC{}));
static_assert(ends_in("IF", GrammarSpec::cr<"a-z">, true) &&
              !ends_in("IF", GrammarSpec::cr<"a-z">));
static_assert(ends_in("été", GrammarSpec::cr<R"(\u{80}-\u{10FFFF})">) &&
              !ends_in("été", GrammarSpec::cr<"a-z">));
static_assert(ends_in("if+", ~GrammarSpec::uc::L));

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
        detail::As<cursiv::default_converter<double>,
                   decltype(GrammarSpec::some(GrammarSpec::d))>>);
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
static_assert(std::is_same_v<
              GrammarSpec::terminal<
                  GrammarSpec::as<double>(GrammarSpec::some(GrammarSpec::d))>,
              cursiv::detail::TerminalRule<GrammarSpec::some(GrammarSpec::d),
                                           cursiv::default_converter<double>>>);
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

void a_key_reads_back_as_its_set() {
  int bad = 0;
  const auto check = [&bad](cursiv::detail::ClassRanges r) {
    r.merge();
    const std::string key = key_of(r);
    if (cursiv::detail::ClassRanges::of(key).r == r.r) return;
    if (++bad <= 5) std::printf("not read back: key [%s]\n", key.c_str());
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
  CHECK(bad == 0);
}

int main() {
  a_key_reads_back_as_its_set();
  return cursiv::test::report("expr_test");
}
