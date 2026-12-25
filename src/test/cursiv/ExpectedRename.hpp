// `textDocument/prepareRename` then `textDocument/rename`: the caret at one
// marked index, and every span the workspace edit must rewrite marked as a
// range. Both refusals of the protocol are states of the same check.
#pragma once

#include <cstddef>
#include <source_location>
#include <string>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ReplacedIndices.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct ExpectedRename {
  std::string text{};
  std::size_t index = 0;
  std::string newName{};
  // Nothing renamable under the caret: no edit box, no edit. The text marks no
  // range then.
  bool nothingUnderCaret = false;
  // The box opens and the rename is refused with an error, the new name not
  // being a name of this language.
  bool nameRefused = false;
  ParseHelperOptions parseOptions{};
  MarkerSyntax markers{};
};

void expectRename(
    const LspServices& services, const ExpectedRename& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
