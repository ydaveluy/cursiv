#include "arithmetics/ArithmeticsCodeActionProvider.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "arithmetics/Interpreter.hpp"
#include "arithmetics/validation/ArithmeticsValidator.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace arith {

// The document's own findings, not the request's: what the check attached
// is a `cursiv::JsonValue`, and it survives here untouched. The request's
// copies have crossed the wire and carry the protocol's JSON instead.
void ArithmeticsCodeActionProvider::appendCodeActions(
    const cursiv::Document& document, const lsp::CodeActionParams& params,
    std::vector<lsp::CodeAction>& actions,
    const cursiv::CancellationToken& cancelToken) const {
  const cursiv::TextDocument& text = document.textDocument();
  const cursiv::TextOffset from =
      text.offsetAt(cursiv::fromLsp(params.range.start), cancelToken);
  const cursiv::TextOffset to =
      text.offsetAt(cursiv::fromLsp(params.range.end), cancelToken);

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

    lsp::TextEdit edit;
    edit.range = cursiv::toLsp(text.rangeAt(diagnostic.range.begin,
                                            diagnostic.range.end, cancelToken));
    edit.newText = written;

    lsp::WorkspaceEdit workspaceEdit;
    lsp::Map<lsp::DocumentUri, lsp::Array<lsp::TextEdit>> changes;
    changes[lsp::Uri::parse(std::string(document.uri))].push_back(
        std::move(edit));
    workspaceEdit.changes = std::move(changes);

    // The squiggle the fix answers, so the lightbulb sits on it.
    lsp::Diagnostic about;
    about.range = edit.range;
    about.message = diagnostic.message;

    lsp::CodeAction action;
    action.title = "Replace with constant " + written;
    action.kind = lsp::CodeActionKind::QuickFix;
    action.diagnostics = lsp::Array<lsp::Diagnostic>{std::move(about)};
    action.isPreferred = true;
    action.edit = std::move(workspaceEdit);
    actions.push_back(std::move(action));
  }
}

}  // namespace arith
