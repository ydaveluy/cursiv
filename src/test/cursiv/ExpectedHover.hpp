// `textDocument/hover`: the prose answered at one marked index, checked whole,
// through a predicate or both. Both absent expects no hover at all.
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedHover {
  std::string text{};
  std::size_t index = 0;
  std::optional<std::string> hover{};
  // The predicate arm: what a regular expression would have decided.
  std::function<bool(std::string_view)> hoverMatches{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

void expectHover(
    const LspServices& services, const ExpectedHover& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
