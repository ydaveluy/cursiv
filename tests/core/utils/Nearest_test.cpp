#include "cursiv/utils/Nearest.hpp"

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"

namespace {

using Names = std::vector<std::string>;

// The names kept of `names`, each as far as it is long.
Names nearest_of(std::initializer_list<std::string_view> names,
                 std::size_t limit) {
  cursiv::detail::Nearest<std::string> nearest(limit);
  for (const std::string_view name : names)
    if (nearest.wants(name.size())) nearest.add(name.size(), std::string(name));
  return nearest.take();
}

void the_nearest_come_first_and_equals_keep_their_order() {
  CHECK((nearest_of({"ccc", "b1", "a", "b2", "dddd", "b3"}, 100) ==
         Names{"a", "b1", "b2", "b3", "ccc", "dddd"}));
  CHECK((nearest_of({"ccc", "b1", "a", "b2", "dddd", "b3"}, 3) ==
         Names{"a", "b1", "b2"}));
  CHECK((nearest_of({"ccc", "b1", "a"}, 1) == Names{"a"}));
  CHECK(nearest_of({}, 3).empty());
}

// Only what is nearer than the farthest kept is wanted, and replaces it: 0 ends
// a search.
void a_full_set_wants_only_what_is_nearer() {
  cursiv::detail::Nearest<int> nearest(2);
  CHECK(nearest.wants(9));
  CHECK(!nearest.add(9, 1));
  CHECK(!nearest.add(5, 2));
  CHECK(!nearest.wants(9));
  CHECK(nearest.wants(8));
  CHECK(nearest.add(0, 3) == 1);
  CHECK(!nearest.wants(5));
  CHECK(nearest.add(0, 4) == 2);
  CHECK(!nearest.wants(0));
  CHECK((nearest.take() == std::vector{3, 4}));
}

void a_value_may_only_move() {
  cursiv::detail::Nearest<std::unique_ptr<int>> nearest(1);
  nearest.add(2, std::make_unique<int>(2));
  nearest.add(1, std::make_unique<int>(1));
  const auto kept = nearest.take();
  CHECK(kept.size() == 1);
  CHECK(*kept.front() == 1);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_nearest_come_first_and_equals_keep_their_order();
  a_full_set_wants_only_what_is_nearer();
  a_value_may_only_move();
  return cursiv::test::report("Nearest_test");
}
