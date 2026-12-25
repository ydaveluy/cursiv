// How much longer a time bound is for code built without optimisation.
#pragma once

namespace support {

#ifdef NDEBUG
inline constexpr int kSlowdown = 1;
#else
inline constexpr int kSlowdown = 10;
#endif

}  // namespace support
