

#include "cursiv/ExpectedSelectionRanges.hpp"

#include "cursiv/Check.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void a_selection_requires_the_exact_chain() {
  World world;
  for (const auto* text : {"datatype <|A<|>|>", "<|datatype <|A<|>|>|><||>",
                           "datatype A<|><|>", "datatype A"}) {
    CHECK(!passes([&] {
      ct::expectSelectionRanges(world.language, {.text = text},
                                cursiv::kNoCancel);
    }));
    CHECK(world.shared.documents->all().empty());
  }
  ct::expectSelectionRanges(world.language, {.text = "<|<|>|>"},
                            cursiv::kNoCancel);
}

}  // namespace

int main() {
  a_selection_requires_the_exact_chain();
  return cursiv::test::report("ExpectedSelectionRanges_test");
}
