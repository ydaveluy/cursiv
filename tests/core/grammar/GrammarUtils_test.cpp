// Which rule a reference names once a derived grammar has had its say, all
// as `static_assert`s: the resolution is a type function.

#include "cursiv/grammar/GrammarUtils.hpp"

#include <concepts>
#include <cstdio>
#include <string_view>
#include <type_traits>

#include "cursiv/Check.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/utils/ctstring.hpp"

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

// The rule in force in `G`, and its body before its creation is spelled.
template <class G, class R>
using in_force = typename detail::Normalize<G>::template in_force<R>;
template <class G, class R>
using eff = typename detail::ov::stage_body<in_force<G, R>>::type;
using detail::ov::overrides_rule;

// Whether spelling its creation changed the rule.
template <class G, class R>
inline constexpr bool rewritten =
    !std::same_as<typename detail::Normalize<G>::template rule<R>,
                  in_force<G, R>>;

// Identity, not a forwarding wrapper: a new type here would double every
// instantiation keyed on the rule, for a grammar that overrides nothing.
static_assert(std::same_as<in_force<Doc, Doc::ID>, Doc::ID>);
static_assert(std::same_as<in_force<Doc, Doc::Root>, Doc::Root>);
static_assert(!overrides_rule<Doc, Doc::ID>);
static_assert(!overrides_rule<Doc, Doc::Root>);

struct Wide : extends<Doc> {
  using overrides =
      list<replace<Doc::ID, terminal<cr<"a-zA-Z_$"> + many(w | lit<"$">)>>>;
};

using Wid = in_force<Wide, Doc::ID>;

static_assert(overrides_rule<Wide, Doc::ID>);
// The override is a new type that remembers the rule it stands for: a
// diagnostic names the rule the author wrote.
static_assert(!std::same_as<Wid, Doc::ID>);
static_assert(std::same_as<Wid::declared, Doc::ID>);
// A terminal stays a terminal -- a kind change is refused where it is spelled.
static_assert(std::same_as<Wid::kind, Doc::ID::kind>);
// The body is the override's, and it is not the base's.
static_assert(std::same_as<eff<Wide, Doc::ID>,
                           decltype(GrammarSpec::cr<"a-zA-Z_$"> +
                                    GrammarSpec::many(GrammarSpec::w |
                                                      GrammarSpec::lit<"$">))>);
static_assert(!std::same_as<eff<Wide, Doc::ID>, eff<Doc, Doc::ID>>);
// ...and what nothing restates is still itself, in the same grammar.
static_assert(std::same_as<in_force<Wide, Doc::Word>, Doc::Word>);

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
    std::same_as<in_force<CatSeqT, Shapes::SeqT>::kind, Shapes::SeqT::kind>);
static_assert(
    std::same_as<in_force<CatSeqR, Shapes::SeqR>::kind, Shapes::SeqR::kind>);

struct Thrice : extends<CatSeqT> {
  using overrides = list<replace<Shapes::SeqT, terminal<super + lit<"y">>>>;
};

struct SpelledTwice : GrammarSpec {
  struct Body : terminal<lit<"a"> + lit<"b"> + lit<"z"> + lit<"y">> {};
  using entry = Body;
};

static_assert(overrides_rule<Thrice, Shapes::SeqT>);
static_assert(
    std::same_as<eff<Thrice, Shapes::SeqT>, base_body<SpelledTwice::Body>>);

// A grandchild that restates nothing still sees what its parents made
// effective: the question is asked of the grammar, and it answers up the chain.
struct Quiet : extends<Thrice> {};

static_assert(overrides_rule<Quiet, Shapes::SeqT>);
static_assert(
    std::same_as<eff<Quiet, Shapes::SeqT>, eff<Thrice, Shapes::SeqT>>);
static_assert(std::same_as<in_force<Quiet, Shapes::SeqT>,
                           in_force<Thrice, Shapes::SeqT>>);

// A diamond is legal while only one side restates the rule; the other's
// silence is not a competing answer. Two would be refused where they join.

struct Untouched : extends<Shapes> {};

struct Merged : extends<CatSeqT, Untouched> {};

static_assert(overrides_rule<Merged, Shapes::SeqT>);
static_assert(
    std::same_as<eff<Merged, Shapes::SeqT>, eff<CatSeqT, Shapes::SeqT>>);
static_assert(std::same_as<in_force<Merged, Shapes::SeqT>,
                           in_force<CatSeqT, Shapes::SeqT>>);
