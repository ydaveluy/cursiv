#pragma once

#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/MultiRefItems.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/TypeName.hpp"
#include "cursiv/utils/typelist.hpp"

// The typed tree the builder makes from a CST. Every AST node derives from
// AstNode, which holds the parent link, the id of the CST node it was built
// from, and the member type aliases.

namespace cursiv {

// Defined after AstNode, which aliases them.
template <class... Ts>
struct reference;
template <class... Ts>
struct multi_reference;

struct AstNode;

// One resolved target and the range of its name in the source.
using ResolvedReferenceVisitor =
    FunctionRef<void(TextOffset, TextOffset, const AstNode&, bool multi)>;

namespace detail {
struct RefAccess;

inline constexpr std::ptrdiff_t kNoOffset =
    std::numeric_limits<std::ptrdiff_t>::max();
}  // namespace detail

// The runtime identity of one AST class, which is its address: one inline
// variable per class. Never copy a tag or compare tags by value. A tag lists
// the transitive closure of its bases, so a subtype test needs no grammar.
struct AstTypeTag {
  // First, as a subtype test reads only these fields: every class this one
  // derives from, transitively, itself excluded.
  std::uint32_t baseCount = 0;
  // Whether this class or one of `bases` has several direct bases.
  bool severalBases = false;
  const AstTypeTag* const* bases = nullptr;
  // For a class reaching `AstNode` through a virtual base: the offset of each
  // of `bases` from a node's `AstNode`, then the class's own, set by the first
  // node created. Null for any other class.
  std::ptrdiff_t* offsets = nullptr;

  // The exact test first: it is what most callers ask. With one direct base at
  // each level, `other` can stand at one place only, which its own `baseCount`
  // gives. `other` is never null.
  [[nodiscard]] constexpr bool derivesFrom(
      const AstTypeTag* other) const noexcept {
    if (other == this) return true;
    if (other->baseCount >= baseCount) return false;
    if (bases[baseCount - 1 - other->baseCount] == other) return true;
    if (severalBases)
      for (std::uint32_t at = 0; at < baseCount; ++at)
        if (bases[at] == other) return true;
    return false;
  }

