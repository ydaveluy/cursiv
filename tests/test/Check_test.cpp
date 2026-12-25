

#include "cursiv/Check.hpp"

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "support/ModuleWorld.hpp"

namespace ct = cursiv::test;

namespace {

using World = support::ModuleWorld;

void a_counted_failure_reaches_the_verdict() {
  World world;
  ct::countExpectations();
  const int before = cursiv::test::failures;
  ct::expectSymbols(world.language,
                    ct::ExpectedSymbolsList{.expectedSymbols = {"Nothing"}});
  const int counted = cursiv::test::failures - before;
  cursiv::test::failures = before;
  ct::setExpectFunction({});
  CHECK(counted == 1);
}

// `reached` is how far the function went.
void require_twice(bool second, int& reached) {
  REQUIRE(reached == 0);
  reached = 1;
  REQUIRE(second);
  reached = 2;
}

void a_failed_requirement_leaves_the_function() {
  int held = 0;
  require_twice(true, held);
  CHECK(held == 2);
  const int before = cursiv::test::failures;
  int broken = 0;
  require_twice(false, broken);
  const int counted = cursiv::test::failures - before;
  cursiv::test::failures = before;
  CHECK(counted == 1);
  CHECK(broken == 1);
}

}  // namespace

int main() {
  a_counted_failure_reaches_the_verdict();
  a_failed_requirement_leaves_the_function();
  return cursiv::test::report("Check_test");
}