static_assert(std::same_as<in_force<Merged, Shapes::AltR>, Shapes::AltR>);

// ...and while both sides reach one override through their common ancestor:
// they restate nothing, so there is one answer and not two.
struct Left : extends<Thrice> {};
struct Right : extends<Thrice> {};
struct Joined : extends<Left, Right> {};

static_assert(overrides_rule<Joined, Shapes::SeqT>);
static_assert(
    std::same_as<eff<Joined, Shapes::SeqT>, eff<Thrice, Shapes::SeqT>>);
static_assert(std::same_as<in_force<Joined, Shapes::SeqT>,
                           in_force<Thrice, Shapes::SeqT>>);

// `Overridden` takes the override's declaration: what the override states of
// itself -- its slot, and the converter the slot carries -- is what the rule
// answers, the base's only where the override restates neither.

struct Tagged;

struct Slotted : extends<Doc> {
  using overrides = list<replace<Doc::ID, terminal<as<Tagged>(super)>>>;
};

static_assert(std::same_as<in_force<Slotted, Doc::ID>::slot,
                           cursiv::default_converter<Tagged>>);
static_assert(std::is_void_v<in_force<Doc, Doc::ID>::slot>);

// Two sides that restate a rule apart join where a grammar restates it once
// more, as the refusal advises: a body with no `super` needs neither side's.
struct Chosen : extends<CatSeqT, PreSeqT> {
  using overrides = list<replace<Shapes::SeqT, terminal<lit<"a">>>>;
};

static_assert(overrides_rule<Chosen, Shapes::SeqT>);
static_assert(std::same_as<eff<Chosen, Shapes::SeqT>, base_body<Shapes::OneT>>);

// ...and where one side states a converter and the other none, the
// restatement states its own.
struct Retagged : extends<Slotted, Wide> {
  using ignored = Doc::WS;
  using overrides = list<replace<Doc::ID, terminal<as<Tagged>(lit<"id">)>>>;
};

static_assert(std::same_as<in_force<Retagged, Doc::ID>::slot,
                           cursiv::default_converter<Tagged>>);

// ...and where both sides state one converter apart, it may state none.
struct Twin : extends<Doc> {
  using overrides = list<replace<Doc::ID, terminal<as<Tagged>(super)>>>;
};

struct Twins : extends<Slotted, Twin> {
  using ignored = Doc::WS;
  using overrides = list<replace<Doc::ID, terminal<lit<"id">>>>;
};

static_assert(
    std::same_as<detail::ov::slot_holder<in_force<Twins, Doc::ID>>::type::slot,
                 cursiv::default_converter<Tagged>>);

// A replacement may target a rule outside the entry.
struct Elsewhere : GrammarSpec {
  struct Never : terminal<lit<"never">> {};
};

struct Reaching : extends<Doc> {
  using overrides = list<replace<Elsewhere::Never, terminal<lit<"always">>>>;
};

static_assert(overrides_rule<Reaching, Elsewhere::Never>);
static_assert(!overrides_rule<Reaching, Doc::ID>);
static_assert(std::same_as<in_force<Reaching, Doc::ID>, Doc::ID>);

struct Made;

struct Built : GrammarSpec {
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  struct Node : rule<create<Made>(ref<ID>)> {};
  using entry = Node;
};

static_assert(std::same_as<eff<Built, Built::Node>, detail::Ref<Built::ID>>);

// The creation a node rule implies, spelled out first in its body.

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

// A body's alternatives, each asked whether it heads itself. This is the
// invariant the transformation exists to establish.
template <class B>
inline constexpr bool every_alt_heads = detail::mat::look<B>::heads;
template <class... As>
inline constexpr bool every_alt_heads<detail::Choice<As...>> =
    (detail::mat::look<As>::heads && ...);

// Nothing headed it: the whole alternative becomes the region of one creation.
static_assert(rewritten<G, G::Plain>);
static_assert(
    std::same_as<M::body<G::Plain>, detail::Create<Node, eff<G, G::Plain>>>);
// Written or implied, the creation gives one body: a root `create` is
// dropped, so both arrive here needing one.
static_assert(std::same_as<M::body<G::Plain>,
                           detail::Normalize<Spelled>::body<Spelled::Plain>>);

// Every alternative headed itself: nothing to do, and the body is untouched.
static_assert(!rewritten<G, G::Both>);
static_assert(std::same_as<M::body<G::Both>, eff<G, G::Both>>);

