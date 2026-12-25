// A grammar's actions as code: what a record does to the tree, composed from
// the rows its element names, and the write of each row.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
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

// What a conversion answered, handed to `sink`; a `ConversionResult` that
// failed is reported at record `at`.
template <class Result, class Sink>
CURSIV_ALWAYS_INLINE inline bool take_result(AstBuilder& b, NodeId at,
                                             Result&& result, Sink&& sink) {
  using Value = cursiv::detail::unwrap_result_t<Result>;
  if constexpr (!std::is_same_v<Value, std::remove_cvref_t<Result>>) {
    if (result) {
      sink(std::move(*result.value));
    } else {
      b.fail(std::move(result.error), at);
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
                   detail::find_enumerator(text, named, &foldedEqual))
      return decltype(result)::ok(named);
  }
  return result;
}

// The converter `Cv` run on what a record reads, `in`: its parts where it
// takes them, else their text. False where it answered none.
template <class Cv, std::size_t N, class Sink>
bool convert_parts(AstBuilder& b, NodeId id,
                   std::span<const std::string_view, N> in, Sink&& sink) {
  if constexpr (detail::ConvertsParts<Cv>)
    return take_result(
        b, id, Cv::convert(std::span<const std::string_view>{in}), sink);
  else if constexpr (N == 1 && detail::ConvertsText<Cv>)
    return take_result(b, id, convert_text<Cv>(b, id, in.front()), sink);
  else if constexpr (detail::ConvertsText<Cv>)
    return take_result(b, id, convert_text<Cv>(b, id, b.join(in)), sink);
  else
    return take_result(b, id, Cv::convert(), sink);
}

// The templates below take a language's `Does`, which names its rows as
// `Does::rows`, never the rows themselves. `rule_at` and `converter_at` give
// the rule of conversion `I` and its converter.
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
    const auto keep = [&](auto&& value) { text = b.keep(value); };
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

// The type a write of `Src` gives a member `M` that holds `X`: `X`, or for a
// variant the member or variant whole, else the alternative of the value's own
// type, else the first the value converts to.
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

// Whether a member of type `H` holds every value rule `R` gives as a `V`: text
// takes no number, and a floating member rounds. A constant is asked itself;
// any other enumerator is let through.
template <class H, class V, class R>
consteval bool holds_value() {
  using Cv = detail::converter_rule_t<R>;
  if constexpr (std::is_same_v<H, std::string> && std::is_same_v<V, char>)
    return true;
  else if constexpr (std::is_same_v<H, std::string_view> ||
                     std::is_same_v<H, std::string>)
    return !std::is_arithmetic_v<V> && !std::is_enum_v<V>;
  else if constexpr (std::is_enum_v<H>)
    return holds_value<std::underlying_type_t<H>, V, R>();
  else if constexpr (!std::is_arithmetic_v<H> || std::is_floating_point_v<H> ||
                     !(std::is_arithmetic_v<V> || std::is_enum_v<V>))
    return true;
  else if constexpr (detail::is_pass_conv<Cv>)
    return []<class... Ps>(TypeList<Ps...>) {
      return (holds_value<H, V, typename Ps::rule>() && ...);
    }(typename detail::payload_of<detail::declared_body_t<R>>::type{});
  else if constexpr (requires {
                       typename std::integral_constant<V, Cv::convert()>;
                     }) {
    constexpr V given = Cv::convert();
    constexpr H held = static_cast<H>(given);
    return static_cast<V>(held) == given && (held < H{}) == (given < V{});
  } else if constexpr (std::is_enum_v<V>) {
    return true;
  } else if constexpr (std::is_floating_point_v<V>) {
    return false;
  } else {
    return std::numeric_limits<H>::digits >= std::numeric_limits<V>::digits &&
           (std::is_signed_v<H> || !std::is_signed_v<V>);
  }
}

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
    return []<class... As>(const AstTypeTag* t, TypeList<As...>) {
      return (t->derivesFrom(&kAstTypeTag<std::remove_pointer_t<As>>) || ...);
    }(type, Nodes{});
  }

  static void run(AstBuilder& b, AstNode* owner, const Pending& item,
                  const Pending* top) {
    if (!owner->type->derivesFrom(&kAstTypeTag<typename F::owner>))
      b.broken(item.record);
    auto* const node = detail::ast_cast_unchecked<typename F::owner>(owner);
    if constexpr (F::storage == detail::FieldStorage::vector)
      reserve(node->*P, &item, top);
    put(b, node, item);
  }

  // Reserve the first run of writes into an empty vector.
  CURSIV_ALWAYS_INLINE static void reserve(typename F::member& member,
                                           const Pending* item,
                                           const Pending* top) {
    if (member.capacity()) return;
    auto* last = item + 1;
    while (last != top && last->member == item->member) ++last;
    typename F::member list(member.get_allocator());
    list.reserve(static_cast<std::size_t>(last - item));
    member.swap(list);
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
        const auto name = b.keep(text);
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
        static_assert(
            holds_value<H, std::remove_cvref_t<decltype(value)>,
                        typename Src::rule>(),
            "a converter gives a value the member may not hold: convert to "
            "the type of the member, or give the member a wider one");
        detail::place<H>(member, std::forward<decltype(value)>(value));
      });
    }
  }
};

