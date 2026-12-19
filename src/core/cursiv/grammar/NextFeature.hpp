#pragma once

#include <cstdint>
#include <string_view>

#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"

// One thing that may be written at a point, and the context the grammar gives
// it. Readings of one token that fill different members are one entry each.

namespace cursiv {

struct NextFeature {
  // The terminal that may come -- a literal to insert, a token category to
  // name -- as the engine numbers it: what `Grammar::terminalSpellings` reads.
  std::uint16_t feature = kNoElement;
  // The declaration written by this token, with its optional restriction.
  const PropertyMetaData* property = nullptr;
  const ReferenceFilter* narrow = nullptr;
  // The caret is at the start of the rule that writes the member: none of its
  // tokens is before the caret, so its node is not in the tree yet.
  bool entered = false;

  [[nodiscard]] std::string_view propertyName() const noexcept {
    return property != nullptr ? property->name : std::string_view{};
  }

  bool operator==(const NextFeature&) const = default;
};

}  // namespace cursiv
