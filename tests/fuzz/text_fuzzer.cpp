// libFuzzer over arbitrary text: the parser reads or repairs it, and what it
// writes must be a tree over that text.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "cursiv/ParseHelper.hpp"
#include CURSIV_FUZZ_MODULE_HEADER

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  static const auto parser = CURSIV_FUZZ_MODULE::createParser();
  cursiv::test::expectValidTree(
      *parser, {reinterpret_cast<const char*>(data), size}, CURSIV_FUZZ_NAME);
  return 0;
}
