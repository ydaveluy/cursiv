// Semantic tokens from the grammar and the name provider. A language installs
// it in its `install_lsp_module`; an editor paints these colours over its
// syntax rules.
#pragma once

#include <unordered_set>

#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

// Colours with the legend's `keyword`, `type`, `variable`, `property`,
// `number`, `string`, `comment` and `operator` types, and no modifier. A
// declaration is a `type` if its class can hold nodes with a `name` member,
// else a `property`.
class GrammarSemanticTokenProvider : public AbstractSemanticTokenProvider,
                                     protected DefaultCoreService {
 public:
  // Precondition: the language's `astReflection` is installed.
  explicit GrammarSemanticTokenProvider(const CoreServices& core);

 protected:
  void computeHighlighting(const Document& document, TextOffset begin,
                           TextOffset end, SemanticTokenAcceptor accept,
                           const CancellationToken& token) const override;

 private:
  // The classes that can hold nodes with a `name` member.
  std::unordered_set<const AstTypeTag*> _owners;
};

}  // namespace cursiv
