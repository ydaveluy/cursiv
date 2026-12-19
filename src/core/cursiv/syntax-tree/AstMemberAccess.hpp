#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/VariantNodeAlt.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/typelist.hpp"

namespace cursiv::detail {

// The generated dispatch proves the owner. A nest reads only the first
// element of its property, while reflection visits the whole list.
template <class F>
void visit_member(
    const AstNode& node,
    cursiv::FunctionRef<void(std::string_view, std::uint32_t, AstNode&)> yield,
    std::size_t limit) {
  const auto& member =
      detail::ast_cast_unchecked<const typename F::owner>(&node)->*F::ptr;
  const auto one = [&](const auto& value, std::uint32_t at) {
    const auto child = [&](const auto& v) {
      if constexpr (ast_pointer_alt<std::remove_cvref_t<decltype(v)>>)
        if (v != nullptr) yield(F::name, at, *v);
    };
    if constexpr (F::content == FieldContent::variant)
      std::visit(child, value);
    else
      child(value);
  };
  if constexpr (F::storage == FieldStorage::vector) {
    std::uint32_t at = 0;
    for (const auto& value :
         std::span(member).first(std::min(limit, member.size())))
      one(value, at++);
  } else if constexpr (F::storage == FieldStorage::optional) {
    if (member) one(*member, AstReflection::kNoIndex);
  } else {
    one(member, AstReflection::kNoIndex);
  }
}

// The AST classes a member points at.
template <class X>
struct held_targets {
  using type = TypeList<>;
};
template <class... Ts>
struct held_targets<cursiv::reference<Ts...>> {
  using type = TypeList<Ts...>;
};
template <class... Ts>
struct held_targets<cursiv::multi_reference<Ts...>> {
  using type = TypeList<Ts...>;
};
template <class X>
  requires(std::is_pointer_v<X> && std::is_class_v<std::remove_pointer_t<X>>)
struct held_targets<X> {
  using type = TypeList<std::remove_pointer_t<X>>;
};
template <class... As>
struct held_targets<std::variant<As...>>
    : tl_cat<typename held_targets<As>::type...> {};

// The reference behind a handle: `index` selects the element of a list.
template <class F>
const RefAccess& ref_of(const AstNode& owner, std::uint32_t index) noexcept {
  const auto& member =
      ast_cast_unchecked<const typename F::owner>(&owner)->*F::ptr;
  if constexpr (F::storage == FieldStorage::vector)
    return RefAccess::of(member[index]);
  else if constexpr (F::storage == FieldStorage::optional)
    return RefAccess::of(*member);
  else
    return RefAccess::of(member);
}

}  // namespace cursiv::detail