  std::string_view name;
  // The declared `name` text member of a node, read without the grammar.
  // Null for a class that declares none.
  std::string_view (*readName)(const AstNode&) noexcept = nullptr;
  // A single direct base starts the closure. Multiple direct bases follow it in
  // declaration order.
  std::uint32_t directBaseCount = 0;
  [[nodiscard]] constexpr std::span<const AstTypeTag* const> directBases()
      const noexcept {
    return {directBaseCount > 1 ? bases + baseCount : bases, directBaseCount};
  }
};

namespace detail {
// A node from its `AstNode`, once the caller has proved its class, for the
// paths that build and read a tree. A `static_cast` cannot leave a virtual
// base.
template <class T>
[[nodiscard]] constexpr T* ast_cast_unchecked(
    std::conditional_t<std::is_const_v<T>, const AstNode*, AstNode*>
        node) noexcept;

// A member called `name`, and plain text: a node, a reference or a list that
// happens to share the word is not a name.
template <class T>
concept has_name_member = requires(const T& t) {
  requires std::same_as<decltype((t.name)), const std::string_view&> ||
               std::same_as<decltype((t.name)), const std::string&>;
};

template <class T>
consteval std::string_view (*name_reader() noexcept)(const AstNode&) noexcept {
  if constexpr (has_name_member<T>)
    return +[](const AstNode& n) noexcept -> std::string_view {
      return ast_cast_unchecked<const T>(std::addressof(n))->name;
    };
  else
    return nullptr;
}

// Whether a `static_cast` comes back down from an `AstNode` to a `T`: not
// through a virtual base.
template <class T>
concept plain_node = requires(AstNode* node) { static_cast<T*>(node); };

template <class T>
consteval std::ptrdiff_t* offsets_of() noexcept;

// Defined below: the tag's initializer names it and its definition names tags.
// As templates, both are instantiated only once each is complete.
template <class T>
struct bases_of;
}  // namespace detail

// The name comes from a __PRETTY_FUNCTION__ split, so no reflection is needed.
template <class T>
inline constexpr AstTypeTag kAstTypeTag{
    static_cast<std::uint32_t>(detail::bases_of<T>::kCount),
    detail::bases_of<T>::kSeveral,
    detail::bases_of<T>::kTags.data(),
    detail::offsets_of<T>(),
    detail::type_name<T>(),
    detail::name_reader<T>(),
    detail::bases_of<T>::directCount};

namespace detail {

// `Extends<Bs...>` states the direct bases; the closure is each of them and
// its own closure, deduplicated.
template <class T>
struct base_closure {
  using direct = TypeList<>;
  using type = direct;
};
template <class T>
  requires requires { typename T::AstBases; }
struct base_closure<T> {
  using direct = typename T::AstBases;
  static consteval auto closure() {
    return []<class... Bs>(TypeList<Bs...>) consteval {
      return dedupe_t<tl_cat_t<
          tl_cat_t<TypeList<Bs>, typename base_closure<Bs>::type>...>>{};
    }(direct{});
  }
  using type = decltype(closure());
};

template <class T>
struct bases_of {
  static_assert(
      requires { sizeof(T); },
      "kAstTypeTag<T> needs the definition of T: include the header "
      "that defines the class");
  using types = typename base_closure<T>::type;
  static constexpr std::uint32_t directCount =
      tl_size<typename base_closure<T>::direct>::value;
  static constexpr std::size_t kCount = tl_size<types>::value;
  static constexpr bool kSeveral = []<class... Bs>(TypeList<Bs...>) {
    return directCount > 1 || (... || (bases_of<Bs>::directCount > 1));
  }(types{});
  static constexpr auto kTags =
      []<class... Bs>(TypeList<Bs...>) consteval {
        return std::array<const AstTypeTag*,
                          sizeof...(Bs) == 0 ? 1 : sizeof...(Bs)>{
            &kAstTypeTag<Bs>...};
      }(cond_t<(directCount > 1),
               tl_cat_t<types, typename base_closure<T>::direct>, types>{});
  // One per base, then the class's own start.
  static inline constinit std::array<std::ptrdiff_t, kCount + 1> offsets = [] {
    std::array<std::ptrdiff_t, kCount + 1> out{};
    out.fill(kNoOffset);
    return out;
  }();
};

}  // namespace detail

struct Document;

struct AstNode {
  AstNode() = default;
  // A node is one place in one tree, so it is never copied: its arena or
  // `AstReflection::createNode` makes it.
  AstNode(const AstNode&) = delete;
  AstNode& operator=(const AstNode&) = delete;
  virtual ~AstNode() = default;

  AstNode* parent = nullptr;
  // Written at construction, so identity survives a detached tree and a node
  // built by hand.
  const AstTypeTag* type = nullptr;
  // An id, `kNoNode` for a node built by hand. Last, so a derived class's
  // first small member may fill its tail padding. Unchanged once the tree is
  // built: the node list is sorted and searched by it.
  NodeId cstNodeId = kNoNode;

  // The document this node belongs to, null when it is detached or built by
  // hand: the root's parent. Defined in `workspace/Document.cpp`.
  [[nodiscard]] const Document* getDocument() const noexcept;

