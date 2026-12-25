#include "cursiv/engine/grammar/Worklist.hpp"

#include <cstdint>
#include <string>
#include <vector>

#include "cursiv/Check.hpp"

namespace {

using namespace cursiv::engine::gen;

template <class T>
void interned_lists_keep_their_first_place(const T& first, const T& second) {
  std::vector<T> words{second};
  Interned<std::vector<T>> known(words);
  CHECK(known.size() == 0);
  CHECK(known.offsets() == std::vector<std::uint32_t>({1}));
  CHECK(known.number({first, second}) == 1);
  CHECK(known.number({}) == 2);
  CHECK(known.number({first}) == 3);
  CHECK(known.at({first, second}) == 1);
  CHECK(known.at({}) == 3);
  CHECK(known.at({first}) == 3);
  words.reserve(words.capacity() + 1);
  words.push_back(second);
  CHECK(known.number({first}) == 3);
  CHECK(known.number({}) == 2);
  CHECK(known.number({first, second}) == 1);
  CHECK(known.number({second}) == 4);
  CHECK(known.at({second}) == 5);
  CHECK(known.size() == 4);
  CHECK(known.offsets() == std::vector<std::uint32_t>({1, 3, 3, 5, 6}));
  CHECK(words ==
        std::vector<T>({second, first, second, first, second, second}));
}

}  // namespace

int main() {
  interned_lists_keep_their_first_place<std::uint16_t>(7, 3);
  interned_lists_keep_their_first_place(std::string("a"), std::string("b"));
  interned_lists_keep_their_first_place(std::string(64, 'a') + "x",
                                        std::string(64, 'a') + "y");
  return cursiv::test::report("Worklist_test");
}
