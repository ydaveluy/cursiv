#pragma once

#include <optional>
#include <string_view>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/utils/Cancellation.hpp"

// The name of a node, and where it is written. `getName` does not read the
// CST, so indexing stays cheap; only a caller that needs the range pays for the
// CST lookup.

namespace cursiv {

struct Document;

// Whether the class of `node` has a text member called `name`.
[[nodiscard]] constexpr bool isNamed(const AstNode& node) noexcept {
  return node.type != nullptr && node.type->readName != nullptr;
}

class NameProvider {
 public:
  virtual ~NameProvider() noexcept = default;

  // Absent when the node declares no name. The view points into the node or
  // the document.
  [[nodiscard]] virtual std::optional<std::string_view> getName(
      const AstNode& node) const = 0;

  // Where the name is written, inside the node's own record; absent when it has
  // no source range. `document` holds the tree the node's `cstNodeId` indexes;
  // null means the node's own document.
  [[nodiscard]] virtual CstNodeView getNameNode(
      const AstNode& node, const Document* document = nullptr,
      const CancellationToken& token = kNoCancel) const = 0;
};

}  // namespace cursiv
