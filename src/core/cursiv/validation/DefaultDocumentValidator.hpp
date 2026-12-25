#pragma once

#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidateSingleNodeOptions.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/workspace/Document.hpp"

// The pass in two halves: the built-in one, parse diagnostics then linking
// errors, and the language's checks per node. A throwing check cannot cost
// the built-in half, which runs first.

namespace cursiv {

struct CoreServices;
struct ParseDiagnostic;
class ValidationAcceptor;

class DefaultDocumentValidator : public DocumentValidator,
                                 protected DefaultCoreService {
 public:
  explicit DefaultDocumentValidator(const CoreServices& core) noexcept
      : DefaultCoreService(core) {}

  // The parse diagnostics, linking errors and check results. Those at the same
  // offset keep that order.
  [[nodiscard]] std::vector<Diagnostic> validateDocument(
      const Document&, const CancellationToken&,
      const ValidationOptions& = {}) const override;
  ~DefaultDocumentValidator() noexcept override = default;

 protected:
  // The parser's diagnostics in the client's shape, each with its code.
  virtual void processParsingErrors(const Document&, std::vector<Diagnostic>&,
                                    const CancellationToken&) const;
  // The possible repairs of a recovered error, as quick fixes: one for each
  // spelling of the tokens it expected.
  virtual void attachRepairActions(const Document&, TextRange range,
                                   const ParseDiagnostic& parseDiagnostic,
                                   Diagnostic&) const;
  // The diagnostic for a parse the parser refused without repair.
  [[nodiscard]] Diagnostic unrepairedParseError(const Document&) const;
  // The diagnostic of one failed reference, in the linker's words
  // (`Linker::buildErrorMessage`), or nullopt to report nothing.
  [[nodiscard]] virtual std::optional<Diagnostic> linkingDiagnostic(
      const ReferenceInfo& site, LinkingErrorKind why, TextRange range) const;
  // The registry's checks over every node of the tree. Builds the acceptor the
  // three parts below write through; it lives on this frame, so its sink stays
  // valid for the whole walk.
  virtual void validateAst(const Document&, std::vector<Diagnostic>&,
                           const ValidationOptions& options,
                           const CancellationToken&) const;

  // The three parts, separately overridable: what a hook collects is ready
  // before the first node check reads it, and what the walk accumulated is
  // whole before an after hook reports on it.
  virtual void validateAstBefore(const Document&, ValidationAcceptor&,
                                 const ValidationOptions&,
                                 const CancellationToken&) const;
  virtual void validateAstNodes(const Document&, ValidationAcceptor&,
                                const ValidationOptions&,
                                const CancellationToken&) const;
  virtual void validateAstAfter(const Document&, ValidationAcceptor&,
                                const ValidationOptions&,
                                const CancellationToken&) const;

  // The `source` of every diagnostic of this pass. A language that publishes
  // under another name overrides this one function.
  [[nodiscard]] virtual std::string_view getSource() const noexcept;

  // An empty filter checks every node. Otherwise it is asked from the root
  // down, before any node is checked, and not under a node it refuses to enter.
  using NodeFilter = std::function<ValidateSingleNodeOptions(const AstNode&)>;
  [[nodiscard]] virtual NodeFilter nodeFilter(const ValidationOptions&) const {
    return {};
  }

 private:
  void processLinkingErrors(const Document&, std::vector<Diagnostic>&,
                            const CancellationToken&) const;
};

}  // namespace cursiv
