// A grammar's actions as code: what a record does to the tree, composed from
// the rows its element names, and the write of each row.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "cursiv/engine/ast/AstBuilder.hpp"
#include "cursiv/engine/grammar/Row.hpp"
#include "cursiv/grammar/Conversion.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/PayloadOf.hpp"
#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/VariantNodeAlt.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/TypeName.hpp"
#include "cursiv/utils/macros.hpp"
#include "cursiv/utils/typelist.hpp"

namespace cursiv::engine {

// What a conversion answered, handed to `sink`: a positioned result that
// failed says so at record `at`.
template <class Result, class Sink>
CURSIV_ALWAYS_INLINE inline bool take_result(AstBuilder& b, NodeId at,
                                             Result&& result, Sink&& sink) {
  using Value = cursiv::detail::unwrap_result_t<Result>;
  if constexpr (!std::is_same_v<Value, std::remove_cvref_t<Result>>) {
    if (result) {
      sink(std::move(*result.value));
    } else {
      b.fail(std::move(result.error.message), at);
      return false;
    }
  } else {
    sink(std::forward<Result>(result));
  }
  return true;
}

// A type as the address that stands for it.
template <class T>
inline constexpr char value_tag = 0;

// What converter `Cv` gives for `text`, record `at`'s. The built-in conversion
// to an enum also takes the enumerator named in any letter case where each
// token of the record was read so.
template <class Cv>
CURSIV_ALWAYS_INLINE inline auto convert_text(AstBuilder& b, NodeId at,
                                              std::string_view text) {
  auto result = Cv::convert(text);
  if constexpr (names_enumerator<Cv>()) {
    using T = typename decltype(result.value)::value_type;
    if (T named{}; !result && b.folds(at) &&
                   detail::find_enumerator<T>(
                       text, named, detail::enum_probes{}, &foldedEqual))
      return decltype(result)::ok(named);
  }
  return result;
}

// The converter `Cv` run on what a record reads, `in`: its parts where it
// takes them, else their text. False where it answered none.
template <class Cv, std::size_t N, class Sink>
bool convert_parts(AstBuilder& b, NodeId id,
                   std::span<const std::string_view, N> in, Sink&& sink) {
  if constexpr (N == 1 && detail::ConvertsParts<Cv>)
    return take_result(
        b, id, Cv::convert(std::span<const std::string_view>{in}), sink);
  else if constexpr (detail::ConvertsParts<Cv>)
    return take_result(b, id, Cv::convert(in), sink);
  else if constexpr (N == 1 && detail::ConvertsText<Cv>)
    return take_result(b, id, convert_text<Cv>(b, id, in.front()), sink);
  else if constexpr (detail::ConvertsText<Cv>)
    return take_result(b, id, convert_text<Cv>(b, id, b.join(in)), sink);
  else
    return take_result(b, id, Cv::convert(), sink);
}

// The templates below take a language's `Does`, which names its rows as
// `Does::rows`, never the rows themselves: a compiler hashes a template's
// arguments, and the rows hold the whole grammar.
// The rule the conversion `I` of the rows is of, and its converter.
template <class Does, std::uint16_t I>
using rule_at = typename detail::tl_at_t<I, typename Does::rows>::source;
template <class Does, std::uint16_t I>
using converter_at = detail::converter_rule_t<rule_at<Does, I>>;

// One step of a record's text, `in` read and become the text given: the
// conversion `I` of the rows where its rule converts text; else the call of
// that rule, one part of what reads it, its parts joined.
template <class Does, std::uint16_t I>
CURSIV_ALWAYS_INLINE inline bool text_step(
    AstBuilder& b, NodeId id, std::span<const std::string_view>& in,
    std::string_view& text) {
  if constexpr (converts<rule_at<Does, I>>() == Converts::text) {
    const auto keep = [&](auto&& value) {
      if constexpr (std::is_same_v<std::remove_cvref_t<decltype(value)>,
                                   std::string_view>)
        text = value;
      else
        text = b.keep(value);
    };
    if (!convert_parts<converter_at<Does, I>>(b, id, in, keep)) return false;
  } else {
    text = b.join(in);
  }
  in = {&text, 1};
  return true;
}

// Whether the step `I` of the rows reads what it is handed: a converter of
// text that takes no input reads nothing.
template <class Does, std::uint16_t I>
consteval bool step_reads() {
  using Cv = converter_at<Does, I>;
  return converts<rule_at<Does, I>>() != Converts::text ||
         detail::ConvertsParts<Cv> || detail::ConvertsText<Cv>;
}

// The text of a record through the steps `Is` of the rows, the innermost
// first: the first reads the record's parts, each next one the text before
// it. The steps before one that reads nothing are not run.
template <class Does, std::uint16_t... Is>
bool text_chain(AstBuilder& b, [[maybe_unused]] NodeId id,
                std::span<const std::string_view> parts,
                std::string_view& out) {
  // A record with no step of its own gives its parts joined: those were
  // converted on the way.
  if constexpr (sizeof...(Is) == 0) out = b.join(parts);
  constexpr std::size_t start = [] {
    constexpr bool reads[] = {step_reads<Does, Is>()..., true};
    std::size_t last = 0;
    for (std::size_t at = 0; at < sizeof...(Is); ++at)
      if (!reads[at]) last = at;
    return last;
  }();
  return [&]<std::size_t... Js>(std::index_sequence<Js...>) {
    return ((Js < start || text_step<Does, Is>(b, id, parts, out)) && ...);
  }(std::make_index_sequence<sizeof...(Is)>{});
}
template <class Does, std::uint16_t... Is>
consteval AstText text_slot(bool plain) {
  constexpr bool parts[] = {detail::ConvertsParts<converter_at<Does, Is>>...,
                            false};
  constexpr bool reads = (step_reads<Does, Is>() && ...);
  return {&text_chain<Does, Is...>, reads, sizeof...(Is) == 0,
          plain && reads && !parts[0]};
}

// The value the conversion `I` of the rows gives a record, read from its
// parts through the text conversions `Ts` before it; `out` is an `optional`
// of it.
template <class Does, std::uint16_t I, std::uint16_t... Ts>
bool value_read(AstBuilder& b, NodeId id, void* out) {
  using Cv = converter_at<Does, I>;
  using V = detail::rule_type_t<rule_at<Does, I>>;
  std::span<const std::string_view> in;
  [[maybe_unused]] std::string_view text;
  if constexpr (detail::ConvertsParts<Cv> || detail::ConvertsText<Cv>) {
    if constexpr ((step_reads<Does, Ts>() && ...))
      if (!b.parts(id, in)) return false;
    if constexpr (sizeof...(Ts) != 0) {
      if (!text_chain<Does, Ts...>(b, id, in, text)) return false;
      in = {&text, 1};
    }
  }
  return convert_parts<Cv>(b, id, in, [&](auto&& value) {
    static_cast<std::optional<V>*>(out)->emplace(
        std::forward<decltype(value)>(value));
  });
}
template <class Does, std::uint16_t I, std::uint16_t... Ts>
consteval AstValue value_slot() {
  return {&value_tag<detail::rule_type_t<rule_at<Does, I>>>,
          &value_read<Does, I, Ts...>};
}

// What `text`, record `at`'s, gives a member of type `H` with no converter of
// its own: its default conversion, else the string a class is built from.
template <class H>
CURSIV_ALWAYS_INLINE inline auto default_value(AstBuilder& b, NodeId at,
                                               std::string_view text) {
  if constexpr (!requires {
                  default_converter<H>::convert(std::string_view{});
                }) {
    static_assert(
        std::is_constructible_v<H, std::string>,
        "a value member has a default conversion or is built from a string");
    return std::string(text);
  } else {
    return convert_text<default_converter<H>>(b, at, text);
  }
}

// Read the value of a terminal or a data rule for a write. Only raw text
// can use a repaired spelling that its terminal did not match.
template <class Src, class H, class Sink>
CURSIV_ALWAYS_INLINE inline void read_value(AstBuilder& b, NodeId at,
                                            Sink&& sink) {
  using R = typename Src::rule;
  using Cv = detail::converter_rule_t<R>;
  constexpr bool data = detail::is_data_rule<R>;
  // Views and unconverted strings take the text directly in their member.
  constexpr bool view =
      std::is_same_v<typename detail::strip_storage<H>::bare, std::string_view>;
  constexpr bool raw =
      std::is_void_v<Cv> && (view || (std::is_same_v<H, std::string> &&
                                      !detail::written_converter<H>()));
  if constexpr (!data) {
    constexpr bool reads = std::is_void_v<Cv> ? !raw
                                              : detail::ConvertsText<Cv> ||
                                                    detail::ConvertsParts<Cv>;
    const CstNode& leaf = b.cst[at];
    const std::string_view text = b.cst.text(leaf);
    if constexpr (reads) {
      if (!leaf.hasMatchedText()) [[unlikely]]
        return;
    } else if (text.empty() && leaf.isRecovered()) [[unlikely]]
      return;
    // A decimal the default conversion reads is read here first.
    if constexpr (std::is_void_v<Cv> && std::is_same_v<H, double> &&
                  !detail::written_converter<H>()) {
      if (double value = 0.0; detail::fast_decimal(text, value)) {
        sink(value);
        return;
      }
    }
    if constexpr (raw) {
      sink(text);
    } else if constexpr (std::is_void_v<Cv>) {
      take_result(b, at, default_value<H>(b, at, text), sink);
    } else {
      convert_parts<Cv>(b, at, std::span<const std::string_view, 1>{&text, 1},
                        sink);
    }
  } else if constexpr (converts<R>() == Converts::value ||
                       converts<R>() == Converts::pass) {
    using V = detail::rule_type_t<R>;
    std::optional<V> value;
    if (b.value(at, &value_tag<V>, &value)) sink(std::move(*value));
  } else {
    std::string_view text;
    if (!b.denoted(at, text, !raw)) return;
    // Converted text is a value of the rule's type.
    if constexpr (view || raw)
      sink(text);
    else if constexpr (detail::text_value<R>::converted)
      sink(detail::rule_type_t<R>(text));
    else
      take_result(b, at, default_value<H>(b, at, text), sink);
  }
}

// What a write of `Src` reads for a member `M` that holds `X`: `X`, or for a
// variant the alternative that takes the value. That is the member or the
// variant whole, or the alternative of the value's own type, else the first
// the value converts to.
template <class M, class X, class Src>
struct written_as {
  using type = X;
};
template <class M, class... As, class Src>
struct written_as<M, std::variant<As...>, Src> {
  using V = std::remove_cvref_t<
      typename detail::text_value<typename Src::rule>::type>;
  template <class A>
  static constexpr bool takes = [] {
    if constexpr (std::is_pointer_v<A>)
      return false;
    else if constexpr (detail::text_value<typename Src::rule>::converted)
      return std::is_constructible_v<A, V>;
    else
      return std::is_same_v<A, std::string_view> ||
             requires { default_converter<A>::convert(std::string_view{}); };
  }();
  static constexpr bool exact = (std::is_same_v<As, V> || ...);
  template <class... Bs>
  struct first {
    using type = void;
  };
  template <class B, class... Bs>
  struct first<B, Bs...> {
    using type =
        typename detail::cond_t<exact ? std::is_same_v<B, V> : takes<B>,
                                std::type_identity<B>, first<Bs...>>::type;
  };
  using type = detail::cond_t<std::is_same_v<V, M> ||
                                  std::is_same_v<V, std::variant<As...>>,
                              V, typename first<As...>::type>;
};

// The write of a row that names a member.
template <class R>
struct RowWrite;
template <WriteKind K, class T, auto P, class N, class Src>
struct RowWrite<Row<K, T, detail::field_tag<P>, N, Src>> {
  using F = detail::field_tag<P>;
  using X = typename F::held;
  static constexpr bool valueIsNode =
      Row<K, T, detail::field_tag<P>, N, Src>::node;
  // The classes of node the member holds, as its alternatives hold them.
  using Nodes =
      detail::cond_t<F::content == detail::FieldContent::variant,
                     typename detail::variant_node_alt<X>::type, TypeList<X>>;

