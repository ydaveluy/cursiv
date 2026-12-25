#pragma once

// Reductions ranked by the choice that holds them, and words a state reserves
// or not, each behind its own opening keyword.

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace tpasses {
struct Words : cursiv::GrammarSpec {
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
};
}  // namespace tpasses

// Two reductions of one text, ranked by the choice that holds them where the
// cell's terminal may follow both: `x c` is T1's, which writes A first, and
// `y c z` is T2's, which writes B first -- however wide either rule grows.
namespace trank {

namespace ast {
struct Child : cursiv::Extends<cursiv::AstNode> {};
struct AChild : cursiv::Extends<Child> {
  string_view t;
};
struct BChild : cursiv::Extends<Child> {
  string_view t;
};
struct Doc : cursiv::Extends<cursiv::AstNode> {
  Child* child = nullptr;
};
}  // namespace ast

struct Words : tpasses::Words {
  struct C : terminal<lit<"c">> {};
};

// One set of rules per grammar below: a rule two of them shared would merge
// their cells.
template <int>
struct Base : Words {
  struct A : rule<create<ast::AChild>(assign<&ast::AChild::t>(ref<C>))> {};
  struct B : rule<create<ast::BChild>(assign<&ast::BChild::t>(ref<C>))> {};
  struct T2
      : rule<create<ast::Doc>((assign<&ast::Doc::child>(ref<B>) + lit<"z">) |
                              (assign<&ast::Doc::child>(ref<A>) + lit<"z">))> {
  };
};

namespace plain {
struct G : Base<0> {
  struct T1 : rule<create<ast::Doc>(assign<&ast::Doc::child>(ref<A>) |
                                    assign<&ast::Doc::child>(ref<B>))> {};
  struct S : rule<(lit<"x"> + ref<T1>) | (lit<"y"> + ref<T2>)> {};
};
}  // namespace plain

// An alternative of T1 that reads neither widens its closure past T2's.
namespace grown {
struct G : Base<1> {
  struct D : rule<lit<"d">> {};
  struct T1 : rule<create<ast::Doc>(assign<&ast::Doc::child>(ref<A>) |
                                    assign<&ast::Doc::child>(ref<B>) |
                                    (ref<D> + lit<"e">))> {};
  struct S : rule<(lit<"x"> + ref<T1>) | (lit<"y"> + ref<T2>)> {};
};
}  // namespace grown

}  // namespace trank

// The state a cell stands in says which choice orders it: after `y c` only T2
// is open, so `y c w` is T2's, which writes B first, though T1 alone also ends
// on `w`.
namespace tcontext {

struct G : trank::Words {
  struct A : rule<create<trank::ast::AChild>(
                 assign<&trank::ast::AChild::t>(ref<C>))> {};
  struct B : rule<create<trank::ast::BChild>(
                 assign<&trank::ast::BChild::t>(ref<C>))> {};
  struct T1
      : rule<create<trank::ast::Doc>(assign<&trank::ast::Doc::child>(ref<A>) |
                                     assign<&trank::ast::Doc::child>(ref<B>))> {
  };
  struct T2
      : rule<create<trank::ast::Doc>((ref<C> + lit<"q">) |
                                     assign<&trank::ast::Doc::child>(ref<B>) |
                                     assign<&trank::ast::Doc::child>(ref<A>))> {
  };
  struct S : rule<(lit<"x"> + ref<T1> + lit<"w">) |
                  (lit<"y"> + ref<T2> + lit<"w">)> {};
};

}  // namespace tcontext

// A word that is a keyword in one alternative and a name in another, at one
// state, decided by what follows.
namespace tsoft {

namespace ast {
struct Doc : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> names;
};
}  // namespace ast

struct Words : tpasses::Words {
  struct NUM : terminal<some(d)> {};
};

// The same word as a named terminal on one side and an anonymous spelling
// on the other: two terminals, one spelling.
namespace named {
struct G : Words {
  struct TYPE : terminal<kw<"type">> {};
  static constexpr auto Name = append<&ast::Doc::names>(ref<ID> | ref<TYPE>);
  struct Root
      : rule<create<ast::Doc>(some((kw<"type"> + Name + lit<"="> + Name) |
                                       (Name + lit<"="> + ref<NUM>),
                                   lit<";">))> {};
};
}  // namespace named

// The keyword spelled once, anonymous, on both sides. Behind a brace, the
// keyword against the plain identifier, no name rule admitting it: the state
// reads both, and the reserve gives the keyword the spelling.
namespace spelled {
struct G : Words {
  static constexpr auto Name = append<&ast::Doc::names>(ref<ID> | kw<"type">);
  static constexpr auto Prop =
      (kw<"get"> + append<&ast::Doc::names>(ref<ID>) + lit<"{"> + lit<"}">) |
      (append<&ast::Doc::names>(ref<ID>) + lit<":"> + ref<NUM>);
  struct Root
      : rule<create<ast::Doc>(some((kw<"type"> + Name + lit<"="> + Name) |
                                       (Name + lit<"="> + ref<NUM>),
                                   lit<";">) |
                              (lit<"{"> + some(Prop, lit<",">) + lit<"}">))> {};
};
}  // namespace spelled

}  // namespace tsoft

namespace tpasses {
struct G : Words {
  struct Case : rule<(kw<"plain"> + ref<trank::plain::G::S>) |
                     (kw<"grown"> + ref<trank::grown::G::S>) |
                     (kw<"context"> + ref<tcontext::G::S>) |
                     (kw<"soft"> + ref<tsoft::spelled::G::Root>) |
                     (kw<"named"> + ref<tsoft::named::G::Root>)> {};
};
}  // namespace tpasses
