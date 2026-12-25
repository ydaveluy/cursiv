#include "arithmetics/ArithmeticsCodeActionProvider.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "arithmetics/Interpreter.hpp"
#include "arithmetics/validation/ArithmeticsValidator.hpp"
#include "cursiv/actions/LspDiagnostic.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace arith {

// Reads the document's own findings, not the client's copies.
void ArithmeticsCodeActionProvider::appendCodeActions(
    const cursiv::Document& document,
    const cursiv::lsp::CodeActionParams& params,
    std::vector<cursiv::lsp::CodeAction>& actions,
    const cursiv::CancellationToken& cancelToken) const {
  const cursiv::TextDocument& text = document.textDocument();
  const cursiv::TextOffset from =
      text.offsetAt(params.range.start, cancelToken);
  const cursiv::TextOffset to = text.offsetAt(params.range.end, cancelToken);

  for (const cursiv::Diagnostic& diagnostic : document.diagnostics) {
    cursiv::throwIfCancelled(cancelToken);
    if (!diagnostic.code.has_value() || !diagnostic.code->isString()
        || diagnostic.code->string() != kExpressionNormalizable)
      continue;
    if (diagnostic.range.begin > to || diagnostic.range.end < from) continue;
    const auto* constant = diagnostic.dataField("constant");
    if (!constant || !constant->isNumber()) continue;
    // Only a text that reads back as the same value: a NUMBER has no sign or
    // exponent, and a negative zero, though printed 0, is not 0.
    const double value = constant->number();
    if (std::signbit(value)) continue;
    const std::string written = number_text(value);
    if (written.empty() || !std::ranges::all_of(written, [](char c) {
          return (c >= '0' && c <= '9') || c == '.';
        }))
      continue;

    cursiv::TextEdit edit;
    edit.range =
        text.rangeAt(diagnostic.range.begin, diagnostic.range.end, cancelToken);
    edit.newText = written;

    cursiv::lsp::WorkspaceEdit workspaceEdit;
    std::unordered_map<std::string, std::vector<cursiv::TextEdit>> changes;
    changes[document.uri].push_back(std::move(edit));
    workspaceEdit.changes = std::move(changes);

    cursiv::lsp::CodeAction action;
    action.title = "Replace with constant " + written;
    action.kind = cursiv::lsp::CodeActionKind::QuickFix;
    // The squiggle the fix answers, so the lightbulb sits on it.
    action.diagnostics = {cursiv::toLsp(
        diagnostic, document, *document.language->shared().documents)};
    action.isPreferred = true;
    action.edit = std::move(workspaceEdit);
    actions.push_back(std::move(action));
  }
}

}  // namespace arith