// Whether row `R` writes the constant its terminal gives, one of the member's
// own type.
template <class Cv, class X>
inline constexpr bool gives_constant = false;
template <auto V, class X>
inline constexpr bool gives_constant<detail::value_conv<V>, X> =
    std::is_scalar_v<X> && std::is_same_v<std::remove_cv_t<decltype(V)>, X>;
template <class R>
concept WritesConstant =
    R::kind != WriteKind::flag &&
    !detail::is_data_rule<typename R::source::rule> &&
    gives_constant<detail::converter_rule_t<typename R::source::rule>,
                   typename R::field::held>;

// The constants of type `X` the rows `Ws` write, by action from `First` on.
template <class Does, class X, std::uint16_t First, std::uint16_t... Ws>
inline constexpr auto constants = [] {
  std::array<X, std::max({Ws...}) - First + 1> values{};
  const auto put = [&]<class R>(std::type_identity<R>, std::uint16_t action) {
    if constexpr (WritesConstant<R>)
      if constexpr (std::is_same_v<typename R::field::held, X>)
        values[action - First] =
            detail::converter_rule_t<typename R::source::rule>::convert();
  };
  (put(std::type_identity<detail::tl_at_t<Ws, typename Does::rows>>{}, Ws),
   ...);
  return values;
}();

// Whether rows `A` and `B` write the same member by the same code: only the
// text of a value depends on the rule it is read from.
template <class A, class B>
inline constexpr bool written_alike =
    std::is_same_v<typename A::field, typename B::field> &&
    (A::kind == WriteKind::flag) == (B::kind == WriteKind::flag) &&
    (A::kind == WriteKind::flag || (A::node && B::node) ||
     (WritesConstant<A> && WritesConstant<B>) ||
     std::is_same_v<typename A::source, typename B::source>);

// The first of the writes `Ws` of a class whose code also writes row `W`.
template <class Does, std::uint16_t W, std::uint16_t... Ws>
inline constexpr std::uint16_t write_of = [] {
  using Rows = typename Does::rows;
  std::uint16_t first = W;
  (void)((written_alike<detail::tl_at_t<Ws, Rows>, detail::tl_at_t<W, Rows>> &&
          (first = Ws, true)) ||
         ...);
  return first;
}();

// Writes the values from `item` up to `end` that the code of row `W` writes,
// `W` the first of the class's writes `Ws` to have that code. The node's values
// go up to `top`.
template <class Does, std::uint16_t W, std::uint16_t... Ws>
CURSIV_ALWAYS_INLINE inline void write_run(AstBuilder& b, auto* node,
                                           const Pending*& item,
                                           const Pending* end,
                                           const Pending* top) {
  if constexpr (write_of<Does, W, Ws...> == W) {
    using R = detail::tl_at_t<W, typename Does::rows>;
    using F = typename R::field;
    const auto written = [&] {
      return item != end &&
             ((written_alike<detail::tl_at_t<Ws, typename Does::rows>, R> &&
               item->action == Ws) ||
              ...);
    };
    if (!written()) return;
    if constexpr (F::storage == detail::FieldStorage::vector)
      RowWrite<R>::reserve(node->*F::ptr, item, top);
    do {
      if constexpr (WritesConstant<R>) {
        using X = typename F::held;
        constexpr std::uint16_t base = std::min({Ws...});
        const CstNode& leaf = b.cst[b.payload(item->record)];
        if (leaf.begin != leaf.end || !leaf.isRecovered()) [[likely]]
          detail::place<X>(
              node->*F::ptr,
              constants<Does, X, base, Ws...>[item->action - base]);
      } else {
        RowWrite<R>::put(b, node, *item);
      }
      ++item;
    } while (F::storage == detail::FieldStorage::vector && written());
  }
}

