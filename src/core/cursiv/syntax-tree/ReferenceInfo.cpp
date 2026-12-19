#include "cursiv/syntax-tree/ReferenceInfo.hpp"

#include <optional>

#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv::detail {

std::optional<ReferenceInfo> reference_at_caret(const AstReflection& reflection,
                                                const Document& document,
                                                AstNode* container,
                                                const NextFeature& next,
                                                AstNodePtr& entered) {
  if (next.property == nullptr || !next.property->isReference())
    return std::nullopt;
  if (container == nullptr) container = document.parseResult.value;
  if (container == nullptr) return std::nullopt;

  const auto* owner = next.property->owner;
  if (next.entered || !reflection.isSubtype(container->type, owner)) {
    entered = reflection.createNode(owner);
    if (entered != nullptr) {
      entered->parent = container;
      container = entered.get();
    }
  }
  ReferenceInfo info;
  info.container = container;
  info.document = &document;
  info.property = next.property;
  info.narrow = next.narrow;
  return info;
}

}  // namespace cursiv::detail