  // Puts `node` into the member as the first alternative whose class it is.
  template <class M, class... As>
  static bool place_node(M& member, AstNode* node, TypeList<As...>) {
    return ((node->type->derivesFrom(&kAstTypeTag<std::remove_pointer_t<As>>)
                 ? (detail::place<As>(
                        member,
                        detail::ast_cast_unchecked<std::remove_pointer_t<As>>(
                            node)),
                    true)
                 : false) ||
            ...);
  }

  static bool takes(const AstTypeTag* type) noexcept {
    if constexpr (valueIsNode)
      return []<class... As>(const AstTypeTag* t, TypeList<As...>) {
        return (t->derivesFrom(&kAstTypeTag<std::remove_pointer_t<As>>) || ...);
      }(type, Nodes{});
    else
      return false;
  }

  static void run(AstBuilder& b, AstNode* owner, const Pending& item) {
    if (!owner->type->derivesFrom(&kAstTypeTag<typename F::owner>))
      b.broken(item.record);
    into(b, detail::ast_cast_unchecked<typename F::owner>(owner), item);
  }

  // Reserve the first run of writes on a fresh vector so the compiler can
  // omit the code for relocating existing elements.
  template <class Node>
  CURSIV_ALWAYS_INLINE static void into(AstBuilder& b, Node* node,
                                        const Pending& item) {
    if constexpr (F::storage == detail::FieldStorage::vector)
      if (auto& member = node->*P; member.capacity() == 0) {
        const Pending* end = &item + 1;
        while (end != b.top() && end->member == item.member) ++end;
        typename F::member list(member.get_allocator());
        list.reserve(static_cast<std::size_t>(end - &item));
        member.swap(list);
      }
    put(b, node, item);
  }

