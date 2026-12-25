#include "cursiv/ExpectedSelectionRanges.hpp"

#include <algorithm>
#include <source_location>
#include <utility>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/ranges/SelectionRangeProvider.hpp"
#include "cursiv/services/LspServices.hpp"

namespace cursiv::test {

void expectSelectionRanges(const LspServices& services,
                           const ExpectedBase& input,
                           const CancellationToken& cancel,
                           const std::source_location& at) {
  detail::run_check(at, [&] {
    const auto& provider =
        detail::required(services.selectionRangeProvider, "selection range");
    throwIfCancelled(cancel);
    auto marked = replaceIndices(input, at);
    // Innermost first, like the chain.
    std::ranges::stable_sort(marked.ranges, {}, [](const auto& range) {
      return range.second - range.first;
    });
    const auto offset = marked.singleCaret();
    if (marked.ranges.empty())
      throw ExpectationError("expected a marked selection range");
    const auto document =
        parseHelper(services, std::move(marked.output), input.parseOptions);
    const Disposable cleanup = detail::documentDisposable(services, document);
    const auto caret = document->textDocument().positionAt(offset, cancel);
    const auto selections =
        provider.getSelectionRanges(*document, {&caret, 1}, cancel);
    expectedFunction(std::to_string(selections.size()), "1",
                     "selection chains for one caret", at);
    if (selections.size() != 1) return;
    std::size_t depth = 0;
    for (const auto* step = &selections.front(); step;
         step = step->parent.get(), ++depth)
      if (depth < marked.ranges.size())
        detail::expectSameRange(
            step->range, detail::markedRange(*document, marked.ranges[depth]),
            at);
    expectedFunction(std::to_string(depth),
                     std::to_string(marked.ranges.size()),
                     "selection chain length", at);
  });
}

}  // namespace cursiv::test
