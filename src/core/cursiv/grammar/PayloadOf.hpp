// What a grammar expression produces for the directive above it: a node, or
// the text a rule denotes. An expression trait, asked to name what a directive
// reads and which conversion it runs.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

#include "cursiv/grammar/ExprShape.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/RuleTraits.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "cursiv/utils/typelist.hpp"

namespace cursiv::detail {

// One source per alternative: a choice payload has several, and every one of
// them must be able to write the member. A node has no text, so no source.

// R is the value rule that matched the text, or void for a bare matcher.
template <class R>
struct text_payload {
  using rule = R;
};

struct matched_text {
  using type = TypeList<text_payload<void>>;
};

template <class E>
struct payload_of {
  using type = TypeList<>;
};
template <str S, bool CI, class Gd>
struct payload_of<Lit<S, CI, Gd>> : matched_text {};
template <std::uint64_t M, bool N, str S>
struct payload_of<CpSet<M, N, S>> : matched_text {};
template <>
struct payload_of<Byte> : matched_text {};
template <auto F>
struct payload_of<Scan<F>> : matched_text {};
template <>
struct payload_of<Indent> : matched_text {};
template <>
struct payload_of<Dedent> : matched_text {};
template <class T, class C>
struct payload_of<Implied<T, C>> : matched_text {};
template <class D>
struct payload_of<SuperT<D>> : super_escaped<SuperT<D>> {};
// A run up to a closer matches text, opener and closer included.
template <class O, class Cl>
struct payload_of<Through<O, Cl>> : matched_text {};
template <class Tag>
struct payload_of<Same<Tag>> : matched_text {};
// A node rule (an infix rule too: its climb builds nodes) hands over a node;
// a terminal or data rule hands over the text it matched, converted.
template <class R>
struct payload_of<Ref<R>> {
  using type = cond_t<is_node_rule<R> || is_infix_rule<R>, TypeList<>,
                      TypeList<text_payload<R>>>;
};
template <class... As>
struct payload_of<Choice<As...>> : tl_cat<typename payload_of<As>::type...> {};
// The conditions around the one element that reads leave it the value.
template <class... Es>
  requires(tl_size<readers_t<Es...>>::value == 1)
struct payload_of<Seq<Es...>> : payload_of<tl_at_t<0, readers_t<Es...>>> {};
// Doc text, a mark and a region give what they wrap.
template <class E>
  requires transparent<E>
struct payload_of<E> : payload_of<through_t<E>> {};

// What a text payload carries: the matched text, converted by the member's
// type, or the converter's result. The converter is the resolved rule's, as
// `rule_type` reads it.
template <class R>
struct converter_rule {
  static consteval auto pick() {
    if constexpr (HasConverter<typename R::slot>)
      return std::type_identity<typename R::slot>{};
    else if constexpr (is_overridden<R> && slot_empty<R>)
      return std::type_identity<
          typename converter_rule<inherited_of_t<R>>::type>{};
    else if constexpr (is_data_rule<R> && slot_empty<R> &&
                       !std::is_same_v<rule_type_t<R>, std::string_view> &&
                       !std::is_same_v<rule_type_t<R>, std::string>)
      return std::type_identity<pass_conv<rule_type_t<R>>>{};
    else
      return std::type_identity<void>{};
  }
  using type = typename decltype(pick())::type;
};
template <>
struct converter_rule<void> {
  using type = void;
};
template <class R>
using converter_rule_t = typename converter_rule<R>::type;

// The value a rule's text gives, and whether a conversion made it: only one
// makes a `std::string`, on the rule or below it.
template <class R>
struct text_value {
  using type = rule_type_t<R>;
  static constexpr bool converted =
      !std::is_void_v<converter_rule_t<R>> || std::is_same_v<type, std::string>;
};
template <>
struct text_value<void> {
  using type = std::string_view;
  static constexpr bool converted = false;
};

// What a write converts. A rule is erased only where it adds nothing: no
// converter, no annotation, not a data rule.
template <class Src>
struct erased_src {
  using type = Src;
};
// Already erased: it names no rule, so none of the questions can be asked.
template <>
struct erased_src<text_payload<void>> {
  using type = text_payload<void>;
};
template <class R>
struct erased_src<text_payload<R>> {
  static constexpr bool erasable =
      std::is_void_v<converter_rule_t<R>> && !is_data_rule<R> &&
      std::is_same_v<rule_type_t<R>, std::string_view>;
  using type = cond_t<erasable, text_payload<void>, text_payload<R>>;
};
template <class Src>
using erased_src_t = typename erased_src<Src>::type;

}  // namespace cursiv::detail
