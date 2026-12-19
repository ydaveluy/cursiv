#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/BlockArena.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/NameQuery.hpp"

// The local scopes of one document: what is visible from inside the tree,
// indexed by the container it is visible under.

namespace cursiv {

// Flat arrays for the whole document rather than a map per container: fewer
// allocations, and a working set that stays in cache. Built once by a
// `Builder`, then read only.
class LocalSymbols {
  // Consecutive symbols of one container, from `begin` in their part.
  struct Run {
    const AstNode* container;
    std::uint32_t begin;
  };
  // What one builder collected, in the order it was added.
  struct Part {
    std::vector<AstNodeDescription> entries;
    std::vector<Run> runs;
  };

 public:
  // Collects symbols on one thread. Symbols keep the order they are added in,
  // and an appended builder's come after.
  class Builder {
   public:
    // `container` is never null: the symbol is visible in its scope.
    void add(const AstNode* container, AstNodeDescription description);
    // `parts` joined, as text that lives as long as the table built from
    // this. Joining onto the text kept last extends it in place when it can,
    // so qualifying a name level by level stays linear.
    template <std::convertible_to<std::string_view>... Parts>
      requires(sizeof...(Parts) != 0)
    [[nodiscard]] std::string_view keepText(const Parts&... parts) {
      const std::string_view views[]{std::string_view(parts)...};
      return keepParts(views);
    }
    void append(Builder&& next);
    // A hint: the number of symbols to make room for.
    void reserve(std::size_t entries) { _open.entries.reserve(entries); }
    // Groups by container and indexes what was added, leaving the builder
    // empty.
    [[nodiscard]] LocalSymbols build();

   private:
    std::string_view keepParts(std::span<const std::string_view> parts);

    std::vector<Part> _parts;  // appended, before `_open`
    Part _open;
    std::vector<std::unique_ptr<detail::BlockArena>> _texts;
    detail::JoinedText _last;
  };

  // Visits homonyms in declaration order until the visitor returns false.
  template <class Visit>
  bool visitNamed(const AstNode* container, const NameQuery& query,
                  Visit&& visit) const {
    return firstNamed(container, query, [&](const auto& entry) {
             return !visit(entry);
           }) == nullptr;
  }

  // The first matching entry accepted by `take`, or null.
  template <class Take>
  [[nodiscard]] const AstNodeDescription* firstNamed(const AstNode* container,
                                                     const NameQuery& query,
                                                     Take&& take) const {
    if (!mayHold(container)) return nullptr;
    const auto key = nameKey(container, query.hash);
    for (auto i = _names[bucket(container, query.hash)].first; i != kNone;
         i = _names[i].next) {
      if (_names[i].key != key) continue;
      const auto& entry = _entries[i];
      if (query.matches(entry.name) && take(entry)) return &entry;
    }
    return nullptr;
  }

  // Everything bound to `container`, in the order it was written. Empty for
  // most nodes of most documents, so the walk up the ancestors skips rather
  // than allocates.
  [[nodiscard]] std::span<const AstNodeDescription> forContainer(
      const AstNode* container) const noexcept;

  // Visits enclosing scopes from the inside out until `visit` returns true.
  // Ancestors with no entries may be skipped.
  template <class Visit>
  bool walkScopes(const AstNode* from, const AstNode* document,
                  Visit&& visit) const;

  [[nodiscard]] bool empty() const noexcept { return _entries.empty(); }
  // The number of descriptions, not of containers.
  [[nodiscard]] std::size_t size() const noexcept { return _entries.size(); }

 private:
  static constexpr std::uint32_t kNone = ~std::uint32_t{0};
  // The levels a walk goes up one by one, and the depth spacing of shortcuts.
  static constexpr std::uint32_t kStride = 32;

  // One container's group: where it starts and how long it is.
  struct Group {
    const AstNode* container = nullptr;
    std::uint32_t begin = 0;
    std::uint32_t count = 0;
  };

  // Slot i holds the head of bucket i and the link for declaration i.
  struct NameSlot {
    std::uint32_t first = kNone;
    std::uint32_t next = kNone;
    std::uintptr_t key = 0;
  };

