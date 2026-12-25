#include "cursiv/actions/DefaultCodeActionProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "cursiv/actions/LspDiagnostic.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/SpellingActions.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {
namespace {

// A kind asked names itself and every kind under it, the empty one all.
[[nodiscard]] bool accepts_quick_fixes(const lsp::CodeActionContext& context) {
  if (!context.only.has_value() || context.only->empty()) return true;
  const std::string fix = lsp::CodeActionKind::QuickFix;
  return std::ranges::any_of(*context.only, [&](const std::string& asked) {
    return asked.empty() ||
           (fix.starts_with(asked) &&
            (fix.size() == asked.size() || fix[asked.size()] == '.'));
  });
}

[[nodiscard]] lsp::CodeAction make_action(const Document& document,
                                          const detail::QuickFix& fix,
                                          const CancellationToken& token) {
  lsp::CodeAction action;
  action.title = fix.title;
  action.kind = lsp::CodeActionKind::QuickFix;

  TextEdit edit;
  edit.range =
      document.textDocument().rangeAt(fix.range.begin, fix.range.end, token);
  edit.newText = fix.newText;
  lsp::WorkspaceEdit workspaceEdit;
  std::unordered_map<std::string, std::vector<TextEdit>> changes;
  changes[document.uri].push_back(std::move(edit));
  workspaceEdit.changes = std::move(changes);
  action.edit = std::move(workspaceEdit);
  return action;
}

}  // namespace

std::vector<lsp::CodeAction> DefaultCodeActionProvider::getCodeActions(
    const Document& document, const lsp::CodeActionParams& params,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  std::vector<lsp::CodeAction> actions;
  // The `only` filter gates the built-in quick fixes alone: the hook below
  // decides its own kinds.
  if (accepts_quick_fixes(params.context)) {
    // Findings touching the request's range count: a caret on a zero-width
    // repair point must reach it.
    const TextOffset from =
        document.textDocument().offsetAt(params.range.start, token);
    const TextOffset to =
        document.textDocument().offsetAt(params.range.end, token);

    std::vector<const Diagnostic*> asked;
    for (const Diagnostic& diagnostic : document.diagnostics) {
      throwIfCancelled(token);
      if (diagnostic.range.begin <= to && diagnostic.range.end >= from)
        asked.push_back(&diagnostic);
    }
    // Spelling fixes are computed here, only for the findings under the
    // request: the lookup walks the reference's whole scope.
    throwIfCancelled(token);
    unsigned spelt = 0;
    const std::vector<std::vector<detail::QuickFix>> spelled =
        detail::spelling_actions(document, asked, spelt, token);
    for (std::size_t i = 0; i < asked.size(); ++i) {
      throwIfCancelled(token);
      const Diagnostic& diagnostic = *asked[i];
      const std::size_t first = actions.size();
      for (const detail::QuickFix& fix : diagnostic.details.read().quickFixes)
        actions.push_back(make_action(document, fix, token));
      for (const detail::QuickFix& fix : spelled[i])
        actions.push_back(make_action(document, fix, token));
      if (actions.size() == first) continue;
      if (actions.size() == first + 1) actions.back().isPreferred = true;
      // In the published shape, so the editor groups the lightbulb with the
      // squiggle.
      lsp::Diagnostic about =
          toLsp(diagnostic, document, *document.language->shared().documents);
      for (std::size_t k = first; k + 1 < actions.size(); ++k)
        actions[k].diagnostics = std::vector<lsp::Diagnostic>{about};
      actions.back().diagnostics =
          std::vector<lsp::Diagnostic>{std::move(about)};
    }
  }
  appendCodeActions(document, params, actions, token);
  return actions;
}

void DefaultCodeActionProvider::appendCodeActions(
    const Document&, const lsp::CodeActionParams&,
    std::vector<lsp::CodeAction>&, const CancellationToken&) const {
  // a language with no actions of its own adds nothing
}

}  // namespace cursiv
