#include "cursiv/engine/lexer/CharClass.hpp"

#include "cursiv/text/unicode/UnicodeProperty.hpp"
#include "cursiv/text/unicode/UnicodeRanges.hpp"

namespace cursiv::engine::gen {

detail::ClassRanges class_of(std::uint64_t props, bool complement,
                             std::string_view spec) {
  static const detail::ClassRanges surrogates{{{0xD800, 0xDFFF}}};
  auto chars = detail::ClassRanges::of(spec);
  const bool invalid = chars.holdsInvalid != complement;
  for (unsigned i = 0; i < static_cast<unsigned>(unicode::Property::Count); ++i)
    if ((props >> i) & 1)
      chars.r.insert(chars.r.end(), unicode::kTables[i].begin(),
                     unicode::kTables[i].end());
  if (complement) chars.r.push_back(surrogates.r.front());
  chars.merge();
  auto scalars = complement ? chars.complemented() : chars.minus(surrogates);
  scalars.holdsInvalid = invalid;
  return scalars;
}

}  // namespace cursiv::engine::gen
