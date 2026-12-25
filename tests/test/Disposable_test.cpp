
#include "cursiv/Disposable.hpp"

#include <utility>

#include "cursiv/Check.hpp"

namespace ct = cursiv::test;

namespace {

void a_cleanup_runs_once() {
  int runs = 0;
  const auto counted = [&runs] { return ct::Disposable([&runs] { ++runs; }); };
  {
    ct::Disposable once = counted();
    once.dispose();
    once.dispose();
    CHECK(runs == 1);
    // A moved cleanup is its new owner's, and the one it replaces runs.
    once = counted();
    ct::Disposable other = counted();
    once = std::move(other);
    CHECK(runs == 2);
  }
  CHECK(runs == 3);
}

}  // namespace

int main() {
  a_cleanup_runs_once();
  return cursiv::test::report("Disposable_test");
}
