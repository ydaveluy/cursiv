// What a declared grammar goes through before an engine reads it: its
// overrides, then the creations its rules imply.
#pragma once

#include <cstddef>
#include <type_traits>

#include "cursiv/grammar/ExprShape.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/utils/typelist.hpp"

namespace cursiv::detail {
namespace ov {

// The grammars a grammar extends; empty at the root.
template <class G>
struct parents_of {
  using type = TypeList<>;
};
template <class G>
  requires requires { typename G::parents; }
struct parents_of<G> {
  using type = typename G::parents;
};

// Index a grammar's local replacements once by target.
template <class L>
struct replacements;
template <class... Rs>
struct replacements<TypeList<Rs...>> {
  using targets = TypeList<typename Rs::target...>;
  using index = idx_tree<std::index_sequence_for<Rs...>, targets>;
  static_assert(
      (requires { index::at(std::type_identity<typename Rs::target>{}); } &&
       ...),
      "a grammar replaces the same target twice in its overrides list");
  template <class R>
  using find = tl_at_t<index_of<R, targets>::value,
                       TypeList<typename Rs::definition..., void>>;
};
template <class G, class R>
using local_override =
    typename replacements<typename G::overrides>::template find<R>;
template <class G, class R>
concept HasOverride = !std::is_void_v<local_override<G, R>>;

template <class G, class R>
struct overrides_rule_of;
template <class L, class R>
inline constexpr bool parents_override = false;
template <class... Ps, class R>
inline constexpr bool parents_override<TypeList<Ps...>, R> =
    (overrides_rule_of<Ps, R>::value || ...);
template <class G, class R>
struct overrides_rule_of
    : std::bool_constant<HasOverride<G, R> ||
                         parents_override<typename parents_of<G>::type, R>> {};
template <class G, class R>
inline constexpr bool overrides_rule = overrides_rule_of<G, R>::value;

// The grammar that owns the nearest replacement.
template <class G, class R, bool Here = HasOverride<G, R>>
struct override_decl;

// The overriding parents, one per declaration they reach: the two sides of a
// diamond whose common ancestor overrides reach one override, not two.
template <class R, class Ws, class Decls = TypeList<>>
struct one_per_decl {
  using type = TypeList<>;
};
template <class R, class W, class... Ws, class Decls>
struct one_per_decl<R, TypeList<W, Ws...>, Decls> {
  using D = typename override_decl<W, R>::owner;
  using rest = typename one_per_decl<R, TypeList<Ws...>,
                                     tl_cat_t<Decls, TypeList<D>>>::type;
  using type =
      cond_t<tl_has<D, Decls>::value, rest, tl_cat_t<TypeList<W>, rest>>;
};

// The parents that override, one per declaration.
template <class R, class L>
struct choose_parent {
  using winners = TypeList<>;
};
template <class R, class... Ps>
struct choose_parent<R, TypeList<Ps...>> {
  using winners = typename one_per_decl<
      R, tl_cat_t<cond_t<overrides_rule<Ps, R>, TypeList<Ps>, TypeList<>>...>>::
      type;
};
template <class R, class G>
using winners_t =
    typename choose_parent<R, typename parents_of<G>::type>::winners;

// The one parent whose rule applies when `G` does not override it; two are
// refused.
template <class R, class G>
struct standing_parent {
  using type = winners_t<R, G>;
  static_assert(tl_size<type>::value <= 1,
                "two parent grammars override the same rule: override it "
                "again in this grammar to choose one");
};
template <class R, class G>
using standing_t = typename standing_parent<R, G>::type;

// The splice, the only walk that rebuilds a body: `super` becomes the body
// the parents made effective, and every other node is rebuilt over its
// children.
template <class B, class E, class Children = typename ExprShape<E>::children>
struct plug;
template <class B, class E>
using plug_t = typename plug<B, E>::type;
template <class B, class E, class... Ks>
struct plug<B, E, TypeList<Ks...>> {
  using type = typename ExprShape<E>::template rebind<plug_t<B, Ks>...>;
};
template <class B, class D>
struct plug<B, SuperT<D>, TypeList<>> {
  using type = typename B::type;
};
// A write takes the parent's body as the operand it would take written out.
template <class B, template <auto, class> class Write, auto Sp, class E>
  requires writes_value<Write<Sp, E>>
struct plug<B, Write<Sp, E>, TypeList<E>> {
  using type = Write<Sp, typename operand_of<plug_t<B, E>>::type>;
};
// A sequence and a choice rebuild through their own operator, which
// flattens. An unordered group does not: a group spliced in as one of its
// items stays one item.
template <class B, class... Es>
struct plug<B, Seq<Es...>, TypeList<Es...>> {
  using type = flat_of_t<Seq, plug_t<B, Es>...>;
};
template <class B, class... Es>
struct plug<B, Choice<Es...>, TypeList<Es...>> {
  using type = flat_of_t<Choice, plug_t<B, Es>...>;
};

template <class W, class R>
struct override_decl_up;
template <class P, class R>
struct override_decl_up<TypeList<P>, R> : override_decl<P, R> {};
template <class G, class R, bool Here>
struct override_decl : override_decl_up<standing_t<R, G>, R> {};
template <class G, class R>
struct override_decl<G, R, true> {
  using owner = G;
};

// An override keeps the rule's name: `declared` is the base rule, the rest is
// the override's. `I` is the rule it replaces, used for a slot it leaves empty.
template <class R, class O, auto B, class I>
struct Overridden : O {
  using declared = R;
  using inherited = I;
  static constexpr auto body = B;
  static_assert(std::is_same_v<typename O::kind, typename R::kind>,
                "an override must keep the kind of the rule it replaces: "
                "override a terminal with a terminal<>, a rule with a "
                "rule<>, and an infix rule with an infix<>");
};

template <class G, class R, bool Ov = overrides_rule<G, R>>
struct eff_rule {
  using type = R;
};
// What the parents made effective; the first parent's rule where several
// override, with matching converters required where the child states none.
template <class R, class W>
struct parent_rule {
  using type = R;
};
template <class R, class P, class... Ps>
struct parent_rule<R, TypeList<P, Ps...>> {
  using type = typename eff_rule<P, R>::type;
};
// What `super` stands for in `G`'s override: read only where one is spelled,
// so a body without it needs no choice between two parents.
template <class G, class R>
struct super_body {
  static_assert(tl_size<winners_t<R, G>>::value <= 1,
                "two parent grammars override this rule, so `super` in the "
                "override here names neither: write the body without it");
  using type =
      std::remove_cv_t<decltype(parent_rule<R, winners_t<R, G>>::type::body)>;
};
template <class R, class Ws>
struct slots_agree;
// An inherited override reuses the parent's effective rule.
template <class G, class R>
struct eff_rule<G, R, true> : parent_rule<R, standing_t<R, G>> {};
template <class G, class R>
  requires HasOverride<G, R>
struct eff_rule<G, R, true> {
  using O = local_override<G, R>;
  using W = winners_t<R, G>;
  static_assert(!slot_empty<O> || slots_agree<R, W>::value,
                "two parent grammars give this rule different converters: "
                "state one in the override here");
  static auto substituted() {
    if constexpr (requires { typename O::expression; }) {
      using E = plug_t<super_body<G, R>, typename O::expression>;
      return Rule<E{}>::body;
    } else {
      return plug_t<super_body<G, R>, std::remove_cv_t<decltype(O::body)>>{};
    }
  }
  using type = Overridden<R, O, decltype(substituted()){},
                          typename parent_rule<R, W>::type>;
};

// The nearest override with a converter, or the original declaration.
template <class R>
struct slot_holder {
  using type = declared_of_t<R>;
};
template <class R, class O, auto B, class I>
struct slot_holder<Overridden<R, O, B, I>>
    : cond_t<slot_empty<O>, slot_holder<I>, std::type_identity<O>> {};

// Two parents agree when their rules carry one converter, wherever stated.
template <class R, class Ws>
struct slots_agree : std::true_type {};
template <class R, class P, class... Ps>
struct slots_agree<R, TypeList<P, Ps...>>
    : std::bool_constant<(
          std::is_same_v<
              typename slot_holder<typename eff_rule<P, R>::type>::type::slot,
              typename slot_holder<
                  typename eff_rule<Ps, R>::type>::type::slot> &&
          ...)> {};

// A rule's own body, with its root create removed.
template <class X, bool Node = std::is_same_v<typename X::kind, node_kind>>
struct stage_body {
  using type = rule_body_t<X>;
};
template <class X>
struct stage_body<X, true> {
  using type = unnamed_data_operands_t<rule_body_t<X>>;
};

// The class a grammar declares as its word boundary; `w` by default.
template <class WB>
struct declared_bound {
  static_assert(
      sizeof(WB) == 0,
      "a grammar's `word_boundary` must be a character class, such as "
      R"(`static constexpr auto word_boundary = cr<"a-zA-Z0-9_-">;`, )"
      R"(`uc::XID_Continue`, or `cr<"a-zA-Z0-9_$"> | uc::XID_Continue`)");
};
template <std::uint64_t M, bool N, str S>
struct declared_bound<CpSet<M, N, S>> {
  using type = CpSet<M, N, S>;
};
template <class... Es>
struct declared_bound<Choice<Es...>> {
  static_assert(sizeof...(Es) == 0,
                "a grammar's `word_boundary` must be one character class, "
                "and this is a choice of other expressions: join classes "
                R"(only, with `|`, as in `cr<"a-z"> | cr<"_">` or )"
                R"(`uc::XID_Continue | cr<"_$">`)");
};
template <class G>
consteval auto bound_of() {
  if constexpr (requires { G::word_boundary; }) {
    return typename declared_bound<
        std::remove_cvref_t<decltype(G::word_boundary)>>::type{};
  } else {
    // Two parents hide the name only by ambiguity: every `GrammarSpec`
    // declares one.
    static_assert(tl_size<typename parents_of<G>::type>::value < 2,
                  "two parent grammars declare different `word_boundary` "
                  "classes: declare `word_boundary` in this grammar to choose "
                  "one");
    return std::remove_cvref_t<decltype(GrammarSpec::w)>{};
  }
}

// Whether a grammar declares its literals case-insensitive; no by default.
template <class G>
consteval bool case_of() {
  if constexpr (requires { G::case_insensitive; }) {
    return G::case_insensitive;
  } else {
    static_assert(tl_size<typename parents_of<G>::type>::value < 2,
                  "two parent grammars declare different `case_insensitive` "
                  "values: declare `case_insensitive` in this grammar to "
                  "choose one");
    return false;
  }
}

// A grammar's `ignored` and `hidden` lists; empty by default.
template <class G>
struct ignored_of {
  static_assert(tl_size<typename parents_of<G>::type>::value < 2,
                "two parent grammars declare different `ignored` lists: "
                "declare `ignored` in this grammar to choose one");
  using type = TypeList<>;
};
template <class G>
  requires requires { typename G::ignored; }
struct ignored_of<G> {
  using type = typename G::ignored;
};
template <class G>
struct hidden_of {
  static_assert(tl_size<typename parents_of<G>::type>::value < 2,
                "two parent grammars declare different `hidden` lists: "
                "declare `hidden` in this grammar to choose one");
  using type = TypeList<>;
};
template <class G>
  requires requires { typename G::hidden; }
struct hidden_of<G> {
  using type = typename G::hidden;
};

}  // namespace ov

// A node rule's creation is either spelled in every alternative or carried by
// the rule's own element. Two shapes, one meaning; this leaves only the first.
namespace mat {

// What one expression is to the head of its alternative, in one walk:
//   heads    it gives the head on every path: a creation, or an adopted call
//   may      a head appears on some path
//   adopts   an adopted call appears on some path
//   writes   every path writes a member, so the node a nest wraps exists
//   touches  some path writes, creates or nests
//   wraps    it makes a new current node, so the head stops in front of it
//   inside   a second head can appear on one path
//   late     a call is adopted where the current node is not empty
// The default is none of them.
struct blank {
  static constexpr bool heads = false, may = false, adopts = false,
                        writes = false, touches = false, wraps = false,
                        inside = false, late = false;
};
template <class E>
struct look : blank {};

// An operand builds a node of its own, by the same rules as an alternative.
template <class E>
struct operand : blank {
  static constexpr bool writes = true, touches = true, inside = look<E>::inside,
                        late = look<E>::late;
};
template <auto Sp, class E>
struct look<Assign<Sp, E>> : operand<E> {};
template <auto Sp, class E>
struct look<Append<Sp, E>> : operand<E> {};

// A create absorbs what surrounds it, so a second head ends up inside it.
template <class T, class E>
struct look<Create<T, E>> : blank {
  static constexpr bool heads = true, may = true, touches = true,
                        inside = look<E>::may || look<E>::inside,
                        late = look<E>::late;
};
template <auto P, class E>
struct look<Flag<P, E>> : look<E> {
  static constexpr bool writes = true, touches = true;
};

// The head comes from the callee and the rule adopts it.
template <class R>
struct look<Ref<R>> : blank {
  static constexpr bool heads = is_node_rule<R> || is_infix_rule<R>;
  static constexpr bool may = heads, adopts = heads;
};

// A nest wraps the current node: it heads nothing, what follows is the
// wrapper's, and a head inside it replaces the wrapper.
template <class T, auto P, class E>
struct look<Nest<T, P, E>> : blank {
  static constexpr bool wraps = true, touches = true,
                        inside = look<E>::may || look<E>::inside,
                        late = look<E>::late;
};

// A sequence heads with its head region, wherever the algebra put it.
template <class... Es>
struct look<Seq<Es...>> {
  static constexpr bool heads = (look<Es>::heads || ...);
  static constexpr bool may = (look<Es>::may || ...);
  static constexpr bool adopts = (look<Es>::adopts || ...);
  static constexpr bool writes = (look<Es>::writes || ...);
  static constexpr bool touches = (look<Es>::touches || ...);
  static constexpr bool wraps = (look<Es>::wraps || ...);
  static constexpr bool inside =
      (look<Es>::inside || ...) ||
      (0u + ... + static_cast<unsigned>(look<Es>::may)) > 1u;
  static constexpr bool late = [] {
    bool touched = false, found = false;
    const auto read = [&](bool adopts, bool touches, bool late) {
      found |= late || (touched && adopts);
      touched |= touches;
    };
    (read(look<Es>::adopts, look<Es>::touches, look<Es>::late), ...);
    return found;
  }();
};
template <class... Es>
struct look<Unordered<Es...>> : look<Seq<Es...>> {
  static constexpr unsigned headOperands =
      (0u + ... + static_cast<unsigned>(look<Es>::may));
  static constexpr unsigned wrapOperands =
      (0u + ... + static_cast<unsigned>(look<Es>::wraps));
  static constexpr bool inside =
      (look<Es>::inside || ...) || headOperands > 1u ||
      ((look<Es>::may &&
        wrapOperands > static_cast<unsigned>(look<Es>::wraps)) ||
       ...);
  // Each operand follows every other one in some order.
  static constexpr unsigned touchOperands =
      (0u + ... + static_cast<unsigned>(look<Es>::touches));
  static constexpr bool late =
      ((look<Es>::late ||
        (look<Es>::adopts &&
         touchOperands > static_cast<unsigned>(look<Es>::touches))) ||
       ...);
};

// A choice gives the head only if every branch does -- but one branch that
// creates is a second head all the same.
template <class... As>
struct look<Choice<As...>> {
  static constexpr bool heads = (look<As>::heads && ...);
  static constexpr bool may = (look<As>::may || ...);
  static constexpr bool adopts = (look<As>::adopts || ...);
  static constexpr bool writes = (look<As>::writes && ...);
  static constexpr bool touches = (look<As>::touches || ...);
  static constexpr bool wraps = (look<As>::wraps || ...);
  static constexpr bool inside = (look<As>::inside || ...);
  static constexpr bool late = (look<As>::late || ...);
};

// One that may match nothing heads nothing, and one that can repeat a head
// has a second. Either way each iteration wraps again.
template <std::size_t Mn, std::size_t Mx, class E>
struct look<Repeat<Mn, Mx, E>> : look<E> {
  static constexpr bool heads = Mn >= 1 && look<E>::heads;
  static constexpr bool writes = Mn >= 1 && look<E>::writes;
  static constexpr bool inside = look<E>::inside || (Mx > 1 && look<E>::may);
  static constexpr bool late =
      look<E>::late || (Mx > 1 && look<E>::touches && look<E>::adopts);
};

template <class I, class H, class E>
struct look<Skip<I, H, E>> : look<E> {};

// An alternative is one sequence, or one part that is not one.
template <class A>
struct alt_parts {
  using type = TypeList<A>;
};
template <class... Es>
struct alt_parts<Seq<Es...>> {
  using type = TypeList<Es...>;
};

// The creation claims only what stands before the first wrapper, as a spelled
// create does.
template <class L>
struct cut {
  using head = L;
  using rest = TypeList<>;
};
template <class... Es>
  requires(look<Es>::wraps || ...)
struct cut<TypeList<Es...>> {
  static constexpr std::size_t first = [] {
    constexpr bool wraps[] = {look<Es>::wraps...};
    std::size_t i = 0;
    while (!wraps[i]) ++i;
    return i;
  }();

