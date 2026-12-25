#include "cursiv/CodeActionResult.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Disposable.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/actions/LspDiagnostic.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv::test {

CodeActionResult testCodeAction(const LspServices& services,
                                const ExpectedCodeAction& input,
                                const std::source_location& at) {
  CodeActionResult result;
  detail::run_check(at, [&] {
    MarkerSyntax markers = input.markers;
    markers.rangeStart = markers.rangeEnd = {};
    const ReplacedIndices marked =
        replaceIndices({.text = input.text, .markers = markers}, at);
    const std::optional<TextOffset> caret =
        marked.indices.empty() ? std::nullopt
                               : std::optional(marked.singleCaret());

    ValidationHelperOptions asked;
    static_cast<ParseHelperOptions&>(asked) = input.parseOptions;
    // Builds one text, which replaces the document the result holds.
    const auto build = [&](std::string text) {
      result.dispose();
      ValidationResult built =
          validationHelper(services, std::move(text), asked);
      static_cast<Disposable&>(result) =
          std::move(static_cast<Disposable&>(built));
      return built;
    };
    const auto hasCode =
        [code = std::string_view(input.code)](const Diagnostic& d) {
          return (d.code && *d.code == code) || dataCode(d) == code;
        };
    const auto asksAbout = [&](const Diagnostic& d) {
      return hasCode(d) &&
             (!caret || (d.range.begin <= *caret && *caret <= d.range.end));
    };
    const std::string finding =
        "diagnostics with the code '" + input.code + "'";

    const ValidationResult before = build(marked.output);
    result.document = before.document;
    result.diagnosticsAll = before.diagnostics;
    const auto relevant =
        std::ranges::find_if(result.diagnosticsAll, asksAbout);
    expectedFunction(
        std::to_string(std::ranges::count_if(result.diagnosticsAll, asksAbout)),
        "1", caret ? finding + " at the caret" : finding, at);
    if (relevant == result.diagnosticsAll.end()) return;
    result.diagnosticRelevant = *relevant;

    lsp::CodeActionParams params;
    params.textDocument.uri = before.document->uri;
    params.context.diagnostics.push_back(toLsp(result.diagnosticRelevant,
                                               *before.document,
                                               *services.shared().documents));
    params.range = params.context.diagnostics.front().range;
    params.context.triggerKind = lsp::CodeActionTriggerKind::Invoked;
    const auto& provider =
        detail::required(services.codeActionProvider, "code action");
    std::vector<lsp::CodeAction> actions =
        provider.getCodeActions(*before.document, params, kNoCancel);
    std::string offered = "code actions offered";
    for (const lsp::CodeAction& action : actions)
      offered += ", '" + action.title + "'";
    if (input.title) {
      offered.insert(0, "'" + *input.title + "' among the ");
      std::erase_if(actions, [&](const lsp::CodeAction& action) {
        return action.title != *input.title;
      });
    }
    expectedFunction(std::to_string(actions.size()), input.after ? "1" : "0",
                     offered, at);
    if (!input.after || actions.empty()) return;

    // An editor resolves the chosen action when it comes without its edit.
    if (!actions.front().edit.has_value() && provider.resolvesCodeActions())
      actions.front() = provider.resolveCodeAction(
          *before.document, std::move(actions.front()), kNoCancel);
    result.action = std::move(actions.front());
    // Only the edits filed under this document change its text; an action
    // may edit other documents as well.
    std::vector<TextEdit> edits;
    if (result.action->edit.has_value())
      edits = detail::editsFor(*result.action->edit, before.document->uri);
    expectedFunction(edits.empty() ? "no edit" : "an edit", "an edit",
                     "the code action for this document", at);
    std::string updated = applyEdits(*before.document, edits);
    expectedFunction(updated, *input.after, "text after the code action", at);

    // The edited text is checked under the input's URI, as an editor
    // applies the action; then the input is built again for the caller.
    asked.documentUri = before.document->uri;
    const ValidationResult after = build(std::move(updated));
    const auto left = std::ranges::count_if(after.diagnostics, hasCode);
    const bool fewer =
        left < std::ranges::count_if(result.diagnosticsAll, hasCode);
    expectedFunction(fewer ? "fewer" : std::to_string(left), "fewer",
                     finding + " after the code action", at);
    result.document = build(marked.output).document;
  });
  return result;
}

}  // namespace cursiv::test
