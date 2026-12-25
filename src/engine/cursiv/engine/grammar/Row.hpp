// The published row: an action is a type (what it does, to which class,
// through which member, reading what), and its id is its position in the list
// a grammar publishes.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include "cursiv/engine/grammar/LowerDesc.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/GrammarUtils.hpp"
#include "cursiv/grammar/PayloadOf.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstMemberAccess.hpp"
#include "cursiv/syntax-tree/MemberTraits.hpp"
#include "cursiv/syntax-tree/VariantNodeAlt.hpp"
#include "cursiv/utils/TypeName.hpp"
#include "cursiv/utils/typelist.hpp"

namespace cursiv::engine {

// `N` is the candidates a reference narrows to and `Src` what the write reads:
// two directives that differ in either are two actions.
template <WriteKind K, class T, class M = void, class N = void,
          class Src = void>
struct Row {
  static constexpr WriteKind kind = K;
  using type = T;
  using field = M;
  using narrow = N;
  using source = Src;
  static constexpr bool node = [] {
    if constexpr (std::is_void_v<M> || K == WriteKind::flag)
      return false;
    else
      return M::content == detail::FieldContent::node ||
             (std::is_void_v<Src> &&
              !std::is_same_v<
                  typename detail::variant_node_alt<typename M::held>::type,
                  TypeList<>>);
  }();
};

// A static member's `decltype` carries its `const`, which no pointer-to-member
// trait matches.
template <auto P, class Src = void>
using owned_row = Row<
    WriteKind::assign,
    typename detail::member_traits<std::remove_cv_t<decltype(P)>>::class_type,
    detail::field_tag<P>, void, Src>;

// The payload a write converts, already erased: a rule indistinguishable
// from a bare matcher is the same action, `void` where nothing converts.
template <class St, class R>
struct src_rule {
  using type =
      detail::erased_src_t<detail::text_payload<typename St::template rule<R>>>;
};
template <class St>
struct src_rule<St, void> {
  using type = detail::text_payload<void>;
};
// The source of a write that some text leaves without a value.
struct no_value {};
template <class St, class R>
inline constexpr bool converts_text =
    !std::is_void_v<detail::converter_rule_t<typename St::template rule<R>>>;
template <class St>
inline constexpr bool converts_text<St, void> = false;
// The source of operand `E`: a text, `void` for a node it gives on every path,
// or `Other`.
template <class St, class E, class Other, class Texts>
struct payload_src {
  using type = detail::cond_t<detail::mat::look<E>::heads, void, Other>;
};
template <class St, class E, class Other, class R>
struct payload_src<St, E, Other, TypeList<detail::text_payload<R>>>
    : src_rule<St, R> {};
// Only an operator keeps several sources: no record tells which one was read.
template <class St, class E, class Other, class... Rs>
  requires(sizeof...(Rs) > 1)
struct payload_src<St, E, Other, TypeList<detail::text_payload<Rs>...>> {
  using type = detail::cond_t<(converts_text<St, Rs> || ...), no_value,
                              detail::text_payload<void>>;
};
template <class St, class E, class Other = no_value>
using payload_src_t =
    typename payload_src<St, E, Other,
                         typename detail::payload_of<E>::type>::type;
// An operator has a text of its own, even an empty one.
template <class St, class Op>
using infix_src_t = payload_src_t<St, Op, detail::text_payload<void>>;

template <class St, auto S, WriteKind K, class E>
using spec_row_t =
    Row<K, detail::spec_class_t<S>, detail::field_tag<detail::spec_ptr<S>>,
        detail::spec_narrow_t<S>, payload_src_t<St, E>>;

template <class St, class D>
struct directive_row;
template <class St, class T, class E>
struct directive_row<St, detail::Create<T, E>> {
  using type = Row<WriteKind::create, T>;
};
template <class St, class T, auto P, class E>
struct directive_row<St, detail::Nest<T, P, E>> {
  using type = Row<WriteKind::nest, T, detail::field_tag<P>>;
};
template <class St, auto Sp, class E>
struct directive_row<St, detail::Assign<Sp, E>> {
  using type = spec_row_t<St, Sp, WriteKind::assign, E>;
};
template <class St, auto Sp, class E>
struct directive_row<St, detail::Append<Sp, E>> {
  using type = spec_row_t<St, Sp, WriteKind::append, E>;
};
template <class St, auto P, class E>
struct directive_row<St, detail::Flag<P, E>> {
  using type = Row<WriteKind::flag,
                   typename detail::member_traits<decltype(P)>::class_type,
                   detail::field_tag<P>>;
};

template <class Targets>
inline constexpr auto kTargets = []<class... Ts>(TypeList<Ts...>) {
  return std::array<const AstTypeTag*, sizeof...(Ts)>{&kAstTypeTag<Ts>...};
}(Targets{});

// A data member pointer holds the member's offset in its class.
template <auto P>
std::ptrdiff_t member_offset() {
  static_assert(sizeof P == sizeof(std::ptrdiff_t),
                "this ABI's data member pointer is not an offset");
  return std::bit_cast<std::ptrdiff_t>(P);
}

template <auto P>
inline constexpr MemberDesc kMember = [] {
  using F = detail::field_tag<P>;
  using Targets = typename detail::held_targets<typename F::held>::type;
  return MemberDesc{{F::name, F::content, F::storage,
                     &kAstTypeTag<typename F::owner>, kTargets<Targets>},
                    &member_offset<P>};
}();

// What the converter of `Rule` gives: nothing where the rule has none, text,
// a value of another type, or the value of what the rule reads.
template <class Rule>
consteval Converts converts() {
  using Cv = detail::converter_rule_t<Rule>;
  if constexpr (std::is_void_v<Cv> ||
                (std::is_base_of_v<detail::BuiltInConverter, Cv> &&
                 (std::is_same_v<Cv, default_converter<std::string_view>> ||
                  std::is_same_v<Cv, default_converter<std::string>>))) {
    return Converts::nothing;
  } else if constexpr (detail::is_pass_conv<Cv>) {
    return Converts::pass;
  } else {
    using V = detail::rule_type_t<Rule>;
    return std::is_same_v<V, std::string_view> || std::is_same_v<V, std::string>
               ? Converts::text
               : Converts::value;
  }
}

// Whether converter `Cv` is the built-in one of an enum, which reads an
// enumerator's name.
template <class Cv>
consteval bool names_enumerator() {
  if constexpr (std::is_base_of_v<detail::BuiltInConverter, Cv>)
    return std::is_enum_v<
        typename decltype(Cv::convert(std::string_view{}).value)::value_type>;
  else
    return false;
}

// A row as data: what the generator reads of it.
template <class R>
consteval RowDesc make_row() {
  RowDesc d;
  d.kind = R::kind;
  if constexpr (R::kind != WriteKind::convert) {
    d.name = detail::type_name<typename R::type>();
    d.type = &kAstTypeTag<typename R::type>;
  } else {
    // The rule an `as<X>(e)` stands for has no name of its own.
    if constexpr (!detail::is_anonymous_rule<typename R::type> ||
                  detail::slot_empty<typename R::type>)
      d.name = detail::type_name<typename R::type>();
    d.terminal = cursiv::kIsTerminalRule<typename R::type>;
    d.dataRule = detail::is_data_rule<typename R::type>;
    d.converts = converts<typename R::source>();
  }
  using F = typename R::field;
  if constexpr (!std::is_void_v<F>) {
    d.member = &kMember<F::ptr>;
    d.node = R::node;
    d.noValue = R::kind != WriteKind::flag &&
                (R::node != std::is_void_v<typename R::source> ||
                 std::is_same_v<typename R::source, no_value>);
  }
  return d;
}
template <class R>
inline constexpr RowDesc kRow = make_row<R>();

}  // namespace cursiv::engine