  // The value `item` names, into the member of `node`.
  template <class Node>
  CURSIV_ALWAYS_INLINE static void put(AstBuilder& b, Node* node,
                                       const Pending& item) {
    AstNode* const owner = node;
    auto& member = node->*P;
    if constexpr (K == WriteKind::flag) {
      if (!b.repaired || !b.invented(item.record)) [[likely]]
        detail::place<bool>(member, true);
    } else if constexpr (valueIsNode) {
      if (item.node == nullptr) b.broken(item.record);
      // A member of one class takes the node as the grammar's types say it
      // is; a variant asks the node which alternative it is.
      if constexpr (F::content == detail::FieldContent::variant) {
        if (!place_node(member, item.node, Nodes{})) b.broken(item.record);
      } else {
        detail::place<X>(
            member,
            detail::ast_cast_unchecked<std::remove_pointer_t<X>>(item.node));
      }
      b.out.attach(*item.node, *owner);
    } else if constexpr (detail::is_ref_content(F::content)) {
      const NodeId at = b.payload(item.record);
      // A name a converter built is text the tree keeps.
      read_value<Src, std::string_view>(b, at, [&](auto&& text) {
        std::string_view name;
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(text)>,
                                     std::string_view>)
          name = text;
        else
          name = b.keep(text);
        X& slot = [&]() -> X& {
          if constexpr (F::storage == detail::FieldStorage::direct)
            return member;
          else if constexpr (F::storage == detail::FieldStorage::optional)
            return member.emplace();
          else
            return member.emplace_back();
        }();
        std::uint32_t index = 0;
        if constexpr (F::storage == detail::FieldStorage::vector)
          index = static_cast<std::uint32_t>(member.size() - 1);
        b.out.bindReference(slot, {owner, item.member, item.action, index},
                            {b.cst[at].begin, b.cst[at].end}, name);
      });
    } else {
      using H = typename written_as<typename F::member, X, Src>::type;
      static_assert(!std::is_void_v<H>,
                    "no alternative of the member takes the value written");
      read_value<Src, H>(b, b.payload(item.record), [&](auto&& value) {
        static_assert(
            !std::is_same_v<typename detail::strip_storage<H>::bare,
                            std::string_view> ||
                !std::is_same_v<std::remove_cvref_t<decltype(value)>,
                                std::string>,
            "a converter returning std::string needs an owning AST property");
        detail::place<H>(member, std::forward<decltype(value)>(value));
      });
    }
  }
};

