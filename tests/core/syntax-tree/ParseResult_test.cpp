#include "cursiv/syntax-tree/ParseResult.hpp"

#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/WorkspaceWorld.hpp"

namespace {

// What was moved from holds no tree and says so, constructed or assigned.
void a_moved_result_leaves_an_empty_one() {
  const support::CoreWorkspace world;
  auto first = world.ws->parser->parse("datatype A", cursiv::kNoCancel);
  CHECK(first.accepted && first);
  auto second = std::move(first);
  // NOLINTNEXTLINE(bugprone-use-after-move): what is tested
  CHECK(!first.accepted && !first && first.value == nullptr);
  CHECK(second.accepted && second);
  first = std::move(second);
  // NOLINTNEXTLINE(bugprone-use-after-move): what is tested
  CHECK(!second.accepted && !second && second.value == nullptr);
  CHECK(first.accepted && first);
}

}  // namespace

int main() {
  a_moved_result_leaves_an_empty_one();
  return cursiv::test::report("ParseResult_test");
}
