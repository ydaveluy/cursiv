#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

// What an editor may do about a finding: each action carries its edit, or a
// resolving provider computes it once the action is chosen. The client applies
// the edit and sends it back as a `didChange`.

namespace cursiv {

class CodeActionProvider {
 public:
  virtual ~CodeActionProvider() noexcept = default;
  // Empty is "nothing to offer", which the server publishes as null.
  [[nodiscard]] virtual std::vector<lsp::CodeAction> getCodeActions(
      const Document&, const lsp::CodeActionParams&,
      const CancellationToken&) const = 0;

  // Whether `resolveCodeAction` is overridden, which `resolveProvider`
  // announces: an override cannot be told from the default it replaces.
  [[nodiscard]] virtual bool resolvesCodeActions() const noexcept {
    return false;
  }

  // Fills in the edit of an action `getCodeActions` returned without one, on
  // the same document and with the action's own `data`. Precondition: called
  // under the workspace read lock.
  [[nodiscard]] virtual lsp::CodeAction resolveCodeAction(
      const Document&, lsp::CodeAction action, const CancellationToken&) const {
    return action;
  }
};

}  // namespace cursiv
