// How the result of a parse is built over its tree, and the only writer of
// one: the nodes, the text conversions keep, the references and the
// diagnostics. The result is the caller's, and outlives the builder.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/BlockArena.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/Append.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv {

class ParseResultBuilder {
 public:
  // Builds `out`, a result that holds its tree and nothing else yet, for a
  // language whose AST `meta` describes. Its diagnostics start as the repairs
  // the parse made.
  ParseResultBuilder(ParseResult& out, const detail::AstMetaData& meta);
  ~ParseResultBuilder() { room(made()); }
  ParseResultBuilder(const ParseResultBuilder&) = delete;
  ParseResultBuilder& operator=(const ParseResultBuilder&) = delete;

  [[nodiscard]] const Cst& cst() const noexcept { return _tree.cst; }

  // Room on the list for `nodes` nodes in all.
  void reserve(std::size_t nodes) { room(std::max(nodes, made())); }

  // A new node of `T` for record `id`, on the result's list.
  template <class T>
  T* createNode(NodeId id) {
    if (_next == _end) [[unlikely]]
      room(2 * _tree.nodes.size() + 16);
    T* const node = _tree.pool.make<T>();
    detail::set_type_tag(*node);
    node->AstNode::cstNodeId = id;
    if (id < _last) [[unlikely]]
      _recheck = true;
    _last = id;
    *_next++ = node;
    holdsNode(id, true);
    return node;
  }
  // `node` spans record `id` from now on, a later one than its own.
  void moveNode(AstNode& node, NodeId id, bool filled = false) {
    if (node.cstNodeId == id) return;
    if (filled) _tree.origins.push_back({node.cstNodeId, &node});
    // Another node may stand for the record this one leaves.
    if (node.parent || &node != _next[-1] ||
        (made() > 1 && _next[-2]->cstNodeId == node.cstNodeId))
      _recheck = true;
    holdsNode(node.cstNodeId, false);
    holdsNode(id, true);
    _last = std::max(_last, id);
    node.cstNodeId = id;
  }
  CURSIV_ALWAYS_INLINE void attach(AstNode& child, AstNode& parent) noexcept {
    child.parent = &parent;
    ++_attached;
  }

  // `parts` joined, as text that lives as long as the tree, which `last`
  // then holds: grown in place from `last` where that is one of them.
  using Joined = detail::JoinedText;
  [[nodiscard]] std::string_view keepText(
      std::span<const std::string_view> parts, Joined* last = nullptr) const {
    return detail::keepJoined(_tree.pool, parts, last);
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
    detail::append(*_handles, site);
  }

  void report(ParseDiagnostic diagnostic) {
    _out.diagnostics.push_back(std::move(diagnostic));
  }

  // Ends the result, `root` its value: the nodes no member ties to it are
  // destroyed, and the list is in record order.
  void finish(AstNode* root);

 private:
  // Makes the list `nodes` long, those past the made ones yet to be written.
  // With none past them it keeps little spare room.
  CURSIV_NOINLINE void room(std::size_t nodes);
  // How many nodes were made.
  [[nodiscard]] std::size_t made() const noexcept {
    return static_cast<std::size_t>(_next - _tree.nodes.data());
  }
  // Marks record `id`; a node made by hand may have no record.
  CURSIV_ALWAYS_INLINE void holdsNode(NodeId id, bool value) noexcept {
    if (id < _records.size()) _records[id].setHoldsNode(value);
  }
  void prune(AstNode* root);

  ParseResult& _out;
  ParseResult::Tree& _tree;
  // What answers the references and lists them: null for a language with no
  // reference member.
  const detail::RefResolver* _resolver = nullptr;
  std::vector<detail::RefHandle>* _handles = nullptr;
  const std::span<CstNode> _records;
  // Where the next node goes on the list, and the list's end.
  AstNode** _next = _tree.nodes.data();
  AstNode** _end = _next;
  // The latest record a node stands for.
  NodeId _last = 0;
  // Nodes a member took.
  std::size_t _attached = 0;
  // Marks or record order may need restoring at the end.
  bool _recheck = false;
};

}  // namespace cursiv