// One branch needed it: the other keeps the creation it spelled, and the arity
// of the choice does not move -- an alternative in is an alternative out.
static_assert(rewritten<G, G::Mixed>);
static_assert(std::same_as<M::body<G::Mixed>,
                           detail::Normalize<Spelled>::body<Spelled::Mixed>>);

// A rule that builds no node, and a terminal, need none.
static_assert(!rewritten<G, G::Data>);
static_assert(!rewritten<G, G::ID>);
static_assert(std::same_as<M::body<G::ID>, eff<G, G::ID>>);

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

static_assert(rewritten<Flat, Flat::SeqPlain>);
static_assert(
    std::same_as<
        F::body<Flat::SeqPlain>,
        detail::Create<Node, detail::Seq<detail::Lit<"a">,
                                         detail::Assign<&Node::name,
                                                        detail::Ref<G::ID>>>>>);

// The absorbed create came back over exactly the region it had claimed.
static_assert(std::same_as<F::body<Flat::SeqInner>, base_body<Flat::SeqInner>>);

static_assert(!rewritten<Flat, Flat::RefAdopt>);
static_assert(std::same_as<F::body<Flat::RefAdopt>, detail::Ref<Flat::Sub>>);

static_assert(rewritten<Flat, Flat::RepMany>);
// Each further turn of a repetition of a head is a head of its own.
static_assert(
    !detail::mat::look<detail::Repeat<1, 1, detail::Ref<Flat::Sub>>>::inside);
static_assert(detail::mat::look<detail::Repeat<
                  1, GrammarSpec::kUnbounded, detail::Ref<Flat::Sub>>>::inside);

// An operand of `unordered` may write what it adopts. Written by another one,
// the node would come late in one of the orders.
using Adopts = detail::Ref<Flat::Sub>;
using Writes = detail::Assign<&Node::name, detail::Ref<G::ID>>;
static_assert(!detail::mat::look<detail::Unordered<detail::Seq<Adopts, Writes>,
                                                   detail::Lit<"a">>>::late);
static_assert(detail::mat::look<detail::Unordered<detail::Seq<Writes, Adopts>,
                                                  detail::Lit<"a">>>::late);
static_assert(detail::mat::look<detail::Unordered<Adopts, Writes>>::late);
static_assert(detail::mat::look<
              detail::Unordered<detail::Seq<Adopts, Writes>, Writes>>::late);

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

// The head is the class declaring the members written, an `Inner`; the rule
// returns the wrapper, a `Wrap`.
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::AN>>, Wrap>);
static_assert(
    std::same_as<
        M::body<G::AN>,
        detail::Seq<detail::Create<Inner, detail::Assign<&Inner::name,
                                                         detail::Ref<G::ID>>>,
                    detail::Nest<Wrap, &Wrap::inner, detail::Lit<"!">>>>);

// A repetition holding a nest sets the same boundary, which the DSL's
// algebra alone would lose.
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::ANR>>, Inner>);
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
static_assert(rewritten<Fam, Fam::ARule>);
static_assert(
    std::same_as<FM::body<Fam::ARule>,
                 detail::Choice<
                     detail::Create<Inner, detail::Assign<&Inner::name,
                                                          detail::Ref<G::ID>>>,
                     detail::Ref<Fam::BRule>>>);
static_assert(detail::mat::look<FM::body<Fam::ARule>>::heads);

// A branch that leaves the family: the rule can only answer the base both
// share, and a reference to a class it bases is a head all the same.
static_assert(
    std::same_as<cursiv::detail::rule_type_t<Fam::Mixed>, cursiv::AstNode>);
static_assert(!rewritten<Fam, Fam::Mixed>);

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
static_assert(!rewritten<Chain, Chain::Post>);
static_assert(std::same_as<CM::body<Chain::Post>, eff<Chain, Chain::Post>>);
static_assert(detail::mat::look<CM::body<Chain::Post>>::heads);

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

// So is such a call inside a creation the rule spells, and another creation
// too, unless its class derives from the spelled one.
static_assert(!one_head<detail::mat::headed<
                  Wrap, Wrap, detail::Create<Inner, detail::Lit<"a">>>>);
static_assert(one_head<detail::mat::headed<
                  Inner, Inner, detail::Create<Wrap, detail::Lit<"a">>>>);
