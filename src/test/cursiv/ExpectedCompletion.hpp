// `textDocument/completion`: what may be written at one marked index, checked
// against a list of labels or handed whole to the caller's own assertion.
#pragma once

#include <cstddef>
#include <functional>
#include <source_location>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedCompletionItems {
  std::string text{};
  std::size_t index = 0;
  std::vector<std::string> expectedItems{};
  // Empty prints an item's `label`.
  std::function<std::string(const lsp::CompletionItem&)> itemToString{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

struct ExpectedCompletionCallback {
  std::string text{};
  std::size_t index = 0;
  std::function<void(const lsp::CompletionList&)> assertion{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

using ExpectedCompletion =
    std::variant<ExpectedCompletionItems, ExpectedCompletionCallback>;

void expectCompletion(
    const LspServices& services, const ExpectedCompletion& expectedCompletion,
    const std::source_location& at = std::source_location::current());

// Whether the list has an item labelled `label`.
[[nodiscard]] bool offers(const lsp::CompletionList& completions,
                          std::string_view label);

}  // namespace cursiv::test
