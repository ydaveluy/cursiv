#include "cursiv/ExpectedFoldings.hpp"

#include <algorithm>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::kModel;
using support::passes;
using World = support::ModuleWorld;

void the_multi_line_record_is_foldable() {
  World world;
  // One fold: the entity's three lines, the closing brace left visible. The
  // document's own root is never one.
  const ct::ExpectedFoldings input{.text =
                                       "datatype String\n"
                                       "<|entity Person {\n"
                                       "  name: String|>\n"
                                       "}\n"};
  CHECK(passes([&] { ct::expectFoldings(world.language, input); }));
  CHECK(!passes([&] {
    ct::expectFoldings(world.language, {.text = "datatype String\n"
                                                "<|entity Person {|>\n"
                                                "  name: String\n"
                                                "}\n"});
  }));
  CHECK(!passes([&] {
    ct::expectFoldings(world.language, {.text = std::string(kModel)});
  }));

  // Folds that open on one line keep the order of the provider.
  struct OneLine final : cursiv::FoldingRangeProvider {
    [[nodiscard]] std::vector<lsp::FoldingRange> getFoldingRanges(
        const cursiv::Document&,
        const cursiv::CancellationToken&) const override {
      std::vector<lsp::FoldingRange> folds(40);
      for (std::uint32_t i = 0; i < folds.size(); ++i) folds[i].endLine = i;
      return folds;
    }
  };
  world.language.foldingRangeProvider = std::make_unique<OneLine>();
  ct::expectFoldings(
      world.language,
      {.text = "datatype String\n",
       .assertion = [](std::span<const lsp::FoldingRange> folds, auto) {
         CHECK(std::ranges::is_sorted(folds, {}, &lsp::FoldingRange::endLine));
       }});
}

}  // namespace

int main() {
  the_multi_line_record_is_foldable();
  return cursiv::test::report("ExpectedFoldings_test");
}
