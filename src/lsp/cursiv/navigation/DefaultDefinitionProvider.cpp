#include "cursiv/navigation/DefaultDefinitionProvider.hpp"

#include <utility>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

// Uses `References::findDeclarations`, as rename, references and highlight do,
// so a caret resolves the same way for all four.
std::vector<lsp::LocationLink> DefaultDefinitionProvider::getDefinition(
    const Document& document, Position position,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!document.hasAst()) return {};

  const References& references = *services.references;

  const Declaration found = references.findDeclarations(
      document, document.textDocument().offsetAt(position, token), token);
  if (!found) return {};
  std::vector<lsp::LocationLink> links;

  // The underline under the mouse: the name as written here, whether the caret
  // was on the reference or on the declaration's own name.
  const Range origin =
      document.textDocument().rangeAt(found.span.begin, found.span.end, token);

  // A multi-reference gives one link per declaration.
  for (const AstNode* target : found.targets) {
    throwIfCancelled(token);
    if (target == nullptr) continue;
    // The target's own document, often another file.
    const Document* targetDocument = target->getDocument();
    if (targetDocument == nullptr || !targetDocument->hasAst()) continue;

    // Names are read by the target's language, not the asking one.
    const CstNodeView nameNode =
        targetDocument->language->nameProvider->getNameNode(
            *target, targetDocument, token);

    lsp::LocationLink link;
    link.targetUri = targetDocument->uri;
    // The target range is the whole declaration, the selection range its name.
    // A node built by hand has no span: its name node is all there is to show.
    if (target->cstNodeId != kNoNode) {
      const CstNode& node =
          targetDocument->parseResult.cst()[target->cstNodeId];
      link.targetRange =
          targetDocument->textDocument().rangeAt(node.begin, node.end, token);
    } else if (nameNode) {
      link.targetRange = targetDocument->textDocument().rangeAt(
          nameNode.begin(), nameNode.end(), token);
    } else {
      continue;
    }
    link.targetSelectionRange =
        nameNode ? targetDocument->textDocument().rangeAt(nameNode.begin(),
                                                          nameNode.end(), token)
                 : link.targetRange;
    link.originSelectionRange = origin;
    links.push_back(std::move(link));
  }
  return links;
}

}  // namespace cursiv