// Apply the writes of the known class and its bases directly. Other writes
// check the owner's class at run time.
template <class Does, std::uint16_t C, std::uint16_t... Ws>
void fill_class(AstBuilder& b, AstNode* owner, const Pending* first,
                const Pending* top) {
  using Rows = typename Does::rows;
  using T = typename detail::tl_at_t<C, Rows>::type;
  [[maybe_unused]] T* const node = detail::ast_cast_unchecked<T>(owner);
  constexpr std::ptrdiff_t chunk = AstBuilder::kStopRecords;
  for (const Pending* item = first;; throwIfCancelled(b.stop)) {
    const Pending* const end = top - item > chunk ? item + chunk : top;
    do {
      // The values mostly come in the order of the grammar's writes.
      const Pending* const from = item;
      (write_run<Does, Ws, Ws...>(b, node, item, end, top), ...);
      if (item != from) continue;
      if (item->action != kNoAction) b.tables.write(b, owner, *item, top);
      ++item;
    } while (item != end);
    if (item == top) break;
  }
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
  // A creation consumes the consecutive text writes just before it.
  // A flag on a held node belongs to that node and ends the run.
  struct Plan {
    bool holds[count + 1]{};
    bool own[count]{};
    std::size_t writes[count]{};
  };
  static constexpr Plan plan = [] {
    Plan out;
    for (std::size_t p = 0; p < count; ++p) {
      out.holds[p + 1] = creates_node(kind[p]) || kind[p] == WriteKind::close ||
                         (!node[p] && out.holds[p]);
      if (!builds(p)) continue;
      for (auto j = p; j != 0;) {
        --j;
        if (!writes_member(kind[j]) || node[j] ||
            (kind[j] == WriteKind::flag && out.holds[j]))
          break;
        out.own[j] = true;
        ++out.writes[p];
      }
    }
    return out;
  }();
};

template <class Does, std::uint16_t W, class T>
CURSIV_ALWAYS_INLINE inline void write_text(AstBuilder& b, T* made, NodeId at) {
  using Row = detail::tl_at_t<W, typename Does::rows>;
  if constexpr (std::is_base_of_v<typename Row::field::owner, T>)
    RowWrite<Row>::put(b, made, {at, W, Does::member[W], nullptr});
  else
    b.broken(at);
}

// Step P of a record, with the node its preceding steps left in hand and the
// end of the waiting values.
template <class Does, std::size_t P, std::uint16_t... Is>
CURSIV_ALWAYS_INLINE inline void apply(AstBuilder& b, NodeId id,
                                       const CstNode& node, AstNode*& held,
                                       Pending*& top) {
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
    // Only the steps before this one leave values inside a token.
    if (S::plan.writes[P] != P || node.subtreeSize != 1)
      if (Pending* const first = b.inside(id, node, top); first != top)
        Does::template fill<I>(b, held, first, std::exchange(top, first));
    [&]<std::size_t... Js>(std::index_sequence<Js...>) {
      constexpr auto first = P - S::plan.writes[P];
      (write_text<Does, S::action[first + Js]>(b, made, id), ...);
    }(std::make_index_sequence<S::plan.writes[P]>{});
  } else if constexpr (kind == WriteKind::close) {
    Pending* const first = b.inside(id, node, top);
    held = b.adopt(&kAstTypeTag<typename R::type>, first, top, id);
    Does::template fill<I>(b, held, first, std::exchange(top, first));
  } else if constexpr (kind == WriteKind::flag && S::plan.holds[P]) {
    const Pending flag{id, I, M, nullptr};
    RowWrite<R>::run(b, held, flag, &flag + 1);
  } else if constexpr (writes_member(kind) && !S::plan.own[P]) {
    if constexpr (R::node)
      if (!held) held = b.take(&RowWrite<R>::takes, id, node, top);
    top = b.push(top, {id, I, M, R::node ? held : nullptr});
  } else if constexpr (kind == WriteKind::nest) {
    using T = typename R::type;
    Pending* const first = b.inside(id, node, top);
    Pending* const own = b.nestBody(id, top);
    AstNode* const inner = b.wrapped(first, own, id);
    T* const made = b.out.createNode<T>(id);
    held = made;
    RowWrite<R>::put(b, made, {id, I, M, inner});
    if (own != top) Does::template fill<I>(b, held, own, top);
    top = first;
  }
}

// What the record of an element does: its actions `Is` of the rows,
// innermost first, by `Does::member` and `Does::fill`. The node it holds
// then waits for the record above: as `write` writes it, where given.
template <class Does, std::uint16_t... Is>
Pending* record(AstBuilder& b, NodeId id, const CstNode& node, Pending* top,
                DeferredWrite write) {
  AstNode* held = nullptr;
  using S = Steps<Does, Is...>;
  [&]<std::size_t... Ps>(std::index_sequence<Ps...>) {
    (apply<Does, Ps, Is...>(b, id, node, held, top), ...);
  }(std::make_index_sequence<sizeof...(Is)>{});
  if constexpr (S::plan.holds[S::count])
    top = b.push(top, {id, write.action, write.member, held});
  return top;
}

}  // namespace cursiv::engine