  // The low bits of an aligned scope address hold a name fingerprint.
  [[nodiscard]] static std::uintptr_t nameKey(const AstNode* container,
                                              std::uint64_t hash) noexcept {
    return reinterpret_cast<std::uintptr_t>(container) |
           (hash & (alignof(AstNode) - 1));
  }

  // Scale a 32-bit hash to the exact number of declarations.
  [[nodiscard]] std::uint32_t bucket(const AstNode* container,
                                     std::uint64_t hash) const noexcept {
    const std::uint64_t bits =
        static_cast<std::uint32_t>(hash ^ mix(container));
    return static_cast<std::uint32_t>((bits * _names.size()) >> 32u);
  }

  struct Shortcuts {
    const AstNode* root = nullptr;
    NodeId lastNested = 0;
    // Only a walk past kStride builds the map of nearest holders.
    std::once_flag once;
    const AstNode* top = nullptr;
    std::unordered_map<const AstNode*, const AstNode*> holders;
  };

  [[nodiscard]] const Group* group(const AstNode* container) const noexcept {
    if (!mayHold(container)) return nullptr;
    const auto mask = _groups.size() - 1;
    auto at = static_cast<std::size_t>(mix(container)) & mask;
    while (_groups[at].container != nullptr) {
      if (_groups[at].container == container) return &_groups[at];
      at = (at + 1) & mask;
    }
    return nullptr;
  }
  // Returns the node itself when there is no shortcut for this walk.
  [[nodiscard]] const AstNode* shortcut(const AstNode* node,
                                        const AstNode* document) const;

  // The high product bits spread aligned addresses across power-of-two tables.
  [[nodiscard]] static std::uint64_t mix(const void* p) noexcept {
    const std::uint64_t address = reinterpret_cast<std::uintptr_t>(p);
    return (address * 0x9e3779b97f4a7c15ull) >> 32u;
  }

  // Inline, and one bit: a walk passes several containers holding nothing for
  // each one that holds something, and this is all those levels pay. A clear
  // bit is a definite no; a set one is confirmed by the tables.
  [[nodiscard]] bool mayHold(const AstNode* container) const noexcept {
    const std::uint64_t* const held = _held.get();
    if (held == nullptr) return false;
    const std::size_t bit = heldBit(container, held[0]);
    return ((held[1 + (bit >> 6u)] >> (bit & 63u)) & 1u) != 0;
  }
  [[nodiscard]] static std::size_t heldBit(const AstNode* container,
                                           std::uint64_t mask) noexcept {
    return static_cast<std::size_t>(
        (reinterpret_cast<std::uintptr_t>(container) >> 4u) & mask);
  }

  void index(std::vector<Part> parts);

  // Grouped by container, each group in the order its symbols were added.
  std::vector<AstNodeDescription> _entries;
  // A lookup table by container.
  std::vector<Group> _groups;
  std::vector<NameSlot> _names;
  // The containers, one bit each by address, behind the mask that indexes
  // them: what `mayHold` reads. Null is an empty filter, which a moved-from
  // table is too.
  std::unique_ptr<std::uint64_t[]> _held;
  // Null for a table with no entry.
  std::unique_ptr<Shortcuts> _shortcuts;
  // The names the builders kept.
  std::vector<std::unique_ptr<detail::BlockArena>> _texts;
};

template <class Visit>
bool LocalSymbols::walkScopes(const AstNode* from, const AstNode* document,
                              Visit&& visit) const {
  if (!_shortcuts) return false;
  // In postorder, only the root can enclose a node past the last nested scope.
  if (from && from->cstNodeId > _shortcuts->lastNested &&
      from->cstNodeId != kNoNode && _shortcuts->root &&
      _shortcuts->root->parent == document)
    from = _shortcuts->root;
  std::size_t depth = 0;
  for (const AstNode* at = from; at != nullptr && at != document;
       at = at->parent, ++depth) {
    if (depth >= kStride) [[unlikely]] {
      at = shortcut(at, document);
      if (!at) return false;
    }
    if (visit(at)) return true;
  }
  return false;
}

}  // namespace cursiv
