#include "cursiv/ExpectFormatting.hpp"

#include <lsp/types.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Disposable.hpp"
#include "cursiv/DocumentDisposable.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/TextDocumentParams.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

namespace {

// The comparison is about shape, not about which terminator the platform
// writes.
std::string normalizeEOL(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t at = 0; at < text.size(); ++at) {
    if (text[at] == '\r' && at + 1 < text.size() && text[at + 1] == '\n')
      continue;
    out.push_back(text[at]);
  }
  return out;
}

lsp::FormattingOptions defaultOptions() {
  lsp::FormattingOptions chosen;
  chosen.insertSpaces = true;
  chosen.tabSize = 4;
  return chosen;
}

}  // namespace

Disposable expectFormatting(const LspServices& services,
                            const ExpectFormatting& expectedFormatting) {
  if (services.formatter == nullptr)
    throw ExpectationError("cursiv: no formatter registered for language " +
                           services.languageMetaData.languageId);

  std::optional<TextOffset> caret;
  std::string before = expectedFormatting.before;
  if (expectedFormatting.onType) {
    if (expectedFormatting.range || expectedFormatting.onType->empty())
      throw ExpectationError(
          "on-type formatting needs a trigger and excludes range formatting");
    auto marked = replaceIndices({.text = std::move(before),
                                  .rangeStartMarker = {},
                                  .rangeEndMarker = {}});
    caret = marked.singleCaret();
    before = std::move(marked.output);
  }
  const auto document = parseDocument(services, std::move(before),
                                      expectedFormatting.parseOptions);
  Disposable disposable = detail::documentDisposable(services, document);
  const detail::DisposeOnThrow cleanup(disposable);
  const lsp::FormattingOptions options =
      expectedFormatting.options.value_or(defaultOptions());

  std::vector<lsp::TextEdit> edits;
  if (caret.has_value()) {
    lsp::DocumentOnTypeFormattingParams params;
    params.textDocument = textDocumentParams(*document);
    params.options = options;
    params.position =
        toLsp(document->textDocument().positionAt(*caret, kNoCancel));
    params.ch = *expectedFormatting.onType;
    edits =
        services.formatter->formatDocumentOnType(*document, params, kNoCancel);
  } else if (expectedFormatting.range.has_value()) {
    lsp::DocumentRangeFormattingParams params;
    params.textDocument = textDocumentParams(*document);
    params.options = options;
    params.range = *expectedFormatting.range;
    edits =
        services.formatter->formatDocumentRange(*document, params, kNoCancel);
  } else {
    lsp::DocumentFormattingParams params;
    params.textDocument = textDocumentParams(*document);
    params.options = options;
    edits = services.formatter->formatDocument(*document, params, kNoCancel);
  }

  std::vector<TextEdit> converted;
  converted.reserve(edits.size());
  for (const lsp::TextEdit& edit : edits)
    converted.emplace_back(fromLsp(edit.range), edit.newText);
  const std::string edited =
      TextDocument::applyEdits(document->textDocument(), converted, kNoCancel);

  expectedFunction(normalizeEOL(edited),
                   normalizeEOL(expectedFormatting.after));

  if (expectedFormatting.disposeAfterCheck) disposable.dispose();
  return disposable;
}

}  // namespace cursiv::test
