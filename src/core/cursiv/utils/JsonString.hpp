#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

namespace cursiv::detail {

// The first of eight bytes that a JSON string does not hold as it is: a quote,
// a backslash, a control character or, when `Ascii` is set, a byte of 0x80 or
// more. Eight when there is none.
template <bool Ascii>
[[nodiscard]] inline int json_special_byte(const char* text) noexcept {
  constexpr std::uint64_t ones = 0x0101010101010101;
  constexpr std::uint64_t low = ones * 0x7F;
  std::uint64_t word;
  std::memcpy(&word, text, sizeof word);
  // A sum sets the high bit of each byte that is not the one looked for.
  const std::uint64_t quote = ((word & low) ^ ones * '"') + low;
  const std::uint64_t backslash = ((word & low) ^ ones * '\\') + low;
  const std::uint64_t printable = (word & ones * 0x60) + low;
  const std::uint64_t plain = quote & backslash & printable;
  const std::uint64_t found =
      (Ascii ? ~plain | word : ~plain & ~word) & ones * 0x80;
  if constexpr (std::endian::native == std::endian::little)
    return std::countr_zero(found) / 8;
  else
    return std::countl_zero(found) / 8;
}

template <bool Ascii>
[[nodiscard]] inline bool json_special(char c) noexcept {
  const auto byte = static_cast<unsigned char>(c);
  return byte < 0x20 || c == '"' || c == '\\' || (Ascii && byte >= 0x80);
}

}  // namespace cursiv::detail
