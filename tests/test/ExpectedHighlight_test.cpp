

#include "cursiv/ExpectedHighlight.hpp"

#include "cursiv/Check.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void the_symbol_is_painted_where_it_stands() {
  World world;
  const ct::ExpectedHighlight input{.text =
                                        "datatype <|String|>\n"
                                        "entity Person {\n"
                                        "  name: <|><|String|>\n"
                                        "}\n",
                                    .index = 0};
  CHECK(passes([&] { ct::expectHighlight(world.language, input); }));
  // 'String' stands twice, and one of them is not marked.
  CHECK(!passes([&] {
    ct::expectHighlight(world.language, {.text = "datatype String\n"
                                                 "entity Person {\n"
                                                 "  name: <|><|String|>\n"
                                                 "}\n"});
  }));
}

}  // namespace

int main() {
  the_symbol_is_painted_where_it_stands();
  return cursiv::test::report("ExpectedHighlight_test");
}
