

#include "cursiv/ExpectedFindReferences.hpp"

#include "cursiv/Check.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void every_written_name_is_found() {
  World withoutCaret;
  CHECK(!passes([&] {
    ct::expectFindReferences(withoutCaret.language,
                             {.text = "datatype <|String|>\n"});
  }));
  World world;
  const ct::ExpectedFindReferences input{.text =
                                             "datatype <|>String\n"
                                             "entity Person {\n"
                                             "  name: <|<|>String|>\n"
                                             "}\n",
                                         .includeDeclaration = false};
  CHECK(passes([&] { ct::expectFindReferences(world.language, input); }));
}

}  // namespace

int main() {
  every_written_name_is_found();
  return cursiv::test::report("ExpectedFindReferences_test");
}
