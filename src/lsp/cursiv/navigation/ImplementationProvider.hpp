// Go to implementation. No default: what an implementation is belongs to the
// language.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class ImplementationProvider {
 public:
  virtual ~ImplementationProvider() noexcept = default;

  // Called under the workspace read lock. Empty when the position leads
  // nowhere.
  [[nodiscard]] virtual std::vector<lsp::LocationLink> getImplementation(
      const Document& document, Position position,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