  // Plain C++: a member owns what it holds. `string_view` is the first choice
  // for text, and costs nothing; `string` holds what a converter built.
  template <class T>
  using vector = std::vector<T>;
  using string = std::string;
  using string_view = std::string_view;
  template <class T>
  using optional = std::optional<T>;
  template <class... Ts>
  using variant = std::variant<Ts...>;
  using boolean = bool;
  using int8 = std::int8_t;
  using uint8 = std::uint8_t;
  using int16 = std::int16_t;
  using uint16 = std::uint16_t;
  using int32 = std::int32_t;
  using uint32 = std::uint32_t;
  using int64 = std::int64_t;
  using uint64 = std::uint64_t;
  using float32 = float;
  using float64 = double;
  // So derived nodes write `reference<...>` unqualified.
  template <class... Ts>
  using reference = cursiv::reference<Ts...>;
  template <class... Ts>
  using multi_reference = cursiv::multi_reference<Ts...>;
};

// A node's own fields, read past a property of the same name: a grammar may
// call a property `parent`, `type` or `cstNodeId`.
[[nodiscard]] constexpr AstNode* parentOf(const AstNode& node) noexcept {
  return node.parent;
}
[[nodiscard]] constexpr const AstTypeTag* typeOf(const AstNode& node) noexcept {
  return node.type;
}
[[nodiscard]] constexpr NodeId cstNodeIdOf(const AstNode& node) noexcept {
  return node.cstNodeId;
}

// The root of the tree `node` is in: the node whose parent is its document,
// or that has no parent. Defined in `workspace/Document.cpp`.
[[nodiscard]] const AstNode& rootOf(const AstNode& node) noexcept;

// Every node pays for the base, so its size is checked.
static_assert(sizeof(void*) != 8 || sizeof(AstNode) == 32);

// A node declares its base, because C++ cannot be asked for one: the deduced
// type of an alternation is the most derived base its branches share.
template <class... Bs>
struct Extends : Bs... {
  using AstBases = TypeList<Bs...>;
};

// The same, for a base two paths will share: each path must say so, and the
// shared class is then one subobject, so `Extends<Left, Right>` over two nodes
// is one node. Only the classes declared this way pay for it.
template <class... Bs>
struct VirtualExtends : virtual Bs... {
  using AstBases = TypeList<Bs...>;
};

namespace detail {
template <class T>
consteval std::ptrdiff_t* offsets_of() noexcept {
  if constexpr (plain_node<T>)
    return nullptr;
  else
    return bases_of<T>::offsets.data();
}

inline const char* node_address(const AstNode* node) noexcept {
  return reinterpret_cast<const char*>(node);
}

// The offset of every base of `T`, measured on a real node, in the order of
// its tag's bases.
template <class T>
void state_offsets(const T& node, std::ptrdiff_t* out) noexcept {
  [&]<class... Bs>(TypeList<Bs...>) {
    std::size_t at = 0;
    ((std::atomic_ref<std::ptrdiff_t>(out[at++]).store(
         reinterpret_cast<const char*>(static_cast<const Bs*>(&node)) -
             node_address(&node),
         std::memory_order_relaxed)),
     ...);
  }(typename bases_of<T>::types{});
}

// Sets the type tag of a new node of class `T`: a base constructor cannot name
// the class being built.
template <class T>
AstNode* set_type_tag(T& node) noexcept {
  static_assert(std::is_base_of_v<AstNode, T>,
                "an AST node type must derive from cursiv::AstNode");
  AstNode* const base = &node;
  base->type = &kAstTypeTag<T>;
  if constexpr (!plain_node<T>) {
    auto* const offsets = bases_of<T>::offsets.data();
    std::atomic_ref<std::ptrdiff_t> own(offsets[bases_of<T>::kCount]);
    // Released last, acquired here: a thread that sees the class's own offset
    // sees its bases' too, whichever thread set them.
    if (own.load(std::memory_order_acquire) == kNoOffset) {
      state_offsets(node, offsets);
      own.store(reinterpret_cast<const char*>(&node) - node_address(base),
                std::memory_order_release);
    }
  }
  return base;
}

template <class T>
constexpr T* ast_cast_unchecked(
    std::conditional_t<std::is_const_v<T>, const AstNode*, AstNode*>
        node) noexcept {
  if constexpr (plain_node<std::remove_cv_t<T>>) {
    assert(node == nullptr || node->type == nullptr ||
           node->type->derivesFrom(&kAstTypeTag<std::remove_cv_t<T>>));
    return static_cast<T*>(node);
  } else {
    // Through a virtual base: the tag's offsets give the address.
    using Bare = std::remove_cv_t<T>;
    if (node == nullptr) return nullptr;
    const AstTypeTag* const tag = node->type;
    // No tag: fall back to `dynamic_cast`.
    if (tag == nullptr) return dynamic_cast<T*>(node);
    std::uint32_t at = tag->baseCount;
    if (tag != &kAstTypeTag<Bare>) {
      at = 0;
      while (at != tag->baseCount && tag->bases[at] != &kAstTypeTag<Bare>) ++at;
      if (at == tag->baseCount) return nullptr;
    }
    const std::ptrdiff_t offset =
        std::atomic_ref<std::ptrdiff_t>(tag->offsets[at])
            .load(std::memory_order_relaxed);
    // A tag set by hand, on a class whose offsets no node has set yet.
    if (offset == kNoOffset) [[unlikely]]
      return dynamic_cast<T*>(node);
    using Byte = std::conditional_t<std::is_const_v<T>, const char, char>;
    return reinterpret_cast<T*>(reinterpret_cast<Byte*>(node) + offset);
  }
}
}  // namespace detail

// Errors are contiguous and last, so `hasError` is one comparison. The message
// is built on demand by `Linker::buildErrorMessage`.
enum class RefState : std::uint8_t {
  Unresolved,
  Resolving,
  Resolved,
  ErrorNotFound,
  ErrorCycle,
  // The lookup itself failed: a provider threw while resolving.
  ErrorThrown
};

constexpr bool hasError(RefState s) { return s >= RefState::ErrorNotFound; }

enum class LinkingErrorKind : std::uint8_t {
  NotFound = static_cast<std::uint8_t>(RefState::ErrorNotFound),
  Cycle = static_cast<std::uint8_t>(RefState::ErrorCycle),
  Thrown = static_cast<std::uint8_t>(RefState::ErrorThrown)
};

namespace detail {

// Resolution re-enters this protocol when a scope provider reads
// references. A read that would wait on its own thread, or on a thread that
// waits on it, answers `ErrorCycle`.
struct RefResolver {
  virtual ~RefResolver() noexcept = default;
  // Write the target and branch or fill the overload set in declaration
  // order. The caller publishes the returned state. Only a cancellation is
  // thrown: a provider that throws is the answer `ErrorThrown`.
  [[nodiscard]] virtual RefState resolve(const RefAccess& ref) const = 0;
};

// Private control value: readers wait for this computation. A publisher that
// sees it wakes them under the wait coordinator's lock. No owner or mutex is
// stored in the reference itself.
inline constexpr RefState kRefObserved = static_cast<RefState>(0x81);
constexpr bool ref_running(RefState state) noexcept {
  return state == RefState::Resolving || state == kRefObserved;
}
constexpr RefState public_ref_state(RefState state) noexcept {
  return static_cast<RefState>(static_cast<std::uint8_t>(state) & 0x7f);
}

inline constexpr std::uint8_t kNoBranch = 0xFF;

// First declared branch matching a requested class or one of its bases.
template <class Matches, class... Ts>
inline constexpr std::uint8_t branch_index = [] {
  constexpr bool matches[] = {tl_has<Ts, Matches>::value...};
  for (std::size_t i = 0; i < sizeof...(Ts); ++i)
    if (matches[i]) return static_cast<std::uint8_t>(i);
  return kNoBranch;
}();

// An rvalue that owns the bytes a view would alias: `r.bind(id,
// std::string())` would keep a view of memory gone at the end of the
// statement.
template <class S>
concept owning_text_rvalue =
    !std::is_reference_v<S> && std::is_convertible_v<S, std::string_view> &&
    !std::is_same_v<std::remove_cv_t<S>, std::string_view> &&
    !std::is_pointer_v<std::decay_t<S>> && !std::is_array_v<S>;

// The refusal of an owning temporary, where only a view is kept: a
// static_assert, since g++ drops the reason of a `= delete("...")` across a
// module boundary.
template <class S>
void refuse_owning_bind() {
  static_assert(
      dependent_false<S>,
      "this name is a temporary that owns its text and is destroyed at the "
      "end of the expression, but what receives it keeps only a view of it. "
      "Bind text that lives as long as the tree: a slice of the parsed "
      "document, or text the document keeps (`document.keepText(text)`)");
}

// All target types share the same binding and publication protocol.
struct RefAccess {
  const RefResolver* resolver = nullptr;
  // Where the name is written, at the offsets of the text the parse read.
  TextRange span;
  std::uint32_t handle = 0;
  mutable RefState state = RefState::Unresolved;
  mutable std::uint8_t which = 0;

