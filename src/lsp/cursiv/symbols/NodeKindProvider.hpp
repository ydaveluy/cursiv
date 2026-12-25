// Which icon a declaration shows, as only the language knows.
#pragma once

#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace cursiv {

class NodeKindProvider {
 public:
  virtual ~NodeKindProvider() noexcept = default;

  [[nodiscard]] virtual lsp::SymbolKind getSymbolKind(
      const AstNode& node) const = 0;

  [[nodiscard]] virtual lsp::CompletionItemKind getCompletionItemKind(
      const AstNode& node) const = 0;
};

}  // namespace cursiv
