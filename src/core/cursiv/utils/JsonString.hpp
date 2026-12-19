#pragma once

#include <cstddef>
#include <string_view>

#include "cursiv/utils/Utf8.hpp"

namespace cursiv::detail {

// Emit the contents between JSON quotes, replacing each ill-formed UTF-8
// subpart once. Plain spans pass through without copying.
template <class Write>
void escape_json_string(std::string_view text, Write write,
                        std::string_view replacement = "\xEF\xBF\xBD") {
  constexpr std::string_view hex = "0123456789ABCDEF";
  std::size_t plain = 0;
  for (std::size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c >= 0x80) {
      const auto step = utf8_step(text.data() + i, text.size() - i);
      if (!step.wellFormed) {
        if (plain < i) write(text.substr(plain, i - plain));
        write(replacement);
        plain = i + step.bytes;
      }
      i += step.bytes;
      continue;
    }
    if (c < 0x20 || c == '"' || c == '\\') {
      if (plain < i) write(text.substr(plain, i - plain));
      switch (c) {
        case '"':
          write(R"(\")");
          break;
        case '\\':
          write(R"(\\)");
          break;
        case '\b':
          write(R"(\b)");
          break;
        case '\f':
          write(R"(\f)");
          break;
        case '\n':
          write(R"(\n)");
          break;
        case '\r':
          write(R"(\r)");
          break;
        case '\t':
          write(R"(\t)");
          break;
        default: {
          const char escape[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
          write(std::string_view(escape, sizeof escape));
        }
      }
      plain = i + 1;
    }
    ++i;
  }
  if (plain < text.size()) write(text.substr(plain));
}

}  // namespace cursiv::detail
