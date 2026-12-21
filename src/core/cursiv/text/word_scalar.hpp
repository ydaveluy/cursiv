// Whether a scalar is one a word is made of: a letter (`\p{L}`), an ASCII
// digit or `_`. What a caret completes and a selection widens over.
#pragma once

#include <iterator>

#include "cursiv/text/unicode/UnicodeRange.hpp"
#include "cursiv/text/unicode/UnicodeRanges.hpp"

namespace cursiv::detail {

[[nodiscard]] inline bool word_scalar(char32_t scalar) noexcept {
  if (scalar < 0x80)
    return (scalar >= U'a' && scalar <= U'z') ||
           (scalar >= U'A' && scalar <= U'Z') ||
           (scalar >= U'0' && scalar <= U'9') || scalar == U'_';
  return unicode::within(unicode::kL, std::size(unicode::kL), scalar);
}

}  // namespace cursiv::detail
