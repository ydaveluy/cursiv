#pragma once

#include <filesystem>
#include <string_view>

namespace support {

// An empty folder in the test's own build directory: a fixed name in /tmp
// collides between two runs sharing one machine.
inline std::filesystem::path scratch_folder(std::string_view name) {
  const auto dir = std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / name;
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

}  // namespace support