template <class C, class X>
inline constexpr bool constant_of = false;
template <auto V, class X>
inline constexpr bool constant_of<detail::value_conv<V>, X> =
    std::is_same_v<decltype(V), X>;

template <class R>
consteval bool constant_write() {
  using F = typename R::field;
  if constexpr (!std::is_void_v<typename R::source> &&
                R::kind == WriteKind::assign &&
                F::storage != detail::FieldStorage::vector &&
                std::is_scalar_v<typename F::held>) {
    using Rule = typename R::source::rule;
    return !detail::is_data_rule<Rule> &&
           constant_of<detail::converter_rule_t<Rule>, typename F::held>;
  }
  return false;
}

// Consecutive actions writing the same property. Terminal constants
// select their value by action number.
template <std::uint16_t... Ws>
struct MemberWrites {
  template <class Does, class T>
  CURSIV_ALWAYS_INLINE static bool apply(AstBuilder& b, T* node,
                                         const Pending& item) {
    using Rows = typename Does::rows;
    const auto action = item.action;
    if constexpr (sizeof...(Ws) > 1 &&
                  (constant_write<detail::tl_at_t<Ws, Rows>>() && ...)) {
      constexpr std::uint16_t actions[] = {Ws...};
      const unsigned index = action - actions[0];
      if (index >= sizeof...(Ws)) return false;
      using F = typename detail::tl_at_t<actions[0], Rows>::field;
      static constexpr typename F::held values[] = {detail::converter_rule_t<
          typename detail::tl_at_t<Ws, Rows>::source::rule>::convert()...};
      const CstNode& leaf = b.cst[b.payload(item.record)];
      if (leaf.begin != leaf.end || !leaf.isRecovered())
        detail::place<typename F::held>(node->*F::ptr, values[index]);
      return true;
    } else {
      return (
          (action == Ws &&
           (RowWrite<detail::tl_at_t<Ws, Rows>>::into(b, node, item), true)) ||
          ...);
    }
  }
};

