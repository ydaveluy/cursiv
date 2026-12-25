// The signature under the caret while an argument list is typed. No
// default: which construct takes arguments, and how they are counted, is
// the grammar's to decide.
#pragma once

#include <optional>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class SignatureHelpProvider {
 public:
  virtual ~SignatureHelpProvider() noexcept = default;

  // The characters that reopen the popup as the caret moves between arguments.
  [[nodiscard]] virtual lsp::SignatureHelpOptions signatureHelpOptions() const {
    return {};
  }

  // The signature help at `params.position`; `params.context` tells a retrigger
  // from a first request. Called under the workspace read lock.
  [[nodiscard]] virtual std::optional<lsp::SignatureHelp> provideSignatureHelp(
      const Document& document, const lsp::SignatureHelpParams& params,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
