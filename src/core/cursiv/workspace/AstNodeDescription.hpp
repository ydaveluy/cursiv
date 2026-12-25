#pragma once

#include <string_view>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/workspace/DocumentId.hpp"

// A symbol's name, type and node, as a scope or the index stores it. An entry
// stands until its document is parsed again or removed; `(documentId,
// symbolId)` survives a rebuild.

namespace cursiv {

struct AstNodeDescription {
  // A view into the parse result: the document's text, or a node's `string`.
  // Every route that frees a parse purges the index rows first.
  std::string_view name;
  // The type of `node`. Scopes and the linker use its tag to match a
  // reference without reading the node.
  const AstTypeTag* type = nullptr;

  DocumentId documentId = kNoDocument;
  // The CST node the AST node was built from, found again after a rebuild. Two
  // nodes built on one record share it; `node` tells them apart.
  NodeId symbolId = kNoNode;

  // Never null in an entry the framework makes. Not const: the linker binds
  // references to it, and a description without one resolves nothing.
  AstNode* node = nullptr;
};

// `node`, of the document `document`, under `name`: a view, so text that lives
// as long as the tree, such as what `Document::keepText` returns.
[[nodiscard]] inline AstNodeDescription describe(AstNode& node,
                                                 std::string_view name,
                                                 DocumentId document) noexcept {
  return {name, node.type, document, node.cstNodeId, &node};
}
// Refuses a temporary that owns its text.
template <detail::owning_text_rvalue S>
AstNodeDescription describe(AstNode&, S&&, DocumentId) {
  detail::refuse_owning_bind<S>();
  return {};
}

}  // namespace cursiv
