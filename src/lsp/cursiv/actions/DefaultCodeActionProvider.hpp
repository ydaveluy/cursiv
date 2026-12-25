#pragma once

#include <vector>

#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

// The quick fixes of the document's own diagnostics, not of the request's echo,
// and the spelling fixes of a linking error, as client edits.

namespace cursiv {

class DefaultCodeActionProvider : public CodeActionProvider {
 public:
  ~DefaultCodeActionProvider() noexcept override = default;

  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const Document&, const lsp::CodeActionParams&,
      const CancellationToken&) const override;

 protected:
  // Called after the runtime's own, whatever kinds the request asks for: a
  // language appends and never rewrites, and decides its own kinds.
  virtual void appendCodeActions(const Document& document,
                                 const lsp::CodeActionParams& params,
                                 std::vector<lsp::CodeAction>& actions,
                                 const CancellationToken& cancelToken) const;
};

}  // namespace cursiv
