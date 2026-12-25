// Find references: every place in the workspace that names the symbol under
// the caret.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class ReferencesProvider {
 public:
  virtual ~ReferencesProvider() noexcept = default;

  // Called under the workspace read lock. `includeDeclaration` is honoured; no
  // match answers empty.
  [[nodiscard]] virtual std::vector<lsp::Location> findReferences(
      const Document& document, Position position, bool includeDeclaration,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
