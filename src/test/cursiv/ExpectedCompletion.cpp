#include "cursiv/ExpectedCompletion.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv::test {

void expectCompletion(const LspServices& services,
                      const ExpectedCompletion& expectedCompletion,
                      const std::source_location& at) {
  detail::run_check(at, [&] {
    const auto* const callback =
        std::get_if<ExpectedCompletionCallback>(&expectedCompletion);
    if (callback && !callback->assertion)
      throw ExpectationError("a callback check needs an assertion");
    const ExpectedBase base = detail::baseOf(expectedCompletion);
    const ReplacedIndices marked = replaceIndices(base, at);
    const std::shared_ptr<Document> document =
        parseDocument(services, marked.output, base.parseOptions);
    const Disposable cleanup = detail::documentDisposable(services, document);

    const auto index = std::visit([](const auto& arm) { return arm.index; },
                                  expectedCompletion);
    const auto* const caret = detail::markerAt(marked.indices, index, at);
    if (!caret) return;
    lsp::CompletionParams params;
    params.textDocument.uri = document->uri;
    params.position = document->textDocument().positionAt(*caret, kNoCancel);
    lsp::CompletionList completions =
        detail::required(services.completionProvider, "completion")
            .getCompletion(*document, params, kNoCancel);
    if (callback) {
      callback->assertion(completions);
      return;
    }

    const auto& expected =
        std::get<ExpectedCompletionItems>(expectedCompletion);
    std::ranges::stable_sort(
        completions.items, {},
        [](const lsp::CompletionItem& item) -> const std::string& {
          return item.sortText ? *item.sortText : item.label;
        });

    std::vector<std::string> actual;
    actual.reserve(completions.items.size());
    for (const lsp::CompletionItem& item : completions.items)
      actual.push_back(expected.itemToString ? expected.itemToString(item)
                                             : item.label);

    detail::expectedItems(actual, expected.expectedItems,
                          "expected " +
                              std::to_string(expected.expectedItems.size()) +
                              " but received " + std::to_string(actual.size()) +
                              " completion items",
                          at);
  });
}

bool offers(const lsp::CompletionList& completions, std::string_view label) {
  return std::ranges::any_of(completions.items, [label](const auto& item) {
    return item.label == label;
  });
}

}  // namespace cursiv::test
