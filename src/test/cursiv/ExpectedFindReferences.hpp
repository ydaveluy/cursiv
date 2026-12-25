// `textDocument/references`: asked at every marked index in turn, and each
// answer must be exactly the set of marked ranges.
#pragma once

#include <source_location>
#include <string>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedFindReferences {
  std::string text{};
  bool includeDeclaration = false;
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

void expectFindReferences(
    const LspServices& services, const ExpectedFindReferences& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
