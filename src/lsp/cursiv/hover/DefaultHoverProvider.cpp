#include "cursiv/hover/DefaultHoverProvider.hpp"

#include <lsp/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/documentation/DocumentationProvider.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

namespace {

// A gap between leaves, or text outside the entry, has no record.
[[nodiscard]] NodeId leaf_at(const Cst& cst, TextOffset offset) {
  if (!cst.hasEntry()) return kNoNode;
  if (const CstNode& entry = cst[cst.entryRoot()];
      offset < entry.begin || offset >= entry.end)
    return kNoNode;
  const NodeId after = cst.leafAfter(offset);
  if (after == cst.size()) return kNoNode;
  return cst[after].begin <= offset ? after : kNoNode;
}

}  // namespace

std::optional<lsp::Hover> DefaultHoverProvider::getHoverContent(
    const Document& document, lsp::Position position,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!document.hasAst()) return std::nullopt;

  const TextOffset offset =
      document.textDocument().offsetAt(fromLsp(position), token);
  // Last, not first: a keyword is a legal name, and a name's declaration
  // answers first. Only a literal leaf answers, never a name spelled like one.
  const auto keywordHover = [&]() -> std::optional<lsp::Hover> {
    const Cst& cst = document.parseResult.cst();
    // A CST span is half-open: a click at a keyword's very end falls one past
    // it.
    NodeId leaf = leaf_at(cst, offset);
    if (leaf == kNoNode && offset > 0) leaf = leaf_at(cst, offset - 1);
    if (leaf == kNoNode) return std::nullopt;
    const Grammar& grammar = services.parser->getGrammar();
    if (!grammar.recordIsLiteral(cst[leaf])) return std::nullopt;
    std::string_view doc = grammar.recordDoc(cst[leaf]);
    if (doc.empty()) doc = grammar.spellingDoc(cst.spelling(leaf));
    if (doc.empty()) return std::nullopt;
    const CstNode& node = cst[leaf];
    lsp::Hover hover;
    lsp::MarkupContent content;
    content.kind = lsp::MarkupKindEnum(lsp::MarkupKind::Markdown);
    content.value = std::string(doc);
    hover.contents = std::move(content);
    hover.range =
        toLsp(document.textDocument().rangeAt(node.begin, node.end, token));
    return hover;
  };

  // A name under the caret means the declaration it denotes; its prose comes
  // from the declaring language's `DocumentationProvider`.
  const Declaration found =
      services.references->findDeclarations(document, offset, token);
  if (!found) return keywordHover();

  // Every target contributes its prose, the pieces joined with a space.
  std::string joined;
  for (const AstNode* target : found.targets) {
    throwIfCancelled(token);
    const Document* targetDocument = target->getDocument();
    if (targetDocument == nullptr) continue;
    const CoreServices* language = targetDocument->language;
    if (language == nullptr) continue;
    if (std::optional<std::string> prose =
            language->documentationProvider->getDocumentation(*target, token,
                                                              targetDocument)) {
      if (!joined.empty()) joined += ' ';
      joined += *prose;
    }
  }
  if (joined.empty()) return keywordHover();

  lsp::Hover hover;
  lsp::MarkupContent content;
  content.kind = lsp::MarkupKindEnum(lsp::MarkupKind::Markdown);
  content.value = std::move(joined);
  hover.contents = std::move(content);
  // The range is the name as written here, the word the popup is about.
  hover.range = toLsp(
      document.textDocument().rangeAt(found.span.begin, found.span.end, token));
  return hover;
}

}  // namespace cursiv
