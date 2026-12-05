#pragma once

#if defined(__SSE2__) || defined(__wasm_simd128__)
#include <bit>
#include <cstdint>
#include <cstring>

#include "cursiv/utils/macros.hpp"

namespace cursiv::detail {

using LaneWord = std::uint8_t __attribute__((vector_size(16)));

CURSIV_ALWAYS_INLINE inline LaneWord load_lanes(const char* p) noexcept {
  LaneWord word;
  std::memcpy(&word, p, sizeof word);
  return word;
}

// Bit i is the high bit of byte i in memory order.
CURSIV_ALWAYS_INLINE inline unsigned lane_bits(LaneWord bytes) noexcept {
  using Chars = char __attribute__((vector_size(16)));
#if defined(__SSE2__)
  return __builtin_ia32_pmovmskb128(std::bit_cast<Chars>(bytes));
#else
  return __builtin_wasm_bitmask_i8x16(std::bit_cast<Chars>(bytes));
#endif
}

}  // namespace cursiv::detail
#endif
