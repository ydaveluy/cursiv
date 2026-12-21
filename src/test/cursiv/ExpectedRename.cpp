#include "cursiv/ExpectedRename.hpp"

#include <lsp/types.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "cursiv/Disposable.hpp"
#include "cursiv/DocumentDisposable.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

Disposable expectRename(const LspServices& services,
                        const ExpectedRename& input) {
  const ReplacedIndices marked = replaceIndices(detail::baseOf(input));
  const std::shared_ptr<Document> document =
      parseDocument(services, marked.output, input.parseOptions);
  Disposable disposable = detail::documentDisposable(services, document);
  const detail::DisposeOnThrow cleanup(disposable);
  const auto* const marker = detail::markerAt(marked.indices, input.index);

  std::optional<lsp::Range> box;
  std::optional<lsp::WorkspaceEdit> edit;
  if (marker != nullptr && services.renameProvider != nullptr) {
    const lsp::Position caret =
        toLsp(document->textDocument().positionAt(*marker, kNoCancel));
    box = services.renameProvider->prepareRename(*document, caret, kNoCancel);
    edit = services.renameProvider->rename(*document, caret, input.newName,
                                           kNoCancel);
  }

  const bool boxExpected = !input.nothingUnderCaret;
  expectedFunction(box.has_value() ? "renamable" : "not renamable",
                   boxExpected ? "renamable" : "not renamable",
                   boxExpected ? "expected an edit box at the caret"
                               : "expected no edit box at the caret");

  if (input.nothingUnderCaret || input.nameRefused) {
    expectedFunction(edit.has_value() ? "edited" : "refused", "refused",
                     "expected the rename to be refused");
  } else {
    expectedFunction(edit.has_value() ? "edited" : "refused", "edited",
                     "expected the rename to file an edit");
    const std::vector<lsp::TextEdit> edits =
        edit.has_value()
            ? detail::editsFor(*edit, document->textDocument().uri())
            : std::vector<lsp::TextEdit>{};
    expectedFunction(std::to_string(edits.size()),
                     std::to_string(marked.ranges.size()),
                     "expected " + std::to_string(marked.ranges.size()) +
                         " edits but received " + std::to_string(edits.size()));
    for (std::size_t at = 0; at < marked.ranges.size() && at < edits.size();
         ++at) {
      detail::expectSameRange(
          edits[at].range, detail::markedRange(*document, marked.ranges[at]));
      expectedFunction(edits[at].newText, input.newName,
                       "expected the edit to write '" + input.newName +
                           "' but it writes '" + edits[at].newText + "'");
    }
  }

  if (input.disposeAfterCheck) disposable.dispose();
  return disposable;
}

}  // namespace cursiv::test
