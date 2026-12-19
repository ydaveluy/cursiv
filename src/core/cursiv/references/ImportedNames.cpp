#include "cursiv/references/ImportedNames.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace cursiv {

std::vector<std::uint64_t> ImportedNames::snapshot() const {
  std::vector<std::uint64_t> names;
  _names.forEach([&](std::uint64_t name) { names.push_back(name); });
  std::ranges::sort(names);
  return names;
}

}  // namespace cursiv
