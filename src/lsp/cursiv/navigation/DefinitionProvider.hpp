// Go to definition: the declarations the name at a position links to.
// `installDefaultLspServices` installs the default.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class DefinitionProvider {
 public:
  virtual ~DefinitionProvider() noexcept = default;

  // Called under the workspace read lock. Empty when the position leads
  // nowhere. A link gives the declaration to preview and the name to select.
  [[nodiscard]] virtual std::vector<lsp::LocationLink> getDefinition(
      const Document& document, Position position,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
