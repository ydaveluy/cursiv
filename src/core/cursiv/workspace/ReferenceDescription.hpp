#pragma once

#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/workspace/DocumentId.hpp"

// A reference returned to a visitor, including both document identities.

namespace cursiv {

struct ReferenceDescription {
  DocumentId sourceDocumentId = kNoDocument;
  // The span of the reference's text, which is what an editor underlines.
  TextOffset sourceBegin = 0;
  TextOffset sourceEnd = 0;

  // The target's declaration site, as `AstNodeDescription` names it. Two nodes
  // built on one CST record share it, so a reference holding both is one row.
  DocumentId targetDocumentId = kNoDocument;
  NodeId targetSymbolId = kNoNode;

  // Whether the source names several targets: a consumer walking incoming
  // edges skips the others in O(1) rather than going back to the source
  // document to ask.
  bool multiReference = false;

  [[nodiscard]] bool isLocal() const noexcept {
    return sourceDocumentId != kNoDocument &&
           sourceDocumentId == targetDocumentId;
  }

  [[nodiscard]] bool isResolved() const noexcept {
    return targetDocumentId != kNoDocument && targetSymbolId != kNoNode;
  }

  bool operator==(const ReferenceDescription&) const = default;
};

}  // namespace cursiv