  [[nodiscard]] std::string_view text() const noexcept;
  [[nodiscard]] bool isMulti() const noexcept { return _multi; }

  static RefAccess& of(auto& ref) noexcept { return ref; }
  static const RefAccess& of(const auto& ref) noexcept { return ref; }

  [[nodiscard]] AstNode*& node() const noexcept;
  [[nodiscard]] MultiRefItems& items() const noexcept;

  [[nodiscard]] RefState load() const noexcept {
    return std::atomic_ref(state).load(std::memory_order_acquire);
  }

  [[nodiscard]] RefState resolve() const {
    const auto current = load();
    if (current == RefState::Resolved) return current;
    if (resolver && (current == RefState::Unresolved || ref_running(current)))
      return resolve_slow();
    return public_ref_state(current);
  }

  void clear() const noexcept {
    if (_multi) {
      items().clear();
    } else {
      node() = nullptr;
      which = 0;
    }
  }

  static void bind(auto& ref, TextRange span, std::string_view text) {
    if constexpr (std::is_same_v<decltype(ref.value), MultiRefItems>)
      ref.value.clear();
    ref.span = span;
    ref.refText = text;
    ref.state = RefState::Unresolved;
  }

 protected:
  explicit RefAccess(bool multi) noexcept : _multi(multi) {}
  RefAccess(RefAccess&&) noexcept = default;
  RefAccess& operator=(RefAccess&&) noexcept = default;

