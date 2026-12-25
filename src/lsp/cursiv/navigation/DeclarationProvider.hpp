// Go to declaration. No default: what a declaration is belongs to the
// language.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class DeclarationProvider {
 public:
  virtual ~DeclarationProvider() noexcept = default;

  // Called under the workspace read lock. Empty when the position leads
  // nowhere.
  [[nodiscard]] virtual std::vector<lsp::LocationLink> getDeclaration(
      const Document& document, Position position,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
