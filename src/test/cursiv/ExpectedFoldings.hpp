// `textDocument/foldingRange`: every marked range must be a fold, compared on
// the lines it opens and closes -- the unit the protocol answers in.
#pragma once

#include <functional>
#include <source_location>
#include <span>
#include <string>
#include <utility>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/TextOffset.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedFoldings {
  std::string text{};
  // Empty compares the folds against the marked ranges, in order.
  std::function<void(std::span<const lsp::FoldingRange>,
                     std::span<const std::pair<TextOffset, TextOffset>>)>
      assertion{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

void expectFoldings(
    const LspServices& services, const ExpectedFoldings& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
