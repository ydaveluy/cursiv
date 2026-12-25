#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/MemberTraits.hpp"
#include "cursiv/utils/Append.hpp"
#include "cursiv/utils/macros.hpp"

// What an AST member is: the field columns of `AstMetaData`. Read by
// services; nothing here needs a grammar.

namespace cursiv::detail {

// The three storage forms a handle factory distinguishes; `RefHandle::index`
// exists for the vector one.
enum class FieldStorage : std::uint8_t { direct, optional, vector };

// What the storage holds.
enum class FieldContent : std::uint8_t {
  value,
  node,
  reference,
  multi_reference,
  variant
};

// Call this rather than comparing kinds, so a new reference kind is not
// missed.
constexpr bool is_ref_content(FieldContent n) {
  return n == FieldContent::reference || n == FieldContent::multi_reference;
}

template <class M>
inline constexpr bool is_reference_v = false;
template <class... Ts>
inline constexpr bool is_reference_v<cursiv::reference<Ts...>> = true;
template <class M>
inline constexpr bool is_multi_reference_v = false;
template <class... Ts>
inline constexpr bool is_multi_reference_v<cursiv::multi_reference<Ts...>> =
    true;
template <class M>
inline constexpr bool is_variant_v = false;
template <class... Ts>
inline constexpr bool is_variant_v<std::variant<Ts...>> = true;

// What a member's storage holds: `type` under one optional or list, `bare`
// under all of them. A string is not a list here: it has a `value_type` too,
// and belongs to the value vocabulary.
template <class M>
struct strip_storage {
  using type = M;
  using bare = M;
  static constexpr FieldStorage storage = FieldStorage::direct;
};
template <class X>
struct strip_storage<std::optional<X>> {
  using type = X;
  using bare = typename strip_storage<X>::bare;
  static constexpr FieldStorage storage = FieldStorage::optional;
};
template <class X, class A>
struct strip_storage<std::vector<X, A>> {
  static_assert(!std::is_base_of_v<AstNode, X>,
                "an AST list member holds nodes by pointer: write "
                "`vector<Person*>`, not `vector<Person>`. A node is built in "
                "the tree and is never copied into a list");
  using type = X;
  using bare = typename strip_storage<X>::bare;
  static constexpr FieldStorage storage = FieldStorage::vector;
};

template <class X>
inline constexpr FieldContent content_of =
    is_reference_v<X>         ? FieldContent::reference
    : is_multi_reference_v<X> ? FieldContent::multi_reference
    : is_variant_v<X>         ? FieldContent::variant
    : (std::is_pointer_v<X> && std::is_class_v<std::remove_pointer_t<X>>)
        ? FieldContent::node
        : FieldContent::value;

// One distinct field of the grammar, identified by the member pointer, so two
// rules naming one member share an entry and nothing templated on this tag
// mangles wider than `&Type::field`.
template <auto P>
struct field_tag {
  static constexpr auto ptr = P;
  using owner = typename member_traits<decltype(P)>::class_type;
  using member = typename member_traits<decltype(P)>::type;
  // `vector<X>` and `optional<X>` both hold an `X`.
  using held = typename strip_storage<member>::type;
  static constexpr FieldStorage storage = strip_storage<member>::storage;
  static constexpr FieldContent content = content_of<held>;
  static constexpr std::string_view name = member_identifier<P>();
};

// A list's or an optional's new element, built in place: it needs neither an
// empty state nor an assignment. Inline, a text stays in registers.
template <class M, class... Args>
CURSIV_ALWAYS_INLINE inline void add_held(M& member, Args&&... args) {
  if constexpr (strip_storage<M>::storage == FieldStorage::vector)
    append(member, std::forward<Args>(args)...);
  else
    member.emplace(std::forward<Args>(args)...);
}

// Puts a finished value into a member. A value of the member's own type
// replaces it whole, an optional's value built in place. Anything else makes
// what the member holds, the alternative `A` of a variant.
template <class A, class M, class V>
CURSIV_ALWAYS_INLINE inline void place(M& member, V&& value) {
  using Held = typename strip_storage<M>::type;
  using T = std::remove_cvref_t<V>;
  if constexpr (std::is_same_v<T, M> &&
                strip_storage<M>::storage == FieldStorage::optional) {
    member.reset();
    if (value) add_held(member, *std::forward<V>(value));
  } else if constexpr (std::is_same_v<T, M>) {
    member = std::forward<V>(value);
  } else if constexpr (strip_storage<M>::storage != FieldStorage::direct) {
    if constexpr (is_variant_v<Held> && !std::is_same_v<T, Held>)
      add_held(member, std::in_place_type<A>, std::forward<V>(value));
    else
      add_held(member, std::forward<V>(value));
  } else if constexpr (is_variant_v<M>) {
    member.template emplace<A>(std::forward<V>(value));
  } else if constexpr (std::is_assignable_v<M&, V>) {
    member = std::forward<V>(value);
  } else {
    member = M(std::forward<V>(value));
  }
}

}  // namespace cursiv::detail