static_assert(
    !one_head<detail::mat::headed<Inner, Inner, detail::Ref<Flat::Sub>>>);

// What a member stores is one node too, wherever the directive stands.
template <class... Es>
using Stores = detail::Create<
    Wrap, detail::Seq<detail::Lit<"a">, detail::Assign<&Wrap::inner, Es...>>>;
using Call = detail::Ref<Flat::Sub>;
using Write = detail::Assign<&Inner::name, detail::Ref<G::ID>>;
static_assert(one_head<Stores<detail::Seq<Call, Write>>>);
static_assert(one_head<Stores<detail::Choice<Call, Write>>>);
static_assert(!one_head<Stores<detail::Seq<Call, detail::Lit<",">, Call>>>);
static_assert(
    !one_head<detail::Seq<
        Write,
        detail::Nest<Wrap, &Wrap::inner,
                     detail::Assign<&Wrap::inner, detail::Seq<Call, Call>>>>>);
static_assert(detail::mat::look<Stores<detail::Seq<Write, Call>>>::late);

// ...or stands where only some of the texts reach it, or in any order.
static_assert(
    !one_head<detail::mat::headed<
        Wrap, Wrap,
        detail::Seq<
            detail::Lit<"-">,
            detail::Choice<
                detail::Seq<detail::Create<Inner, detail::Lit<"a">>,
                            detail::Nest<Wrap, &Wrap::inner, detail::Lit<"b">>>,
                detail::Create<Inner, detail::Lit<"c">>>>>>);
static_assert(
    !one_head<detail::mat::headed<
        Wrap, Wrap,
        detail::Unordered<
            detail::Seq<detail::Create<Inner, detail::Lit<"a">>,
                        detail::Nest<Wrap, &Wrap::inner, detail::Lit<"b">>>,
            detail::Lit<"?">>>>);

// A nest needs a head on every text that reaches it, inside a part too.
static_assert(
    !one_head<detail::Unordered<
        detail::Seq<detail::Choice<detail::Ref<Flat::Sub>, detail::Lit<"-">>,
                    detail::Nest<Wrap, &Wrap::inner, detail::Lit<"!">>>,
        detail::Lit<"?">>>);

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
      : rule<create<Inner>(lit<"b">) | assign<&Wrap::inner>(ref<G::AN>)> {};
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
                           detail::Assign<&Wrap::inner, detail::Ref<G::AN>>>>>);

// Every alternative heads itself afterwards, wrapper or not.
static_assert(detail::mat::look<M::body<G::AN>>::heads);
static_assert(detail::mat::look<M::body<G::ANR>>::heads);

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
  struct LeafRule : rule<assign<&Leaf::name>(ref<ID>)> {};
  static constexpr auto Head =
      create<Leaf>(assign<&Leaf::name>(ref<ID>)) |
      create<Paren>(lit<"("> + assign<&Paren::inner>(ref<LeafRule>) + lit<")">);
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

static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::Many>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::Some>>, Call>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::SomeOr>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::Wrapped>>, Mid>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::AdoptedWrapped>>,
                 Mid>);
static_assert(std::same_as<
              cursiv::detail::rule_type_t<in_force<G, G::RootWrapped>>, Mid>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::AdoptMany>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::AdoptSome>>, Call>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::WroteMany>>, Base>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::Named>>, Leaf>);
static_assert(
    std::same_as<cursiv::detail::rule_type_t<in_force<G, G::Stated>>, Leafy>);
// Its head is still the class it creates.
static_assert(
    std::same_as<
        detail::Normalize<G>::body<G::RootWrapped>,
        detail::Seq<detail::Create<
                        Leaf, detail::Assign<&Leaf::name, detail::Ref<G::ID>>>,
                    std::remove_cvref_t<decltype(G::Either)>>>);

// A member that points at one class takes only nodes of that class.
struct Sum : cursiv::Extends<Base> {
  Base* left = nullptr;
  string_view op;
  Base* right = nullptr;
};
struct Pair : cursiv::Extends<Base> {
  Pair* left = nullptr;
  string_view op;
  Base* right = nullptr;
};
struct Minus : cursiv::Extends<Base> {
  string_view op;
  Call* operand = nullptr;
};
struct Stored : GrammarSpec {
  struct SumRule : infix<G::LeafRule, Sum, levels(left(lit<"+">))> {};
  struct PairRule : infix<G::LeafRule, Pair, levels(left(lit<"+">))> {};
  struct MinusRule : infix<G::LeafRule, Sum,
                           levels(prefix<Minus>(lit<"-">), left(lit<"+">))> {};
  struct TextRule : infix<G::ID, Sum, levels(left(lit<"+">))> {};
};
template <class E, class Held>
inline constexpr bool stores = detail::stores_ok<
    typename detail::in_hand<cursiv::TypeList<>, E, true>::type, Held>;

