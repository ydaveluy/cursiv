#pragma once

#include <cstdint>
#include <string_view>

#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv {

// The spelling is borrowed for the lookup, from the first scope to the index.
struct NameQuery {
  CURSIV_ALWAYS_INLINE NameQuery(std::string_view text,
                                 bool caseSensitive) noexcept
      : name(text), hash(foldedHash(text)), exact(caseSensitive) {}

  [[nodiscard]] bool matches(std::string_view candidate) const noexcept {
    return detail::name_match(candidate, name, exact) !=
           detail::NameMatch::None;
  }

  const std::string_view name;
  const std::uint64_t hash;
  const bool exact;
};

}  // namespace cursiv
