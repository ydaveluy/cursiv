
#include "cursiv/ExpectedHover.hpp"

#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/TextPredicate.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void the_prose_of_a_declaration_reaches_its_use() {
  World world;
  constexpr std::string_view kDocumented =
      "/** The text. */\n"
      "datatype String\n"
      "entity Person {\n"
      "  name: <|>String\n"
      "}\n";
  CHECK(passes([&] {
    ct::expectHover(world.language,
                    {.text = std::string(kDocumented), .hover = "The text."});
  }));

  CHECK(passes([&] {
    ct::expectHover(world.language, {.text = std::string(kDocumented),
                                     .hoverMatches = ct::contains("text")});
  }));

  // Without a hover, expecting any hover text fails.
  constexpr std::string_view kBare = "datatype String\n<|>\n";
  CHECK(passes(
      [&] { ct::expectHover(world.language, {.text = std::string(kBare)}); }));
  CHECK(!passes([&] {
    ct::expectHover(world.language,
                    {.text = std::string(kBare), .hover = "<none>"});
  }));
  const auto anything = [](std::string_view) { return true; };
  CHECK(!passes([&] {
    ct::expectHover(world.language,
                    {.text = std::string(kBare), .hoverMatches = anything});
  }));
  CHECK(!passes([&] {
    ct::expectHover(world.language, {.text = std::string(kDocumented),
                                     .hover = "Another text.",
                                     .hoverMatches = anything});
  }));
}

}  // namespace

int main() {
  the_prose_of_a_declaration_reaches_its_use();
  return cursiv::test::report("ExpectedHover_test");
}
