// `textDocument/definition`: the caret at one marked index, and the marked
// range the declaration it links to is selected at.
#pragma once

#include <cstddef>
#include <source_location>
#include <string>
#include <variant>
#include <vector>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedGoToDefinition {
  std::string text{};
  std::size_t index = 0;
  std::variant<std::size_t, std::vector<std::size_t>> rangeIndex{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

void expectGoToDefinition(
    const LspServices& services, const ExpectedGoToDefinition& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
