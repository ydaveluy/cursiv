// What the process holds at a phase boundary: two readings subtract into what
// a phase made resident. Compare one language across binaries, never two
// languages of one run.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cursiv::bench::detail {

// Resident bytes now, and the highest this process has held. Each figure is
// zero and invalid where the platform does not answer it; the other columns
// stay.
struct RssSample {
  // Signed so the stages sum to the total, as a phase may give back more than
  // it took; 64-bit because a WASI module reads its 64-bit host process.
  std::int64_t current = 0;
  std::uint64_t peak = 0;
  bool valid = false;
  bool peakValid = false;
};

// Resets the process's high-water mark by writing `5` to `clear_refs`, once
// per build. When refused, the peak is the whole process's.
inline bool rss_reset() noexcept {
#if defined(__linux__) || defined(__wasi__)
  std::FILE* const f = std::fopen("/proc/self/clear_refs", "w");
  if (f == nullptr) return false;
  const bool ok = std::fputs("5\n", f) >= 0;
  return std::fclose(f) == 0 && ok;
#else
  return false;
#endif
}

// `VmRSS` is the level and `VmHWM` the peak. A WASI module run by a Linux host
// reads its host process the same way.
[[nodiscard]] inline RssSample rss_now() noexcept {
  RssSample s;
#if defined(__linux__) || defined(__wasi__)
  std::FILE* const f = std::fopen("/proc/self/status", "r");
  if (f == nullptr) return s;
  char line[256];
  while (std::fgets(line, sizeof line, f) != nullptr) {
    if (std::strncmp(line, "VmRSS:", 6) == 0) {
      s.current = std::strtoll(line + 6, nullptr, 10) * 1024;
      s.valid = true;
    } else if (std::strncmp(line, "VmHWM:", 6) == 0) {
      s.peak = std::strtoull(line + 6, nullptr, 10) * 1024;
      s.peakValid = true;
    }
  }
  std::fclose(f);
#endif
  return s;
}

// What the phase made resident, and the highest level it reached above its
// start.
[[nodiscard]] inline RssSample rss_delta(const RssSample& from,
                                         const RssSample& to) noexcept {
  RssSample s;
  if (!from.valid || !to.valid) return s;
  s.current = to.current - from.current;
  const auto start = static_cast<std::uint64_t>(from.current);
  s.peak = to.peak > start ? to.peak - start : 0;
  s.valid = true;
  s.peakValid = to.peakValid;
  return s;
}

}  // namespace cursiv::bench::detail
