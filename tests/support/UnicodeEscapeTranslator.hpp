// A source translator that reads Java's escapes, for a language under test.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace support {

// Java's escape, reduced: a backslash, one `u` or more, four hex digits.
class UnicodeEscapeTranslator final : public cursiv::SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 cursiv::SourceTranslation& out,
                 const cursiv::CancellationToken& /*stop*/) const override {
    for (auto at = source.find("\\u"); at != std::string_view::npos;
         at = source.find("\\u", at)) {
      std::size_t p = at + 1;
      while (p < source.size() && source[p] == 'u') ++p;
      unsigned value = 0;
      unsigned digits = 0;
      for (; digits < 4 && p < source.size() &&
             std::string_view("0123456789abcdefABCDEF").find(source[p]) !=
                 std::string_view::npos;
           ++digits, ++p)
        value = value * 16 + std::stoul(std::string(1, source[p]), nullptr, 16);
      std::string spelling;
      if (digits == 4)
        cursiv::appendScalar(spelling, value);
      else
        out.error(at, p, "malformed escape");
      out.replace(at, p, spelling);
      at = p;
    }
  }
};

}  // namespace support
