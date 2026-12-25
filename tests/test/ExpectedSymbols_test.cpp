#include "cursiv/ExpectedSymbols.hpp"

#include <span>
#include <string>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Types.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::kModel;
using support::passes;
using World = support::ModuleWorld;

void the_outline_names_what_the_document_declares() {
  World world;
  std::vector<std::string> names;
  const ct::ExpectedSymbolsCallback seen{
      .text = std::string(kModel),
      .assertion = [&names](std::span<const lsp::DocumentSymbol> symbols) {
        for (const lsp::DocumentSymbol& symbol : symbols)
          names.push_back(symbol.name);
      }};
  CHECK(passes([&] { ct::expectSymbols(world.language, seen); }));
  CHECK(names.size() == 2 && names[0] == "String" && names[1] == "Person");

  CHECK(passes([&] {
    ct::expectSymbols(
        world.language,
        ct::ExpectedSymbolsList{.text = std::string(kModel),
                                .expectedSymbols = {"String", "Person"}});
  }));

  // Markers are taken out before the parse, and one left unpaired fails.
  CHECK(passes([&] {
    ct::expectSymbols(
        world.language,
        ct::ExpectedSymbolsList{
            .text = "datatype <|String|>\nentity <|>Person {\n}\n",
            .expectedSymbols = {"String", "Person"}});
  }));
  CHECK(!passes([&] {
    ct::expectSymbols(world.language,
                      ct::ExpectedSymbolsList{.text = "datatype <|String\n",
                                              .expectedSymbols = {"String"}});
  }));

  // ...and a list that is wrong is refused rather than tolerated, even where
  // its names joined spell the received ones.
  for (const std::vector<std::string>& wrong :
       {std::vector<std::string>{"String"},
        std::vector<std::string>{"String, Person"},
        std::vector<std::string>{"", "String", "Person"}})
    CHECK(!passes([&] {
      ct::expectSymbols(world.language,
                        ct::ExpectedSymbolsList{.text = std::string(kModel),
                                                .expectedSymbols = wrong});
    }));
}

}  // namespace

int main() {
  the_outline_names_what_the_document_declares();
  return cursiv::test::report("ExpectedSymbols_test");
}
