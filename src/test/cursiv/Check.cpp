#include "cursiv/Check.hpp"

#include <fstream>
#include <ios>
#include <source_location>
#include <sstream>
#include <string>
#include <string_view>

#include "cursiv/ExpectFunction.hpp"

namespace cursiv::test {

void countExpectations() {
  setExpectFunction([](std::string_view actual, std::string_view expected,
                       std::string_view message,
                       const std::source_location& at) {
    if (actual == expected) return;
    const std::string line = detail::mismatch(actual, expected, message, at);
    std::printf("FAIL %s\n", line.c_str());
    std::fflush(stdout);
    ++failures;
  });
}

std::string readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  std::ostringstream buf;
  buf << in.rdbuf();
  return buf.str();
}

}  // namespace cursiv::test
