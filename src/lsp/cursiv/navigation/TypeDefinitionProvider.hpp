// Go to type definition. No default: what a type definition is belongs to the
// language.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class TypeDefinitionProvider {
 public:
  virtual ~TypeDefinitionProvider() noexcept = default;

  // Called under the workspace read lock. Empty when the position leads
  // nowhere.
  [[nodiscard]] virtual std::vector<lsp::LocationLink> getTypeDefinition(
      const Document& document, Position position,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
