#include "cursiv/ExpectFormatting.hpp"

#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

namespace {

lsp::FormattingOptions defaultOptions() {
  lsp::FormattingOptions chosen;
  chosen.insertSpaces = true;
  chosen.tabSize = 4;
  return chosen;
}

}  // namespace

void expectFormatting(const LspServices& services,
                      const ExpectFormatting& input,
                      const std::source_location& at) {
  detail::run_check(at, [&] {
    const auto& formatter = detail::required(services.formatter, "formatting");

    std::optional<TextOffset> caret;
    std::string before = input.before;
    if (input.onType) {
      if (input.range || input.onType->empty())
        throw ExpectationError(
            "on-type formatting needs a trigger and excludes range "
            "formatting");
      MarkerSyntax markers = input.markers;
      markers.rangeStart = markers.rangeEnd = {};
      auto marked =
          replaceIndices({.text = std::move(before), .markers = markers}, at);
      caret = marked.singleCaret();
      before = std::move(marked.output);
    }
    const auto document =
        parseDocument(services, std::move(before), input.parseOptions);
    const Disposable cleanup = detail::documentDisposable(services, document);
    const lsp::FormattingOptions options =
        input.options.value_or(defaultOptions());

    std::vector<TextEdit> edits;
    if (caret.has_value()) {
      lsp::DocumentOnTypeFormattingParams params;
      params.textDocument.uri = document->uri;
      params.options = options;
      params.position = document->textDocument().positionAt(*caret, kNoCancel);
      params.ch = *input.onType;
      edits = formatter.formatDocumentOnType(*document, params, kNoCancel);
    } else if (input.range.has_value()) {
      lsp::DocumentRangeFormattingParams params;
      params.textDocument.uri = document->uri;
      params.options = options;
      params.range = *input.range;
      edits = formatter.formatDocumentRange(*document, params, kNoCancel);
    } else {
      lsp::DocumentFormattingParams params;
      params.textDocument.uri = document->uri;
      params.options = options;
      edits = formatter.formatDocument(*document, params, kNoCancel);
    }

    expectedFunction(applyEdits(*document, edits), input.after,
                     "formatted text", at);
  });
}

}  // namespace cursiv::test
