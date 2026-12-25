#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

// The commands an editor draws above a line. No default. A resolving provider
// may leave a lens's command out and compute it once the editor shows the lens.

namespace cursiv {

class CodeLensProvider {
 public:
  virtual ~CodeLensProvider() noexcept = default;

  // Precondition: called under the workspace read lock.
  [[nodiscard]] virtual std::vector<lsp::CodeLens> provideCodeLens(
      const Document& document, const CancellationToken&) const = 0;

  // Whether `resolveCodeLens` is overridden, which `resolveProvider`
  // announces: an override cannot be told from the default it replaces.
  [[nodiscard]] virtual bool resolvesCodeLenses() const noexcept {
    return false;
  }

  // Fills in the command of a lens `provideCodeLens` returned without one, on
  // the same document and with the lens's own `data`. Precondition: called
  // under the workspace read lock.
  [[nodiscard]] virtual lsp::CodeLens resolveCodeLens(
      const Document&, lsp::CodeLens lens, const CancellationToken&) const {
    return lens;
  }
};

}  // namespace cursiv
