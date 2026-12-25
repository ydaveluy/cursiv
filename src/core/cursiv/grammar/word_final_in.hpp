// Whether a spelling ends in the word class, so a `kw<>` of it states the
// boundary: its last scalar against the class. A `kw<"(">` states none, or
// `(a` would be refused.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "cursiv/text/ClassRanges.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeProperty.hpp"
#include "cursiv/text/unicode/UnicodeRange.hpp"
#include "cursiv/text/unicode/UnicodeRanges.hpp"
#include "cursiv/utils/CaseFold.hpp"

namespace cursiv::detail {

// Whether the class of properties `m` and scalars `spelled`, complemented where
// `n`, holds `cp`.
constexpr bool class_holds(std::uint64_t m, bool n, const ClassRanges& spelled,
                           char32_t cp) {
  bool in = unicode::within(spelled.r.data(), spelled.r.size(), cp);
  for (unsigned i = 0;
       !in && i < static_cast<unsigned>(unicode::Property::Count); ++i)
    if ((m >> i) & 1)
      in = unicode::within(unicode::kTables[i].data(),
                           unicode::kTables[i].size(), cp);
  return in != n;
}

// With `ci`, every case of the last letter is asked: `ikw<"if">` also
// matches `IF`.
constexpr bool word_final_in(std::string_view s, std::uint64_t m, bool n,
                             std::string_view spec, bool ci) {
  if (s.empty()) return false;
  const char32_t u = last_scalar(s);
  if (u == kNoScalar) return false;
  const auto spelled = ClassRanges::of(spec);
  if (class_holds(m, n, spelled, u)) return true;
  bool held = false;
  if (ci)
    for_each_other_case(u, [&](char32_t other) {
      held = held || class_holds(m, n, spelled, other);
    });
  return held;
}

}  // namespace cursiv::detail
