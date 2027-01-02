// One token of a random grammar: how its author spells it, and the text it
// reads.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cursiv {

struct RgramWord {
  enum class Kind : std::uint8_t {
    literal,  // `lit<"ab">`
    keyword,  // `kw<"ab">`
    run,      // `some(cr<"ab">)`, a pattern
  };
  Kind kind = Kind::literal;
  std::string chars{};

  // Where its match at `at` ends, or `at` for none.
  std::size_t end(std::string_view text, std::size_t at) const {
    if (kind == Kind::run) {
      const auto to = text.find_first_not_of(chars, at);
      return to == std::string_view::npos ? text.size() : to;
    }
    const std::size_t to = at + chars.size();
    if (!text.substr(at).starts_with(chars)) return at;
    const bool on = to < text.size() && text[to] >= 'a' && text[to] <= 'z';
    return kind == Kind::keyword && on ? at : to;
  }
};

}  // namespace cursiv
