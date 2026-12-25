// Decodes the delta-encoded semantic tokens back into absolute offsets and
// legend names, so a check can assert on one token near a marked range.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/ExpectedBase.hpp"
#include "cursiv/text/TextOffset.hpp"

namespace cursiv {
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

struct DecodedSemanticToken {
  TextOffset offset = 0;
  // The legend's name for the token's type.
  std::string tokenType{};
  std::uint32_t tokenModifiers = 0;
  // A slice of the decoded snapshot.
  std::string_view text{};
};

struct DecodedSemanticTokensWithRanges {
  std::vector<DecodedSemanticToken> tokens{};
  std::vector<std::pair<TextOffset, TextOffset>> ranges{};
  std::shared_ptr<const std::string> source{};
};

struct DecodedTokenOptions {
  std::size_t rangeIndex = 0;
  std::string tokenType{};
  std::optional<std::uint32_t> tokenModifiers{};
};

// The tokens of the text without its markers, with the ranges they marked.
[[nodiscard]] DecodedSemanticTokensWithRanges highlightHelper(
    const LspServices& services, const ExpectedBase& input,
    const std::source_location& at = std::source_location::current());

// Exactly one token of that type covering the marked range.
void expectSemanticToken(
    const DecodedSemanticTokensWithRanges& tokensWithRanges,
    const DecodedTokenOptions& options,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
