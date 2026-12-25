#include "cursiv/ExpectFormatting.hpp"

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void the_formatter_reaches_the_shape_the_language_wants() {
  World world;
  lsp::FormattingOptions twoSpaces;
  twoSpaces.insertSpaces = true;
  twoSpaces.tabSize = 2;
  const ct::ExpectFormatting input{.before =
                                       "entity   Person{\n"
                                       "name   :String\n"
                                       "}\n"
                                       "datatype     String\n",
                                   .after =
                                       "entity Person {\n"
                                       "  name: String\n"
                                       "}\n"
                                       "datatype String\n",
                                   .options = twoSpaces};
  CHECK(passes([&] { ct::expectFormatting(world.language, input); }));
  auto wrong = input;
  wrong.after = input.before;
  CHECK(!passes([&] { ct::expectFormatting(world.language, wrong); }));
  auto onType = input;
  onType.onType = "}";
  CHECK(!passes([&] { ct::expectFormatting(world.language, onType); }));
  onType.before += "<|>";
  onType.range.emplace();
  CHECK(!passes([&] { ct::expectFormatting(world.language, onType); }));
  CHECK(world.shared.documents->all().empty());
}

}  // namespace

int main() {
  the_formatter_reaches_the_shape_the_language_wants();
  return cursiv::test::report("ExpectFormatting_test");
}