  template <std::size_t Start, std::size_t... Is>
  static auto slice(std::index_sequence<Is...>)
      -> TypeList<pack_at_t<Start + Is, Es...>...>;
  using head = decltype(slice<0>(std::make_index_sequence<first>{}));
  using rest =
      decltype(slice<first>(std::make_index_sequence<sizeof...(Es) - first>{}));
};
template <class A>
using parts = cut<typename alt_parts<A>::type>;

// The head the parts imply is the most derived class declaring the members
// they write; the rule's class stands where they write nothing.
template <class E, class RT,
          bool Mute = std::is_same_v<typename cands<E>::type, TypeList<>> &&
                      std::is_same_v<typename adopt_cands<E, TypeList<>>::type,
                                     TypeList<>>>
struct head_type {
  using type = typename branch_type<E, TypeList<>>::type;
};
// Writes nothing, adopts nothing: it names no class, so the rule's class
// applies, as a nest after it still needs a node to wrap.
template <class E, class RT>
struct head_type<E, RT, true> {
  using type = RT;
};

// The root create that was removed: it tells `create<W> + some(nest<..>)`,
// which has a node to wrap, from `nest<..>` alone.
template <class B>
struct root_create_class {
  using type = void;
};
template <class T, class E>
struct root_create_class<Create<T, E>> {
  using type = T;
};

// One alternative, given the head it needs. Parts in front of the wrapper
// are claimed by the creation; with none, a spelled head claims the whole
// alternative; otherwise it is left as it is, and `checked` refuses it.
template <class RootClass, class Expr, class RT>
struct claimed_head {
  // Reading the candidates refuses a directive that never runs.
  using runs = typename cands<Expr>::type;
  using type = RootClass;
};
template <class Expr, class RT>
struct claimed_head<void, Expr, RT> : head_type<Expr, RT> {};

template <class RootClass, class RT, class A, class HeadL, class Rest>
struct head_of {
  using expr = typename seq_of<HeadL>::type;
  using T = typename claimed_head<RootClass, expr, RT>::type;
  using claimed =
      typename seq_of<tl_cat_t<TypeList<Create<T, expr>>, Rest>>::type;
  static constexpr bool buries = !std::is_same_v<Rest, TypeList<>>;
  using type = cond_t<std::is_void_v<RootClass> &&
                          (look<expr>::may || (buries && !look<expr>::writes)),
                      A, claimed>;
};
template <class RootClass, class RT, class A, class Rest>
struct head_of<RootClass, RT, A, TypeList<>, Rest> {
  using type = Create<RootClass, A>;
};
template <class RT, class A, class Rest>
struct head_of<void, RT, A, TypeList<>, Rest> {
  using type = A;
};

// Whether a head region creates nodes of `RootClass`, or of classes derived
// from it, and no other.
template <class RootClass, class Head>
inline constexpr bool refines = false;
template <class RootClass, class E, class... Es>
inline constexpr bool refines<RootClass, TypeList<E, Es...>> = [] {
  using made =
      typename in_hand<TypeList<>, typename seq_of<TypeList<E, Es...>>::type,
                       false>::type;
  return !std::is_same_v<made, TypeList<>> && all_derive<made, RootClass>;
}();

// A spelled creation claims the whole alternative, so a call in it is a second
// head, and so is a creation that does not refine it.
template <class RootClass, class RT, class A,
          bool Heads =
              look<A>::heads && (std::is_void_v<RootClass> ||
                                 (!look<A>::adopts &&
                                  refines<RootClass, typename parts<A>::head>))>
struct headed_of : head_of<RootClass, RT, A, typename parts<A>::head,
                           typename parts<A>::rest> {};
template <class RootClass, class RT, class A>
struct headed_of<RootClass, RT, A, true> {
  using type = A;
};
template <class RootClass, class RT, class A>
using headed = typename headed_of<RootClass, RT, A>::type;

// An alternative whose head the text may leave out, and which spells no
// creation to carry the rule over that: it hands a node over on some paths
// only.
template <class A, class Head = typename parts<A>::head>
inline constexpr bool optional_head =
    !look<A>::heads && look<typename seq_of<Head>::type>::may;
template <class A>
inline constexpr bool optional_head<A, TypeList<>> = false;

// The creation algebra names it:  [bare...] [Create<T, ...>] Nest Nest ...
// One head, then a chain of wrappers. Both faults below are spellable. A head
// stands on every path once `Head`, and on some path once `Any`.
template <class L, bool Head = false, bool Any = false>
struct chain;
template <bool Head, bool Any>
struct chain<TypeList<>, Head, Any> {
  static constexpr bool twice = false;
  static constexpr bool bare = false;
};
template <class E, class... Rest, bool Head, bool Any>
struct chain<TypeList<E, Rest...>, Head, Any> {
  using L = look<E>;
  // A wrapper only counts where no head can stand there.
  static constexpr bool wraps = !L::may && L::wraps;
  using next = chain<TypeList<Rest...>, Head || L::heads || L::writes || wraps,
                     Any || L::may || wraps>;
  static constexpr bool twice = (L::may && Any) || L::inside || next::twice;
  static constexpr bool bare = (L::wraps && !L::heads && !Head) || next::bare;
};

// A failure here is a grammar this stage cannot complete. `Over` marks an
// override, whose type is the base rule's.
template <class RT, class A, bool Over>
struct checked {
  using c = chain<typename alt_parts<A>::type>;
  using hand = typename in_hand<TypeList<>, A, true>::type;
  static_assert(!Over || all_derive<hand, RT>,
                "this override builds a class outside the type of the rule it "
                "overrides: every caller of the rule expects that type, so the "
                "node the override creates, or the wrapper of its last nest, "
                "must be that class or a class derived from it");
  static_assert(!optional_head<A>,
                "this alternative returns a node that the text may leave out: "
                "a create<>, or a call to a rule that builds a node, is inside "
                "an option(), a repetition that may be empty, or one branch of "
                "a choice, so a text without it gives the rule no node. Put "
                "the node on every path, or create the rule's own node around "
                "it and let the optional part write into it");
  static_assert(
      !c::twice,
      "this alternative can create two nodes: the second replaces the "
      "first, which is then lost. An alternative starts at most one node, "
      "with a create<> or a call to a rule that builds a node, never both, "
      "and may then wrap it with nests. A branch of a choice that starts a "
      "node counts as one start, and each turn of a repetition of such a "
      "branch counts as another");
  static_assert(!look<A>::late,
                "this alternative calls a rule that builds a node after the "
                "current node was written, created or nested: a call adopts "
                "its node only while the current node is still empty, and the "
                "two nodes are never merged. Store the called node with "
                "`assign` or `append`, or write the shared part as a fragment "
                "(`static constexpr auto body = ...;`, an expression whose "
                "directives write the current node) and use it in each "
                "alternative that needs it");
  static_assert(!c::bare,
                "this alternative has a nest<> with nothing before it: a nest "
                "wraps the current node, so a create, a call to a rule that "
                "builds a node, or a write must come before it on every path");
  using type = A;
};

// The body, alternative by alternative; a choice keeps its arity.
template <class RT, class RootClass, class A, bool Over>
using checked_alt = checked<RT, headed<RootClass, RT, A>, Over>;
template <class RT, class RootClass, class B, bool Over>
struct materialize {
  using type = typename checked_alt<RT, RootClass, B, Over>::type;
};
template <class RT, class RootClass, bool Over, class... As>
struct materialize<RT, RootClass, Choice<As...>, Over> {
  using type = Choice<typename checked_alt<RT, RootClass, As, Over>::type...>;
};

// Whether the members of an infix rule's operands hold each of them: a node of
// the primary, or one the chain built.
template <class R, auto P, class Held = typename field_tag<P>::held>
inline constexpr bool operand_ok =
    buries_ok<TypeList<infix_answer_t<R>>, Held> &&
    stores_ok<typename handed_back<typename R::primary>::type, Held>;
template <class R, class L, bool Unary = is_unary_level<L>>
inline constexpr bool level_ok =
    operand_ok<R, R::left_pointer> && operand_ok<R, R::right_pointer>;
template <class R, class L>
inline constexpr bool level_ok<R, L, true> = operand_ok<R, L::operand_pointer>;
template <class R, bool Infix = is_infix_rule<R>>
inline constexpr bool operands_ok = true;
template <class R>
inline constexpr bool operands_ok<R, true> = []<class... Ls>(Levels<Ls...>) {
  return (level_ok<R, Ls> && ...);
}(typename R::levels{});

// Only a node rule needs a head: an infix rule's body is the climb's, and a
// terminal or data rule builds nothing.
template <class X, bool Node = is_node_rule<X>>
struct rule_body {
  static_assert(operands_ok<X>,
                "an operand member of this infix rule cannot hold every "
                "operand: an operand is a node of the primary rule, or one "
                "that another operator built. Make the primary a rule that "
                "builds a node, and give the member a type that all these "
                "classes derive from");
  using type = typename ov::stage_body<X>::type;
};
template <class X>
struct rule_body<X, true>
    : materialize<
          rule_type_t<X>,
          typename root_create_class<std::remove_cv_t<decltype(X::body)>>::type,
          typename ov::stage_body<X>::type, is_overridden<X>> {};

// The rule with the body its alternatives' creations are spelled in.
template <class R, auto B>
struct Materialized : R {
  using declared = R;
  static constexpr auto body = B;
};

// An override keeps its rule's kind, node or value: one that stops building a
// node would still answer the type of the rule it replaces.
template <class Rule>
consteval bool OverrideChangesKind() {
  static_assert(
      dependent_false<Rule>,
      "this override changes whether the rule builds a node: the rule it "
      "overrides builds a node and the override builds none, or the "
      "reverse. Build a node in the override (with a create<>, a directive "
      "or a call to a rule that builds one) exactly when the base rule does");
  return false;
}

template <class X, bool Over = is_overridden<X>>
inline constexpr bool node_kept = true;
template <class X>
inline constexpr bool node_kept<X, true> = [] {
  if constexpr (!(is_node_rule<X> == is_node_rule<inherited_of_t<X>>))
    return OverrideChangesKind<declared_of_t<X>>();
  return true;
}();

// An unchanged body keeps its rule: a wrapper would double every instantiation
// keyed on the rule.
template <class X, bool Same = std::is_same_v<typename rule_body<X>::type,
                                              typename ov::stage_body<X>::type>>
struct mat_rule {
  static_assert(node_kept<X>);
  using type = Materialized<X, typename rule_body<X>::type{}>;
};
template <class X>
struct mat_rule<X, true> {
  static_assert(node_kept<X>);
  using type = X;
};

}  // namespace mat

// `ignored` and `hidden` each accept a rule or a list.
template <template <class> class Rule, class X>
struct rules_of {
  using type = TypeList<Rule<X>>;
};
template <template <class> class Rule, class... Ts>
struct rules_of<Rule, TypeList<Ts...>> {
  using type = TypeList<Rule<Ts>...>;
};

// A declared grammar as an engine reads it, rule by rule from `entry` down:
// overrides applied, and a creation spelled in every alternative of a node
// rule.
template <class G>
struct Normalize {
  template <class R>
  using in_force = typename ov::eff_rule<G, declared_of_t<R>>::type;

  // The rule a reference to `R` names here.
  template <class R>
  using rule = typename mat::mat_rule<in_force<R>>::type;
  // Its body as an engine reads it; `rule<R>::body` may still be as written.
  template <class R>
  using body = typename mat::rule_body<in_force<R>>::type;

  static_assert(
      requires { typename G::entry; },
      "this grammar names no entry rule: declare `using entry = "
      "...;` with the rule a document is read as");
  static_assert(
      !requires { typename G::ignore; } && !requires { typename G::hide; },
      "this grammar declares `ignore` or `hide` as a setting: the "
      "settings are `using ignored = ...;` and `using hidden = "
      "...;`. `ignore<...>` and `hide<...>` are the arguments of "
      "skip()");
  using entry = rule<typename G::entry>;
  using ignored =
      typename rules_of<rule, typename ov::ignored_of<G>::type>::type;
  using hidden = typename rules_of<rule, typename ov::hidden_of<G>::type>::type;
  static constexpr auto word_boundary = ov::bound_of<G>();
  static constexpr bool case_insensitive = ov::case_of<G>();
};
}  // namespace cursiv::detail
