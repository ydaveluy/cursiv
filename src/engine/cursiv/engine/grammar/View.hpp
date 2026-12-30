// A grammar as the generator reads it: its image, with the row each
// directive writes and the stage each rule is read through, as constant
// descriptors.
#pragma once

#include <array>
#include <span>
#include <type_traits>
#include <utility>

#include "cursiv/engine/grammar/Distribute.hpp"
#include "cursiv/engine/grammar/Facts.hpp"
#include "cursiv/engine/grammar/ImageOf.hpp"
#include "cursiv/engine/grammar/Row.hpp"
#include "cursiv/engine/grammar/RowDesc.hpp"

namespace cursiv::engine::gen {

template <class Rows>
inline constexpr std::array<const RowDesc*, 0> kRows{};
template <class... Rs>
inline constexpr std::array<const RowDesc*, sizeof...(Rs)>
    kRows<TypeList<Rs...>>{&kRow<Rs>...};

template <class G>
struct View {
  using grammar = G;
  using stage = typename Facts<G>::stage;
  static constexpr std::span<const RowDesc* const> rows =
      kRows<typename Facts<G>::rows>;
};

template <class V, class Op, class RR>
inline constexpr ImageOpDesc kOp = {
    &kNode<V, Op>,
    &kRow<owned_row<RR::op_pointer, infix_src_t<typename V::stage, Op>>>};

template <class V, class RR, class Ops>
struct OpsOf;
template <class V, class RR, class... Ops>
struct OpsOf<V, RR, TypeList<Ops...>> {
  static constexpr ImageOpDesc kAll[] = {kOp<V, Ops, RR>...};
};

// A level's operators write the operator member of the node it builds: its
// own for a prefix or postfix level, the rule's for a binary one.
template <class V, class RR, class L>
consteval ImageStageLevelDesc stage_level() {
  using Alts = typename alts_list<typename L::op_expr>::type;
  ImageStageLevelDesc d;
  d.group = L::kGroup;
  using Owner = std::conditional_t<detail::is_unary_level<L>, L, RR>;
  d.ops = OpsOf<V, Owner, Alts>::kAll;
  if constexpr (detail::is_unary_level<L>) {
    d.climbRow = &kRow<Row<WriteKind::climb, typename L::node_type>>;
    d.operandRow = &kRow<owned_row<L::operand_pointer>>;
  }
  return d;
}

template <class V, class RR, class Lvls, class Is>
struct StageLevelsOf;
template <class V, class RR, class Lvls, std::size_t... Is>
struct StageLevelsOf<V, RR, Lvls, std::index_sequence<Is...>> {
  static constexpr ImageStageLevelDesc kAll[] = {
      stage_level<V, RR, typename Lvls::template at<Is>>()...};
};

// A rule as the stage reads it: its kind, its body with one write per
// alternative, and the row it closes with.
template <class V, class D>
consteval ImageStageDesc stage_desc() {
  using St = typename V::stage;
  using RR = typename St::template rule<D>;
  ImageStageDesc s;
  if constexpr (is_infix_rule<RR>) {
    using Lvls = typename RR::levels;
    s.kind = ImageRuleKind::infix;
    s.returns = dump_type_name<typename RR::node_type>();
    s.op = detail::member_identifier<RR::op_pointer>();
    s.primary = &kRule<V, declared_of_t<typename RR::primary>>;
    s.climbRow = &kRow<Row<WriteKind::climb, typename RR::node_type>>;
    s.leftRow = &kRow<owned_row<RR::left_pointer>>;
    s.rightRow = &kRow<owned_row<RR::right_pointer>>;
    s.levels =
        StageLevelsOf<V, RR, Lvls, std::make_index_sequence<Lvls::size>>::kAll;
  } else {
    s.kind = kIsTerminalRule<RR> ? ImageRuleKind::terminal
             : is_data_rule<RR>  ? ImageRuleKind::data
                                 : ImageRuleKind::node;
    s.body = &kNode<V, normalize_writes_t<typename St::template body<D>>>;
    if constexpr (is_node_rule<RR> ||
                  !std::is_same_v<rule_type_t<RR>, std::string_view>)
      s.returns = dump_type_name<rule_type_t<RR>>();
    s.closeRow = &kRow<close_row_t<RR>>;
  }
  return s;
}
template <class V, class D>
inline constexpr ImageStageDesc kStage = stage_desc<V, D>();

template <class G, class D>
inline constexpr const RowDesc* kRowOf<View<G>, D> =
    &kRow<typename directive_row<typename View<G>::stage, D>::type>;

template <class G, class D>
inline constexpr const ImageStageDesc* kStageOf<View<G>, D> =
    &kStage<View<G>, D>;

}  // namespace cursiv::engine::gen