// Apply the writes of the known class and its bases directly. Other writes
// check the owner's class at run time.
template <class Does, std::uint16_t C, class... Ws>
void fill_class(AstBuilder& b, AstNode* owner, Pending* first) {
  using Rows = typename Does::rows;
  using T = typename detail::tl_at_t<C, Rows>::type;
  [[maybe_unused]] T* const node = detail::ast_cast_unchecked<T>(owner);
  const Pending* const top = b.top();
  constexpr std::ptrdiff_t chunk = AstBuilder::kStopRecords;
  const Pending* item = first;
  for (;;) {
    const Pending* end = top - item > chunk ? item + chunk : top;
    do {
      const std::uint16_t action = item->action;
      if ((Ws::template apply<Does>(b, node, *item) || ...)) continue;
      if (action != kNoAction) b.tables.writes[action](b, owner, *item);
    } while (++item != end);
    if (item == top) break;
    throwIfCancelled(b.stop);
  }
  b.drop(first);
}

// The steps of a record: its actions `Is` of the rows, innermost first.
template <class Does, std::uint16_t... Is>
struct Steps {
  using Rows = typename Does::rows;
  static constexpr std::size_t count = sizeof...(Is);
  static constexpr std::uint16_t action[] = {Is...};
  static constexpr WriteKind kind[] = {detail::tl_at_t<Is, Rows>::kind...};
  static constexpr bool node[] = {detail::tl_at_t<Is, Rows>::node...};

  static constexpr bool builds(std::size_t p) {
    return kind[p] == WriteKind::create || kind[p] == WriteKind::climb;
  }
  // Per step: `holds`, a node a step before it built, nested or adopted is
  // in hand and no member took it since; `taker`, the step that builds the
  // node its value goes into, or `count` where the value waits.
  struct Plan {
    bool holds[count];
    std::size_t taker[count];
  };
  static constexpr Plan plan = [] {
    Plan out{};
    for (std::size_t p = 1; p < count; ++p) {
      const WriteKind k = kind[p - 1];
      out.holds[p] = builds(p - 1) || k == WriteKind::close ||
                     k == WriteKind::nest || (!node[p - 1] && out.holds[p - 1]);
    }
    for (std::size_t p = count; p-- > 0;) {
      const bool value = kind[p] == WriteKind::flag
                             ? !out.holds[p]
                             : (kind[p] == WriteKind::assign ||
                                kind[p] == WriteKind::append) &&
                                   !node[p];
      if (!value || p + 1 == count)
        out.taker[p] = count;
      else
        out.taker[p] = builds(p + 1) ? p + 1 : out.taker[p + 1];
    }
    return out;
  }();
};

