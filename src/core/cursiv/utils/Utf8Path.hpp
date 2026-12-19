#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace cursiv::detail {

// UTF-8 text as a path, and a path's UTF-8 text back. The narrow forms read the
// ANSI code page on Windows; these keep every name, and change nothing
// elsewhere.
inline std::filesystem::path utf8_path(std::string_view text) {
  return std::filesystem::path(std::u8string_view(
      reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

inline std::string utf8_text(const std::u8string& text) {
  return {reinterpret_cast<const char*>(text.data()), text.size()};
}

}  // namespace cursiv::detail
