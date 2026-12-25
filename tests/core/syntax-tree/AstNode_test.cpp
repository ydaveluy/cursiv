#include "cursiv/syntax-tree/AstNode.hpp"

#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

#include "core/syntax-tree/CstNodeGrammars.hpp"
#include "cstlex/generated/LexG/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ParseResultBuilder.hpp"
#include "support/World.hpp"

namespace ast_node {

namespace {

struct N : cursiv::Extends<cursiv::AstNode> {  // the vocabulary is inherited:
                                               // bare names
  string_view name;
  vector<N*> children;
  optional<int32> level;
  variant<int64, string_view> tag;
  reference<N> target;
};
static_assert(std::is_base_of_v<cursiv::AstNode, N>);
// Checked on 64-bit targets only, where a pointer is eight bytes: the size
// catches a field added.
static_assert(sizeof(void*) != 8 || sizeof(cursiv::detail::RefHandle) == 16);
static_assert(!cursiv::hasError(cursiv::RefState::Resolved) &&
              cursiv::hasError(cursiv::RefState::ErrorNotFound));

// A diagnostic positions by range alone: its reader holds the tree.
static_assert(std::is_same_v<decltype(cursiv::ParseDiagnostic::begin),
                             cursiv::TextOffset>);
static_assert(cursiv::ParseDiagnostic{}.begin == 0 &&
              cursiv::ParseDiagnostic{}.end == 0);
static_assert(cursiv::ParseDiagnostic{}.element == cursiv::kNoElement);

const cursiv::Parser& engine() {
  return support::parser_of<&tcstn::generated::LexG::createParser>();
}

void cst_node_view_and_bind_round_trip() {
  const cursiv::ParseResult parsed = engine().parse("abc", cursiv::kNoCancel);
  CHECK(parsed.accepted);
  const cursiv::Cst& cst = parsed.cst();
  const cursiv::CstNodeView v{&cst, cst.entryRoot()};
  CHECK(static_cast<bool>(v));
  CHECK(v.text() == "abc");
  CHECK(v.begin() == 0 && v.end() == 3);
  CHECK(!cursiv::CstNodeView{});

  // bind round-trip: the name is a view the writer hands over, and the
  // position is the span of the record it was read from.
  cursiv::reference<N> r;
  cursiv::detail::RefAccess::bind(r, {v.begin(), v.end()}, "a.b");
  const auto span = cursiv::detail::RefAccess::of(r).span;
  CHECK(r.refText == "a.b" && span.begin == 0 && span.end == 3 &&
        r.resolve() == cursiv::RefState::Unresolved);
  const cursiv::reference<N> fresh;
  CHECK(cursiv::detail::RefAccess::of(fresh).span.end == 0);
}

// A single reference owns nothing: it is trivially destructible.
static_assert(std::is_trivially_destructible_v<cursiv::reference<N>>);
static_assert(std::is_default_constructible_v<cursiv::reference<N>>);
static_assert(std::is_default_constructible_v<cursiv::multi_reference<N>>);

template <class R>
concept RefProjections = std::is_invocable_v<decltype(&R::refText), const R&> &&
                         std::is_invocable_v<decltype(&R::resolve), const R&>;
static_assert(RefProjections<cursiv::reference<N>>);
static_assert(RefProjections<cursiv::multi_reference<N>>);

// multi_reference reads like a reference. The builder does not fill `items`
// -- resolution is the linker's -- so this checks what a consumer sees once
// the overload set is filled.
void multi_reference_reads() {
  cursiv::multi_reference<N> m;
  CHECK(m.empty() && m.size() == 0);
  CHECK(m.get(0) == nullptr);  // unresolved and out of range
  N a, b;
  const cursiv::detail::MultiRefItem targets[2] = {{&a, 0}, {&b, 0}};
  cursiv::detail::RefAccess::of(m).items() =
      cursiv::detail::MultiRefItems{targets[0], targets[1]};
  // A detached reference has no resolver or published result. Its manually
  // filled items become readable only once its state publishes that result.
  CHECK(m.size() == 0 && m.empty());
  CHECK(m.get(0) == nullptr);  // still unresolved -> nothing
  cursiv::detail::RefAccess::of(m).state = cursiv::RefState::Resolved;
  CHECK(m.size() == 2 && !m.empty());
  CHECK(m.get(0) == &a && m.get(1) == &b);
  CHECK(m.get(2) == nullptr);  // out of range -> null, never UB
  // One candidate class: `get(i)` needs no template argument, and the typed
  // form answers the same thing.
  CHECK(m.get<N>(0) == &a);
}

// The rank `get<T>()` compares is the one the linker writes: the first
// candidate T matches. A pack that names one class twice is the case where
// first and last differ, and the last is a rank no linker ever writes.
void the_branch_of_a_candidate_is_its_first_rank() {
  cursiv::reference<N, N> r;
  N a;
  cursiv::detail::RefAccess::of(r).node() = &a;
  cursiv::detail::RefAccess::of(r).which = 0;
  cursiv::detail::RefAccess::of(r).state = cursiv::RefState::Resolved;
  CHECK(r.get<N>() == &a);
}

void reference_defaults() {
  N n;
  CHECK(n.target.resolve() == cursiv::RefState::Unresolved);
  CHECK(n.target.get<N>() == nullptr);  // unresolved -> null, never UB
  CHECK(n.target.get() == nullptr);     // no template argument needed
  CHECK(n.parent == nullptr &&
        n.cstNodeId == cursiv::kNoNode);  // built by hand
  CHECK(n.target.refText.empty());
}

struct D : cursiv::Extends<cursiv::AstNode> {
  int payload = 0;
};

void arena_lifetimes() {
  cursiv::ParseResult result;
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  D* d = builder.createNode<D>(0);
  d->payload = 7;
  CHECK(d->parent == nullptr && d->type == &cursiv::kAstTypeTag<D>);

  struct alignas(64) Aligned : cursiv::Extends<cursiv::AstNode> {};
  struct Large : cursiv::Extends<cursiv::AstNode> {
    char text[32 * 1024];
  };
  const std::string_view parts[] = {"abc"};
  const auto text = builder.keepText(parts);
  auto* aligned = builder.createNode<Aligned>(1);
  CHECK(reinterpret_cast<std::uintptr_t>(aligned) % alignof(Aligned) == 0);
  auto* large = builder.createNode<Large>(2);
  large->text[sizeof(large->text) - 1] = 'z';
  (void)builder.createNode<D>(3);
  CHECK(large->text[sizeof(large->text) - 1] == 'z');
  CHECK(text == "abc" && d->payload == 7);
}

// Room asked for late, and for less than is made, loses no node.
void a_smaller_reserve_keeps_the_nodes() {
  cursiv::ParseResult result;
  const cursiv::detail::AstMetaData meta{};
  {
    cursiv::ParseResultBuilder builder(result, meta);
    builder.reserve(8);
    for (cursiv::NodeId id = 0; id < 40; ++id) (void)builder.createNode<D>(id);
    builder.reserve(10);
    for (cursiv::NodeId id = 40; id < 80; ++id) (void)builder.createNode<D>(id);
  }
  CHECK(result.nodes().size() == 80);
  CHECK(result.nodes().begin()[79]->cstNodeId == 79);
}

struct A2 : cursiv::Extends<cursiv::AstNode> {};
struct B2 : cursiv::Extends<cursiv::AstNode> {};
struct C2 : cursiv::Extends<A2> {};
struct D2 : cursiv::Extends<C2> {};

struct Shared : cursiv::VirtualExtends<cursiv::AstNode> {};
struct Left : cursiv::VirtualExtends<Shared> {};
struct Right : cursiv::VirtualExtends<Shared> {};
struct Both : cursiv::Extends<Left, Right> {};
struct Below : cursiv::Extends<Both> {};

// Two branches with a common base: every class of the closure is found,
// wherever it stands, and no other.
void the_closure_joins_several_bases() {
  const cursiv::AstTypeTag& below = cursiv::kAstTypeTag<Below>;
  for (const cursiv::AstTypeTag* base :
       {&cursiv::kAstTypeTag<Both>, &cursiv::kAstTypeTag<Left>,
        &cursiv::kAstTypeTag<Right>, &cursiv::kAstTypeTag<Shared>,
        &cursiv::kAstTypeTag<cursiv::AstNode>}) {
    CHECK(below.derivesFrom(base));
    CHECK(!base->derivesFrom(&below));
  }
  CHECK(!below.derivesFrom(&cursiv::kAstTypeTag<C2>));
  CHECK(!cursiv::kAstTypeTag<Left>.derivesFrom(&cursiv::kAstTypeTag<Right>));
}

// The closure is transitive and names every base once.
void the_closure_is_transitive() {
  const cursiv::AstTypeTag& d = cursiv::kAstTypeTag<D2>;
  CHECK(d.derivesFrom(&cursiv::kAstTypeTag<C2>));
  CHECK(d.derivesFrom(&cursiv::kAstTypeTag<A2>));
  CHECK(d.derivesFrom(&cursiv::kAstTypeTag<cursiv::AstNode>));
  CHECK(!d.derivesFrom(&cursiv::kAstTypeTag<B2>));
  CHECK(d.baseCount == 3);
  for (std::uint32_t i = 0; i < d.baseCount; ++i)
    for (std::uint32_t j = i + 1; j < d.baseCount; ++j)
      CHECK(d.bases[i] != d.bases[j]);
}

// `ast_cast` accepts the class and its subtypes, refuses the rest, and never
// dereferences what it refuses.
void ast_cast_accepts_the_family_and_refuses_the_rest() {
  D2 d;
  d.type = &cursiv::kAstTypeTag<D2>;
  CHECK(cursiv::ast_cast<A2>(&d) == &d);
  CHECK(cursiv::ast_cast<C2>(&d) == &d);
  CHECK(cursiv::ast_cast<D2>(&d) == &d);
  CHECK(cursiv::ast_cast<const A2>(&d) == &d);
  CHECK(cursiv::ast_cast<B2>(&d) == nullptr);  // the other family

  A2 a;
  a.type = &cursiv::kAstTypeTag<A2>;
  CHECK(cursiv::ast_cast<D2>(&a) == nullptr);  // a base is not its subtype
  CHECK(cursiv::ast_cast<A2>(static_cast<cursiv::AstNode*>(nullptr)) ==
        nullptr);
  cursiv::AstNode untagged;
  CHECK(cursiv::ast_cast<A2>(&untagged) == nullptr);  // no tag, no family
}

// A reference with two candidate classes: `get<T>()` answers null on the
// branch the linker did not write, never a mis-cast pointer.
void a_two_candidate_reference_answers_by_branch() {
  cursiv::reference<A2, B2> r;
  A2 a;
  a.type = &cursiv::kAstTypeTag<A2>;
  cursiv::detail::RefAccess::of(r).node() = &a;
  cursiv::detail::RefAccess::of(r).which =
      0;  // the linker decided: the A2 branch
  cursiv::detail::RefAccess::of(r).state = cursiv::RefState::Resolved;
  CHECK(r.get<A2>() == &a);
  CHECK(r.get<B2>() == nullptr);
  B2 b;
  b.type = &cursiv::kAstTypeTag<B2>;
  cursiv::detail::RefAccess::of(r).node() = &b;
  cursiv::detail::RefAccess::of(r).which = 1;
  CHECK(r.get<B2>() == &b);
  CHECK(r.get<A2>() == nullptr);
}

// No node is copied, whatever class it is built on.
static_assert(!std::is_copy_constructible_v<D> &&
              !std::is_copy_assignable_v<D> &&
              !std::is_copy_constructible_v<C2> &&
              !std::is_copy_assignable_v<C2>);

}  // namespace

void run() {
  cst_node_view_and_bind_round_trip();
  multi_reference_reads();
  the_branch_of_a_candidate_is_its_first_rank();
  reference_defaults();
  arena_lifetimes();
  a_smaller_reserve_keeps_the_nodes();
  the_closure_is_transitive();
  the_closure_joins_several_bases();
  ast_cast_accepts_the_family_and_refuses_the_rest();
  a_two_candidate_reference_answers_by_branch();
}

}  // namespace ast_node

namespace node_on_its_own {

// A node with another base, made on its own, keeps its members and is freed
// through its `AstNode`.
struct Plain {
  int before = 7;
};
struct Later : cursiv::Extends<Plain, cursiv::AstNode> {
  int after = 3;
};

void run() {
  const cursiv::AstNodePtr node = cursiv::detail::new_ast_node<Later>();
  CHECK(node->type == &cursiv::kAstTypeTag<Later>);
  CHECK(node->parent == nullptr && node->cstNodeId == cursiv::kNoNode);
  const auto* const later = static_cast<const Later*>(node.get());
  CHECK(later->before == 7 && later->after == 3);
}

}  // namespace node_on_its_own

int main() {
  cursiv::test::countExpectations();
  ast_node::run();
  node_on_its_own::run();
  return cursiv::test::report("AstNode_test");
}