template <class Does, std::uint16_t W, class T>
CURSIV_ALWAYS_INLINE inline void write_text(AstBuilder& b, T* made, NodeId at) {
  using Row = detail::tl_at_t<W, typename Does::rows>;
  RowWrite<Row>::put(b, made, {at, W, Does::member[W], nullptr});
}

// The value step `J` of a record reads, written into the node `made` that
// its step `P` builds.
template <class Does, std::size_t J, std::size_t P, class T,
          std::uint16_t... Is>
CURSIV_ALWAYS_INLINE inline void write_own(AstBuilder& b, NodeId id, T* made) {
  using Rows = typename Does::rows;
  using S = Steps<Does, Is...>;
  if constexpr (S::plan.taker[J] == P) {
    constexpr std::uint16_t I = S::action[J];
    using W = RowWrite<detail::tl_at_t<I, Rows>>;
    if constexpr (std::is_base_of_v<typename W::F::owner, T>) {
      write_text<Does, I>(b, made, id);
    } else {
      b.broken(id);
    }
  }
}

// Step `P` of a record of a language whose tables `Does` names; `held` is
// the node the record has in hand, and `written` says whether a member took
// it.
template <class Does, std::size_t P, std::uint16_t... Is>
CURSIV_ALWAYS_INLINE inline void apply(AstBuilder& b, NodeId id,
                                       const CstNode& node, AstNode*& held,
                                       bool& written) {
  using Rows = typename Does::rows;
  using S = Steps<Does, Is...>;
  constexpr std::uint16_t I = S::action[P];
  using R = detail::tl_at_t<I, Rows>;
  constexpr WriteKind kind = S::kind[P];
  [[maybe_unused]] constexpr std::uint16_t M = Does::member[I];
  if constexpr (S::builds(P)) {
    using T = typename R::type;
    T* const made = b.out.createNode<T>(id);
    held = made;
    written = false;
    if (Pending* const first = b.inside(id, node); first != b.top())
      Does::template fill<I>(b, held, first);
    [&]<std::size_t... Js>(std::index_sequence<Js...>) {
      (write_own<Does, Js, P, T, Is...>(b, id, made), ...);
    }(std::make_index_sequence<P>{});
  } else if constexpr (kind == WriteKind::close) {
    if (held == nullptr) {
      Pending* const first = b.inside(id, node);
      held = b.adopt(&kAstTypeTag<typename R::type>, first, id);
      written = false;
      Does::template fill<I>(b, held, first);
    }
  } else if constexpr (S::plan.taker[P] != S::count) {
    // Written by the step that builds its node.
  } else if constexpr (kind == WriteKind::assign || kind == WriteKind::append) {
    if constexpr (R::node) {
      if (held == nullptr) {
        held = b.take(&RowWrite<R>::takes, id, node);
        if (held == nullptr) b.broken(id);
      }
      b.push({id, I, M, held});
      written = true;
    } else {
      b.push({id, I, M, nullptr});
    }
  } else if constexpr (kind == WriteKind::flag) {
    // Written at once to the record's own node: left waiting, it would go to
    // the node the region above opens. A node a member took is not the
    // record's any more, and the flag waits for its owner.
    if constexpr (!S::plan.holds[P]) {
      b.push({id, I, M, nullptr});
    } else {
      if (held == nullptr) b.broken(id);
      RowWrite<R>::run(b, held, {id, I, M, nullptr});
    }
  } else if constexpr (kind == WriteKind::nest) {
    using T = typename R::type;
    if (node.subtreeSize == 1) b.broken(id);
    Pending* const first = b.inside(id, node);
    Pending* const own = b.inside(id - 1);
    AstNode* const inner = b.wrapped(first, own, id);
    T* const made = b.out.createNode<T>(id);
    held = made;
    written = false;
    RowWrite<R>::put(b, made, {id, I, M, inner});
    if (own != b.top()) Does::template fill<I>(b, held, own);
    b.drop(first);
  }
}

