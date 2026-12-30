#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "cursiv/completion/FuzzyMatcher.hpp"

// Case-insensitive subsequence whose first character starts a word: `GK` finds
// `GrammarKeyword`, and `inv` finds `shop.Invoice`. The nearest text is the one
// that skips the least before the match ends, then the shortest.

namespace cursiv {

class DefaultFuzzyMatcher : public FuzzyMatcher {
 public:
  [[nodiscard]] std::optional<std::uint64_t> match(
      std::string_view query, std::string_view text) const override;

 protected:
  // A camelCase capital (`aB`), or the character after an ASCII one that is
  // neither a letter nor a digit, unless it repeats it.
  [[nodiscard]] virtual bool isWordTransition(char32_t previous,
                                              char32_t current) const noexcept;
};

}  // namespace cursiv
