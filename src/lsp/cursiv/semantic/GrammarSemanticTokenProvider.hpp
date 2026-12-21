// Semantic tokens from the grammar and the name provider. A language installs
// it in its `install_lsp_module`; an editor paints these colours over its
// syntax rules.
#pragma once

#include <memory>

#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

// Colours with the legend's `keyword`, `type`, `variable`, `property`,
// `number`, `string`, `comment` and `operator` types, and no modifier.
class GrammarSemanticTokenProvider : public AbstractSemanticTokenProvider,
                                     protected DefaultCoreService {
 public:
  explicit GrammarSemanticTokenProvider(const CoreServices& core);

  [[nodiscard]] lsp::SemanticTokensOptions semanticTokensOptions()
      const override;

 protected:
  void computeHighlighting(const Document& document, TextOffset begin,
                           TextOffset end, SemanticTokenAcceptor accept,
                           const CancellationToken& token) const override;

 private:
  // The handshake can outlive a provider replaced by a language module.
  std::shared_ptr<bool> _delta = std::make_shared<bool>(false);
};

}  // namespace cursiv