 private:
  bool _multi;
  RefState resolve_slow() const;
};

// Keep the public projections accessible through pointers to members.
struct RefBase : private RefAccess {
  friend struct RefAccess;
  std::string_view refText;

  [[nodiscard]] RefState resolve() const { return RefAccess::resolve(); }

 protected:
  using RefAccess::RefAccess;
  using RefAccess::which;
  RefBase(RefBase&&) noexcept = default;
  RefBase& operator=(RefBase&&) noexcept = default;
};

inline std::string_view RefAccess::text() const noexcept {
  return static_cast<const RefBase&>(*this).refText;
}

template <class Target>
struct RefStorage : RefBase {
  friend struct detail::RefAccess;

 protected:
  RefStorage() noexcept : RefBase(std::is_same_v<Target, MultiRefItems>) {}
  RefStorage(RefStorage&&) noexcept = default;
  RefStorage& operator=(RefStorage&&) noexcept = default;
  mutable Target value{};
};

using SingleRef = RefStorage<AstNode*>;
using MultiRef = RefStorage<MultiRefItems>;

inline AstNode*& RefAccess::node() const noexcept {
  assert(!_multi);
  return static_cast<const SingleRef&>(*this).value;
}

inline MultiRefItems& RefAccess::items() const noexcept {
  assert(_multi);
  return static_cast<const MultiRef&>(*this).value;
}

}  // namespace detail

// A reference is one site in one tree. Its text lives with the parse
// result. Reading resolves it on demand unless the tree was built by hand.
template <class... Ts>
struct reference : detail::SingleRef {
  reference() noexcept = default;
  static_assert(sizeof...(Ts) >= 1);
  static_assert(sizeof...(Ts) <= 255,
                "a reference has at most 255 candidate types");

  // The node it resolves to, whichever candidate that is; null until it does.
  [[nodiscard]] AstNode* target() const {
    return resolve() == RefState::Resolved ? value : nullptr;
  }

  // One candidate needs no type argument.
  detail::pack_at_t<0, Ts...>* get() const
    requires(sizeof...(Ts) == 1)
  {
    return resolve() == RefState::Resolved
               ? detail::ast_cast_unchecked<detail::pack_at_t<0, Ts...>>(value)
               : nullptr;
  }

