#include "cursiv/hover/DefaultHoverProvider.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/documentation/DocumentationProvider.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

std::optional<lsp::Hover> DefaultHoverProvider::getHoverContent(
    const Document& document, Position position,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!document.hasAst()) return std::nullopt;

  const TextOffset offset = document.textDocument().offsetAt(position, token);
  const auto answer = [&](std::string text, TextOffset begin, TextOffset end) {
    lsp::Hover hover;
    lsp::MarkupContent content;
    content.kind = lsp::MarkupKind::Markdown;
    content.value = std::move(text);
    hover.contents = std::move(content);
    hover.range = document.textDocument().rangeAt(begin, end, token);
    return hover;
  };

  // A name under the caret means the declarations it denotes. Each gives its
  // prose through its own language, the pieces joined with a space.
  const Declaration found =
      services.references->findDeclarations(document, offset, token);
  std::string joined;
  for (const AstNode* target : found.targets) {
    throwIfCancelled(token);
    const Document* targetDocument = target->getDocument();
    if (targetDocument == nullptr) continue;
    if (std::optional<std::string> prose =
            targetDocument->language->documentationProvider->getDocumentation(
                *target, targetDocument, token)) {
      if (!joined.empty()) joined += ' ';
      joined += *prose;
    }
  }
  if (!joined.empty())
    return answer(std::move(joined), found.span.begin, found.span.end);

  // Last, not first: a keyword is a legal name, and a name's declaration
  // answers first. Only a literal leaf answers, never a name spelled like one.
  const Cst& cst = document.parseResult.cst();
  const Grammar& grammar = services.parser->getGrammar();
  // A CST span is half-open: a click at a keyword's very end falls one past it.
  for (const CstLeaf leaf :
       {findLeafAtOffset(cst, offset), detail::leaf_at_caret(cst, offset)}) {
    if (!leaf || !grammar.recordIsLiteral(cst[leaf.id])) continue;
    std::string_view doc = grammar.recordDoc(cst[leaf.id]);
    if (doc.empty()) doc = grammar.spellingDoc(cst.spelling(leaf.id));
    if (!doc.empty()) return answer(std::string(doc), leaf.begin, leaf.end);
  }
  return std::nullopt;
}

}  // namespace cursiv
