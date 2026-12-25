#pragma once

#include <cassert>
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
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/NameQuery.hpp"

// The local scopes of one document: what is visible from inside the tree,
// indexed by the container it is visible under.

namespace cursiv {

// Each container owns a slice of the document's declarations and name index.
// A Builder fills the arrays once, in declaration order within each scope.
class LocalSymbols {
  // Consecutive symbols of one container. Indexing links runs across parts.
  struct Run {
    const AstNode* container;
    std::uint32_t count = 0;
    const AstNodeDescription* from = nullptr;
    Run* next = nullptr;
  };
  // What one builder collected, in the order it was added.
  struct Part {
    std::vector<AstNodeDescription> entries;
    std::vector<Run> runs;
  };

  // One container's group: where it starts and how long it is.
  struct Group {
    const AstNode* container = nullptr;
    std::uint32_t begin = 0;
    std::uint32_t count = 0;

    // This scope's slice of the chains has two of them per declaration.
    [[nodiscard]] auto& chain(auto& chains, std::uint64_t hash) const noexcept {
      const std::uint64_t bits = static_cast<std::uint32_t>(hash);
      return chains[std::size_t{begin} * 2 + ((bits * count) >> 31u)];
    }
  };

 public:
  // Collects symbols on one thread. Symbols keep the order they are added in,
  // and an appended builder's come after.
  class Builder {
   public:
    // `container` is never null: the symbol is visible in its scope.
    void add(const AstNode* container, const AstNodeDescription& description) {
      assert(container != nullptr && "a local symbol needs a container");
      if (_open.runs.empty() || _open.runs.back().container != container)
        _open.runs.push_back({container});
      _open.entries.push_back(description);
      ++_open.runs.back().count;
    }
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
    const auto* scope = group(container);
    if (!scope) return true;
    for (auto i = scope->chain(_chains, query.hash); i != kNone; i = _next[i]) {
      const auto& entry = _entries[i];
      if (query.matches(entry.name) && !visit(entry)) return false;
    }
    return true;
  }

  // Visits the declarations of `container` spelled the same, two or more at a
  // time, each group in declaration order. The groups come in no given order.
  void visitHomonyms(
      const AstNode* container, const CancellationToken& token,
      FunctionRef<void(std::span<const AstNodeDescription* const>)> visit)
      const;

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

  struct Shortcuts {
    const Group* root = nullptr;
    NodeId lastNested = 0;
    std::uint64_t types = 0;
    // Only a walk past kStride builds the map of nearest holders.
    std::once_flag once;
    const AstNode* top = nullptr;
    std::unordered_map<const AstNode*, const AstNode*> holders;
  };

  [[nodiscard]] const Group* group(const AstNode* container) const noexcept {
    if (!_shortcuts) return nullptr;
    const auto* root = _shortcuts->root;
    if (root && root->container == container) return root;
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

  // A clear bit rules out every container of this node's type. The tags of a
  // language lie close together, so low address bits tell them apart.
  [[nodiscard]] static std::uint64_t typeBit(const AstNode* node) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(node->type);
    return std::uint64_t{1} << ((address >> 5u) & 63u);
  }

  void index(std::vector<Part> parts);

  // Grouped by container, each group in the order its symbols were added.
  std::vector<AstNodeDescription> _entries;
  // A lookup table by container.
  std::vector<Group> _groups;
  // The first declaration of each chain, then the next one of its chain.
  std::vector<std::uint32_t> _chains;
  std::vector<std::uint32_t> _next;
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
      _shortcuts->root->container->parent == document)
    return visit(_shortcuts->root->container);
  std::size_t depth = 0;
  for (const AstNode* at = from; at != nullptr && at != document;
       at = at->parent, ++depth) {
    if (depth >= kStride) [[unlikely]] {
      at = shortcut(at, document);
      if (!at) return false;
    }
    if ((_shortcuts->types & typeBit(at)) && visit(at)) return true;
  }
  return false;
}

}  // namespace cursiv