  template <class T>
    requires((std::is_same_v<T, Ts> || ...))
  T* get() const {
    if (resolve() != RefState::Resolved) return nullptr;
    constexpr std::uint8_t idx = detail::branch_index<TypeList<T>, Ts...>;
    return which == idx ? detail::ast_cast_unchecked<T>(value) : nullptr;
  }

  // Offered only for a single candidate; with a pack the caller names the
  // branch through `get<T>()`.
  detail::pack_at_t<0, Ts...>* operator->() const
    requires(sizeof...(Ts) == 1)
  {
    return get();
  }
  detail::pack_at_t<0, Ts...>& operator*() const
    requires(sizeof...(Ts) == 1)
  {
    return *get();
  }
  explicit operator bool() const { return resolve() == RefState::Resolved; }
};

// One name resolving to several targets in declaration order.
template <class... Ts>
struct multi_reference : detail::MultiRef {
  multi_reference() noexcept = default;
  static_assert(sizeof...(Ts) >= 1);
  static_assert(sizeof...(Ts) <= 255,
                "a reference has at most 255 candidate types");

  // Read items only after acquiring a published result. A cycle or a
  // hand-built unresolved reference has no readable overload set.
  std::size_t size() const {
    return resolve() == RefState::Resolved ? value.size() : 0u;
  }
  bool empty() const { return size() == 0; }

  detail::pack_at_t<0, Ts...>* get(std::size_t i) const
    requires(sizeof...(Ts) == 1)
  {
    if (resolve() != RefState::Resolved || i >= value.size()) return nullptr;
    return detail::ast_cast_unchecked<detail::pack_at_t<0, Ts...>>(
        value[i].target);
  }

  // The i-th target if it is a T, as `reference::get<T>` answers.
  template <class T>
    requires((std::is_same_v<T, Ts> || ...))
  T* get(std::size_t i) const {
    if (resolve() != RefState::Resolved || i >= value.size()) return nullptr;
    constexpr std::uint8_t idx = detail::branch_index<TypeList<T>, Ts...>;
    return value[i].which == idx
               ? detail::ast_cast_unchecked<T>(value[i].target)
               : nullptr;
  }
};

// Keep the reference layout compact.
namespace detail {
struct ref_size_probe : AstNode {};
static_assert(sizeof(void*) != 8 || sizeof(reference<ref_size_probe>) == 48);
static_assert(sizeof(void*) != 8 ||
              sizeof(multi_reference<ref_size_probe>) == 64);

// The linker's work list entry. Never a direct pointer to the reference object:
// a vector<reference<T>> relocates its elements as it grows, while the owner
// stays where it was made and the indices are frozen when the build ends.
struct RefHandle {
  // Null for a site pruned from the tree: the entry stays so ranks hold.
  AstNode* owner;
  std::uint16_t field;   // index into the grammar's field registry
  std::uint16_t action;  // identifies the writing site within the grammar
  std::uint32_t index;   // position when the member is a vector of refs
};
static_assert(sizeof(void*) != 8 || sizeof(RefHandle) == 16);

}  // namespace detail

// The node as a `T` when its class is T or a subtype, else null.
// `AstReflection::getAllSubTypes` lists the subtypes.
template <class T>
[[nodiscard]] constexpr const T* ast_cast(const AstNode* node) noexcept {
  return node != nullptr && node->type != nullptr &&
                 node->type->derivesFrom(&kAstTypeTag<std::remove_cv_t<T>>)
             ? detail::ast_cast_unchecked<const T>(node)
             : nullptr;
}

using AstNodePtr = std::unique_ptr<AstNode>;

namespace detail {
// A new `T`, outside any tree's arena: its members at their defaults, its
// parent null. Public code calls `AstReflection::createNode`.
template <class T>
[[nodiscard]] AstNodePtr new_ast_node() {
  auto node = std::make_unique<T>();
  set_type_tag(*node);
  return node;
}
}  // namespace detail

}  // namespace cursiv
