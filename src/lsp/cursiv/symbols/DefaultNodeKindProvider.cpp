#include "cursiv/symbols/DefaultNodeKindProvider.hpp"

#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace cursiv {

lsp::SymbolKind DefaultNodeKindProvider::getSymbolKind(const AstNode&) const {
  return lsp::SymbolKind::Field;
}

lsp::CompletionItemKind DefaultNodeKindProvider::getCompletionItemKind(
    const AstNode&) const {
  return lsp::CompletionItemKind::Reference;
}

}  // namespace cursiv
