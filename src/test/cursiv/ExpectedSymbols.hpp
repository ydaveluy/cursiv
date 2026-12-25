// `textDocument/documentSymbol`: the outline a document answers, checked
// against a list of names or handed whole to the caller's own assertion.
#pragma once

#include <functional>
#include <source_location>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedSymbolsList {
  std::string text{};
  std::vector<std::string> expectedSymbols{};
  // Empty prints a symbol's `name`.
  std::function<std::string(const lsp::DocumentSymbol&)> symbolToString{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

struct ExpectedSymbolsCallback {
  std::string text{};
  std::function<void(std::span<const lsp::DocumentSymbol>)> assertion{};
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

using ExpectedSymbols =
    std::variant<ExpectedSymbolsList, ExpectedSymbolsCallback>;

void expectSymbols(
    const LspServices& services, const ExpectedSymbols& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
