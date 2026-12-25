#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

// How near a name is to what the user has typed so far. A service, so a
// language can replace the rule.

namespace cursiv {

class FuzzyMatcher {
 public:
  virtual ~FuzzyMatcher() noexcept = default;

  // The distance from `query` to `text`, none where they do not match: 0 is the
  // nearest there is.
  [[nodiscard]] virtual std::optional<std::uint64_t> match(
      std::string_view query, std::string_view text) const = 0;
};

}  // namespace cursiv