static_assert(stores<detail::Ref<G::LeafRule>, Leaf*>);
static_assert(stores<detail::Ref<G::LeafRule>, Base*>);
static_assert(!stores<detail::Ref<G::LeafRule>, Call*>);
static_assert(!stores<detail::Ref<G::Many>, Call*>);
static_assert(stores<detail::Create<Leafy, detail::Lit<"x">>, Leaf*>);
static_assert(!stores<detail::Create<Base, detail::Lit<"x">>, Leaf*>);
static_assert(!stores<detail::Choice<detail::Ref<G::LeafRule>,
                                     detail::Create<Call, detail::Lit<"x">>>,
                      Leaf*>);
static_assert(!stores<detail::Ref<G::ID>, Leaf*>);
static_assert(stores<detail::Ref<G::ID>, std::string_view>);
// A variant asks each node which alternative it is.
static_assert(stores<detail::Ref<G::Many>, std::variant<Leaf*, Call*>>);
// Without an operator, an infix rule hands back its primary's node.
static_assert(stores<detail::Ref<Stored::SumRule>, Base*>);
static_assert(!stores<detail::Ref<Stored::SumRule>, Sum*>);
static_assert(detail::mat::operands_ok<Stored::SumRule>);
static_assert(!detail::mat::operands_ok<Stored::PairRule>);
static_assert(!detail::mat::operands_ok<Stored::MinusRule>);
static_assert(!detail::mat::operands_ok<Stored::TextRule>);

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

static_assert(!every_alt_heads<eff<G, G::Plain>>);
static_assert(!every_alt_heads<eff<G, G::Mixed>>);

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

// What `Normalize` answers for a whole grammar: its entry, the rules it skips
// and its word boundary.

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

using B = detail::Normalize<Base>;
using W = detail::Normalize<Wider>;

// `ignored` may be a rule or a list; it comes out a list either way. A
// terminal needs no creation: it comes through as itself.
static_assert(std::same_as<B::ignored, TypeList<Base::WS>>);
static_assert(std::same_as<B::hidden, TypeList<Base::DOC>>);

// An override reaches the skipper: both lists carry the override's type, not
// the declared rule, and it still names the rule it stands for.
static_assert(overrides_rule<Wider, Base::WS>);
static_assert(overrides_rule<Wider, Base::DOC>);
static_assert(!std::same_as<W::ignored, B::ignored>);
static_assert(!std::same_as<W::hidden, B::hidden>);
static_assert(std::same_as<W::ignored, TypeList<W::rule<Base::WS>>>);
static_assert(std::same_as<W::hidden, TypeList<W::rule<Base::DOC>>>);
static_assert(std::same_as<W::rule<Base::WS>::declared, Base::WS>);
// ...and what nothing restates is the same rule in both.
static_assert(std::same_as<W::entry, B::entry>);

// `str` has no `operator==` -- it is a class NTTP, and equal keys
// are the same template argument. The class the key denotes says it.
static_assert(
    std::same_as<decltype(B::word_boundary), decltype(W::word_boundary)>);

// The entry holds its creation spelled, in the rule and in `body`.
static_assert(std::same_as<B::entry, B::rule<Base::Root>>);
static_assert(std::same_as<std::remove_cv_t<decltype(B::entry::body)>,
                           B::body<Base::Root>>);
static_assert(
    std::same_as<B::body<Base::Root>,
                 detail::Create<Node, detail::Assign<&Node::name,
                                                     detail::Ref<Base::ID>>>>);
// It is a new type that names the declared rule and keeps its kind.
static_assert(!std::same_as<B::entry, Base::Root>);
static_assert(std::same_as<B::entry::declared, Base::Root>);
static_assert(std::same_as<B::entry::kind, Base::Root::kind>);
// `rule` takes the rule in force as it takes the declared one.
static_assert(std::same_as<B::rule<B::entry>, B::entry>);

}  // namespace api

}  // namespace

int main() { return cursiv::test::report("GrammarUtils_test"); }
