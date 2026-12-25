#include "cursiv/ExpectedFoldings.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <source_location>
#include <string>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

void expectFoldings(const LspServices& services, const ExpectedFoldings& input,
                    const std::source_location& at) {
  detail::run_check(at, [&] {
    const ReplacedIndices marked = replaceIndices(detail::baseOf(input), at);
    const std::shared_ptr<Document> document =
        parseDocument(services, marked.output, input.parseOptions);
    const Disposable cleanup = detail::documentDisposable(services, document);
    std::vector<lsp::FoldingRange> foldings =
        detail::required(services.foldingRangeProvider, "folding")
            .getFoldingRanges(*document, kNoCancel);
    std::ranges::stable_sort(foldings, {}, &lsp::FoldingRange::startLine);

    if (input.assertion) {
      input.assertion(foldings, marked.ranges);
      return;
    }
    expectedFunction(std::to_string(foldings.size()),
                     std::to_string(marked.ranges.size()), "number of foldings",
                     at);
    const TextDocument& text = document->textDocument();
    for (std::size_t i = 0; i < std::min(marked.ranges.size(), foldings.size());
         ++i) {
      const auto [begin, end] = marked.ranges[i];
      expectedFunction(std::to_string(foldings[i].startLine),
                       std::to_string(text.positionAt(begin, kNoCancel).line),
                       "start line of folding " + std::to_string(i), at);
      expectedFunction(std::to_string(foldings[i].endLine),
                       std::to_string(text.positionAt(end, kNoCancel).line),
                       "end line of folding " + std::to_string(i), at);
    }
  });
}

}  // namespace cursiv::test
