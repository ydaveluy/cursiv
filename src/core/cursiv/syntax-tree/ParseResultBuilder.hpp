// How the result of a parse is built over its tree, and the only writer of
// one: the nodes, the text conversions keep, the references and the
// diagnostics. The result is the caller's, and outlives the builder.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/AstBuildError.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/BlockArena.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv {

class ParseResultBuilder {
 public:
  // Builds `out`, a result that holds its tree and nothing else yet, for a
  // language whose AST `meta` describes. Its diagnostics start as the repairs
  // the parse made.
  ParseResultBuilder(ParseResult& out, const detail::AstMetaData& meta);
  ParseResultBuilder(const ParseResultBuilder&) = delete;
  ParseResultBuilder& operator=(const ParseResultBuilder&) = delete;

  [[nodiscard]] const Cst& cst() const noexcept { return _tree.cst; }

  // Room for this many nodes and references.
  void reserve(std::size_t nodes, std::size_t references);

  // A new node of `T` for record `id`, on the result's list.
  template <class T>
  T* createNode(NodeId id) {
    auto& nodes = _tree.nodes;
    T* const node = _tree.pool()->make<T>();
    detail::set_type_tag(*node);
    node->AstNode::cstNodeId = id;
    holdsNode(id, true);
    if (nodes.size() == nodes.capacity()) [[unlikely]]
      more(node);
    else
      CURSIV_INLINE_CALLS nodes.push_back(node);
    return node;
  }
  // `node` spans record `id` from now on, a later one than its own.
  void moveNode(AstNode& node, NodeId id, bool filled = false) {
    if (node.cstNodeId == id) return;
    if (filled) _tree.origins.push_back({node.cstNodeId, &node});
    if (&node != _tree.nodes.back()) _unsorted = true;
    holdsNode(node.cstNodeId, false);
    holdsNode(id, true);
    _resync = true;
    node.cstNodeId = id;
  }
  // A member of `parent` took `child`.
  CURSIV_ALWAYS_INLINE void attach(AstNode& child, AstNode& parent) noexcept {
    child.parent = &parent;
    ++_attached;
  }

  // `parts` joined, as text that lives as long as the tree, which `last`
  // then holds: grown in place from `last` where that is one of them.
  using Joined = detail::JoinedText;
  [[nodiscard]] std::string_view keepText(
      std::span<const std::string_view> parts, Joined* last = nullptr) const {
    return detail::keepJoined(*_tree.pool(), parts, last);
  }

  // The handle identifies the writing site even if a list moves the slot.
  template <class Slot>
  CURSIV_ALWAYS_INLINE void bindReference(Slot& slot, detail::RefHandle site,
                                          TextRange span,
                                          std::string_view name) {
    detail::RefAccess::bind(slot, span, name);
    auto& ref = detail::RefAccess::of(slot);
    ref.resolver = _resolver;
    ref.handle = static_cast<std::uint32_t>(_handles->size());
    _handles->push_back(site);
  }

  void report(ParseDiagnostic diagnostic) {
    _out.diagnostics.push_back(std::move(diagnostic));
  }

  // Ends the result, `root` its value: the nodes no member ties to it are
  // destroyed, and the list is in record order.
  void finish(AstNode* root, AstBuildError error);

 private:
  // Grows the list to take `node`, which is destroyed where that throws.
  CURSIV_NOINLINE void more(AstNode* node);
  // Marks record `id`; a node made by hand may have no record.
  void holdsNode(NodeId id, bool value) {
    auto& records = CstBuilder(_tree.cst).stream();
    if (id < records.records()) records.at(id).setHoldsNode(value);
  }
  void prune(AstNode* root);

  ParseResult& _out;
  ParseResult::Tree& _tree;
  // What answers the references and lists them: null for a language with no
  // reference member.
  const detail::RefResolver* _resolver = nullptr;
  std::vector<detail::RefHandle>* _handles = nullptr;
  // Nodes a member took.
  std::size_t _attached = 0;
  // A node took a later record while others were listed after it.
  bool _unsorted = false;
  // A node left its record, which another node may still hold.
  bool _resync = false;
};

}  // namespace cursiv
