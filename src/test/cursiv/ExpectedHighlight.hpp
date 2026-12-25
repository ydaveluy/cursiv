// `textDocument/documentHighlight`: the caret at one marked index, and the
// marked ranges where the symbol under it must be highlighted.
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

struct ExpectedHighlight {
  std::string text{};
  std::size_t index = 0;
  // Absent checks every marked range in order; one index checks a single
  // highlight, a list checks that many in order.
  std::variant<std::monostate, std::size_t, std::vector<std::size_t>>
      rangeIndex{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

void expectHighlight(
    const LspServices& services, const ExpectedHighlight& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
