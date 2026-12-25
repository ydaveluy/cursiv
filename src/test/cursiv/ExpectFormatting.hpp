// Document, range or on-type formatting edits must turn `before` into `after`.
#pragma once

#include <optional>
#include <source_location>
#include <string>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Range.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectFormatting {
  std::string before{};
  std::string after{};
  ParseHelperOptions parseOptions{};
  // Present restricts the formatter to that range.
  std::optional<Range> range{};
  // Absent formats with four spaces per level.
  std::optional<lsp::FormattingOptions> options{};
  // The character just typed: a marker in `before` is then the caret after it.
  std::optional<std::string> onType{};
  // How `before` spells that caret. No range is read.
  MarkerSyntax markers{};
};

void expectFormatting(
    const LspServices& services, const ExpectFormatting& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
