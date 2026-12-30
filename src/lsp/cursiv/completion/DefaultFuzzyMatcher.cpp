#include "cursiv/completion/DefaultFuzzyMatcher.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "cursiv/text/scalar_at.hpp"

namespace cursiv {

namespace {

// Only ASCII letters fold; all other characters compare unchanged.
constexpr char32_t upper(char32_t c) noexcept {
  return c >= 'a' && c <= 'z' ? c - 32 : c;
}

// An ASCII character that is neither a letter nor a digit.
constexpr bool separates(char32_t c) noexcept {
  return c < 0x80 && (c < '0' || c > '9') && (upper(c) < 'A' || upper(c) > 'Z');
}

// Takes the first character off `text`. A byte that starts no well-formed
// sequence reads as U+FFFD.
char32_t take(std::string_view& text) noexcept {
  std::size_t len = 0;
  const char32_t value = scalarAt(text.data(), text.size(), len);
  text.remove_prefix(len != 0 ? len : 1);
  return len != 0 ? value : U'\uFFFD';
}

}  // namespace

bool DefaultFuzzyMatcher::isWordTransition(char32_t previous,
                                           char32_t current) const noexcept {
  const bool lowerToUpper =
      previous >= 'a' && previous <= 'z' && current >= 'A' && current <= 'Z';
  return lowerToUpper || (separates(previous) && current != previous);
}

std::optional<std::uint64_t> DefaultFuzzyMatcher::match(
    std::string_view query, std::string_view text) const {
  if (query.empty()) return 0;

  bool anchored = false;
  bool first = true;
  std::uint64_t skipped = 0;
  char32_t previous = 0;
  char32_t wanted = take(query);
  while (!text.empty()) {
    const char32_t here = take(text);
    // The anchor is found once and never lost: after it, every further
    // character of the query may sit anywhere later in the text.
    if (upper(here) == upper(wanted) &&
        (anchored || first || isWordTransition(previous, here))) {
      if (query.empty()) return skipped << 32 | text.size();
      anchored = true;
      wanted = take(query);
    } else {
      ++skipped;
    }
    previous = here;
    first = false;
  }
  return std::nullopt;
}

}  // namespace cursiv
