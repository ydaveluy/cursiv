// Check the tree and probe completion at one position in each input.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

#include "cursiv/ParseHelper.hpp"
#include "cursiv/parser/Parser.hpp"
#include CURSIV_FUZZ_MODULE_HEADER

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  static const auto parser = CURSIV_FUZZ_MODULE::createParser();
  const std::string_view text{reinterpret_cast<const char*>(data), size};
  const auto result =
      cursiv::test::expectValidTree(*parser, text, CURSIV_FUZZ_NAME);
  const auto at = static_cast<cursiv::TextOffset>(
      std::hash<std::string_view>{}(text) % (size + 1));
  std::vector<cursiv::NextFeature> next;
  parser->nextFeaturesAt(result.cst(), at, at, next, cursiv::kNoCancel);
  return 0;
}
