// What a language's AST tables read of each published row, typed: the
// generated source picks from these by action number.
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <type_traits>

#include "cursiv/engine/grammar/Row.hpp"
#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstMemberAccess.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/utils/typelist.hpp"

namespace cursiv::engine {

struct RowMeta {
  // The class the row builds, closes or writes into, and a new node of it
  // where the row builds one.
  const AstTypeTag* type = nullptr;
  detail::NewNodeFn make = nullptr;
  // The member it writes, where it writes one.
  PropertyMetaData property{};
  detail::YieldFn yield = nullptr;
  detail::RefFn ref = nullptr;
};

template <class R>
consteval RowMeta row_meta() {
  RowMeta m;
  if constexpr (R::kind == WriteKind::convert) return m;
  m.type = &kAstTypeTag<typename R::type>;
  if constexpr (R::kind == WriteKind::create || R::kind == WriteKind::climb ||
                R::kind == WriteKind::nest)
    m.make = &detail::new_ast_node<typename R::type>;
  using F = typename R::field;
  if constexpr (!std::is_void_v<F>) {
    using Targets = typename detail::held_targets<typename F::held>::type;
    m.property = {F::name,
                  F::content,
                  F::storage,
                  &kAstTypeTag<typename F::owner>,
                  {TagsOf<Targets>::all, TagsOf<Targets>::count}};
    if constexpr (F::content == detail::FieldContent::node ||
                  F::content == detail::FieldContent::variant)
      m.yield = &detail::visit_member<F>;
    if constexpr (detail::is_ref_content(F::content))
      m.ref = &detail::ref_of<F>;
  }
  return m;
}

// A narrowing keeps the branch of its class in the declared union.
template <class Targets, class N>
inline constexpr ReferenceFilter kNarrow = []<class... Ts>(TypeList<Ts...>) {
  using Family =
      detail::tl_cat_t<TypeList<N>, typename detail::bases_of<N>::types>;
  return ReferenceFilter{{TagsOf<TypeList<N>>::all, 1},
                         detail::branch_index<Family, Ts...>};
}(Targets{});

template <class R>
consteval const ReferenceFilter* narrowing() {
  if constexpr (std::is_void_v<typename R::narrow>)
    return nullptr;
  else
    return &kNarrow<
        typename detail::held_targets<typename R::field::held>::type,
        typename R::narrow>;
}

template <class Rows>
struct RowMetaOf;
template <class... Rs>
struct RowMetaOf<TypeList<Rs...>> {
  // One more than the rows: no array holds nothing.
  static constexpr RowMeta all[sizeof...(Rs) + 1] = {row_meta<Rs>()...};
  static constexpr const ReferenceFilter* filters[] = {narrowing<Rs>()...,
                                                       nullptr};
  static constexpr auto narrowOf = []() -> const ReferenceFilter* const* {
    for (bool plain : {true, std::is_void_v<typename Rs::narrow>...})
      if (!plain) return filters;
    return nullptr;
  }();
};

}  // namespace cursiv::engine