// What the record of an element does: its actions `Is` of the rows,
// innermost first, by `Does::member` and `Does::fill`. The node it holds
// then waits for the record above: as `write` writes it, where given.
template <class Does, std::uint16_t... Is>
void record(AstBuilder& b, NodeId id, const CstNode& node,
            DeferredWrite write) {
  AstNode* held = nullptr;
  bool written = false;
  [&]<std::size_t... Ps>(std::index_sequence<Ps...>) {
    (apply<Does, Ps, Is...>(b, id, node, held, written), ...);
  }(std::make_index_sequence<sizeof...(Is)>{});
  if (held != nullptr && (write.action != kNoAction || !written))
    b.push({id, write.action, write.member, held});
}

// Two text writes separated by one inactive record, both owned by the creation.
template <class Does, std::uint16_t C, std::uint16_t X, std::uint16_t Y>
NodeId direct_pair(AstBuilder& b, NodeId first, const CstNode* node,
                   NodeId last) {
  if (last - first < 3 || node[1].element() < Does::end ||
      !Does::template matches<Y>(node[2].element()) ||
      !Does::template matches<C>(node[3].element()))
    return kNoNode;
  const NodeId id = first + 3;
  const NodeId begin = id - (node[3].subtreeSize - 1);
  if (begin > first || b.top()[-1].record + 1 > begin) return kNoNode;
  auto* made =
      b.out.createNode<typename detail::tl_at_t<C, typename Does::rows>::type>(
          id);
  write_text<Does, X>(b, made, first);
  write_text<Does, Y>(b, made, first + 2);
  const auto write = Does::record(node[3].element()).write;
  b.push({id, write.action, write.member, made});
  return id;
}

// Build a long list at its owner's record, or return the stack growth its
// writes need.
template <class Does, std::uint16_t C, std::uint16_t L>
CURSIV_NOINLINE NodeId direct_list(AstBuilder& b, NodeId first,
                                   const CstNode* node, NodeId last,
                                   std::size_t& growth) {
  const CstNode* const limit = node + (last - first + 1);
  const auto scan = [&](const CstNode* end, auto visit) {
    for (const CstNode* at = node; at != end; throwIfCancelled(b.stop)) {
      const auto* stop =
          at + std::min<std::ptrdiff_t>(end - at, AstBuilder::kStopRecords);
      for (; at != stop; ++at) {
        const auto element = at->element();
        if (element < Does::end && !visit(at, element)) return at;
      }
    }
    return end;
  };
  std::size_t count = 0;
  const CstNode* close = scan(limit, [&](const CstNode*, auto element) {
    if (!Does::template matches<L>(element)) return false;
    ++count;
    return true;
  });
  if (count <= growth) return kNoNode;
  const NodeId id = first + static_cast<NodeId>(close - node);
  if (close == limit || !Does::template matches<C>(close->element()) ||
      id - (close->subtreeSize - 1) > first) {
    growth = count;
    return kNoNode;
  }
  auto* made =
      b.out.createNode<typename detail::tl_at_t<C, typename Does::rows>::type>(
          id);
  NodeCount scanned = 0;
  Pending* const prior = b.inside(id, *close, [&](const Pending& item) {
    count += item.member == Does::member[L];
    if (++scanned % AstBuilder::kStopRecords == 0) throwIfCancelled(b.stop);
  });
  using Field = typename detail::tl_at_t<L, typename Does::rows>::field;
  auto& list = made->*Field::ptr;
  list.reserve(list.size() + count);
  if (prior != b.top()) Does::template fill<C>(b, made, prior);
  scan(close, [&](const CstNode* at, auto) {
    write_text<Does, L>(b, made, first + static_cast<NodeId>(at - node));
    return true;
  });
  const auto write = Does::record(close->element()).write;
  b.push({id, write.action, write.member, made});
  return id;
}

inline void unwritten(AstBuilder& b, AstNode*, const Pending& item) {
  b.broken(item.record);
}

}  // namespace cursiv::engine
