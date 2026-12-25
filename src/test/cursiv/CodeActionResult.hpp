// Exercises one code action end to end: the finding, the action offered for it,
// the text it gives, and that text checked again.
#pragma once

#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <vector>

#include "cursiv/Disposable.hpp"
#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/validation/Diagnostic.hpp"

namespace cursiv {
struct Document;
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedCodeAction {
  // A <|> chooses the diagnostic when several have the code.
  std::string text{};
  std::string code{};
  // The text after the fix. Absent expects no action.
  std::optional<std::string> after{};
  // Chooses the action when several are offered.
  std::optional<std::string> title{};
  ParseHelperOptions parseOptions{};
  // Only the index marker is read.
  MarkerSyntax markers{};
};

// `document` is the input, which leaves the workspace with the result.
struct CodeActionResult : Disposable {
  std::shared_ptr<Document> document;
  std::vector<Diagnostic> diagnosticsAll;
  Diagnostic diagnosticRelevant;
  // Absent when no action was expected.
  std::optional<lsp::CodeAction> action;
};

[[nodiscard]] CodeActionResult testCodeAction(
    const LspServices& services, const ExpectedCodeAction& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
