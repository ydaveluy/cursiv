#include "cursiv/ExpectedRename.hpp"

#include <cstddef>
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
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

void expectRename(const LspServices& services, const ExpectedRename& input,
                  const std::source_location& at) {
  detail::run_check(at, [&] {
    const ReplacedIndices marked = replaceIndices(detail::baseOf(input), at);
    const std::shared_ptr<Document> document =
        parseDocument(services, marked.output, input.parseOptions);
    const Disposable cleanup = detail::documentDisposable(services, document);
    const auto* const marker =
        detail::markerAt(marked.indices, input.index, at);
    if (!marker) return;

    const auto& provider = detail::required(services.renameProvider, "rename");
    const Position caret =
        document->textDocument().positionAt(*marker, kNoCancel);
    const bool box =
        provider.prepareRename(*document, caret, kNoCancel).has_value();
    std::optional<lsp::WorkspaceEdit> edit;
    bool refused = false;
    try {
      edit = provider.rename(*document, caret, input.newName, kNoCancel);
    } catch (const RequestError&) {
      refused = true;
    }

    expectedFunction(box ? "renamable" : "not renamable",
                     input.nothingUnderCaret ? "not renamable" : "renamable",
                     "edit box at the caret", at);
    const std::string_view expected = input.nothingUnderCaret ? "no edit"
                                      : input.nameRefused     ? "refused"
                                                              : "edited";
    expectedFunction(refused            ? "refused"
                     : edit.has_value() ? "edited"
                                        : "no edit",
                     expected, "rename", at);
    if (expected != "edited" || !edit.has_value()) return;

    const std::vector<TextEdit> edits =
        detail::editsFor(*edit, document->textDocument().uri());
    expectedFunction(std::to_string(edits.size()),
                     std::to_string(marked.ranges.size()),
                     "number of rename edits", at);
    for (std::size_t i = 0; i < std::min(marked.ranges.size(), edits.size());
         ++i) {
      detail::expectSameRange(
          edits[i].range, detail::markedRange(*document, marked.ranges[i]), at);
      expectedFunction(edits[i].newText, input.newName,
                       "text of rename edit " + std::to_string(i), at);
    }
  });
}

}  // namespace cursiv::test
