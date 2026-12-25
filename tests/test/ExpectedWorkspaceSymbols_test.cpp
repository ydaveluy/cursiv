#include "cursiv/ExpectedWorkspaceSymbols.hpp"

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/symbols/WorkspaceSymbolProvider.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void the_workspace_query_reads_the_index() {
  World world;
  (void)ct::parseDocument(world.language, "entity Person {\n}\n");

  CHECK(passes([&] {
    ct::expectWorkspaceSymbols(
        world.shared, ct::ExpectedWorkspaceSymbolsList{
                          .query = "Person", .expectedSymbols = {"Person"}});
  }));
  CHECK(!passes([&] {
    ct::expectWorkspaceSymbols(
        world.shared,
        ct::ExpectedWorkspaceSymbolsList{.query = "Person",
                                         .expectedSymbols = {"", "Person"}});
  }));

  CHECK(passes([&] {
    ct::expectWorkspaceSymbols(
        world.shared,
        ct::ExpectedWorkspaceSymbolsList{.query = "Person",
                                         .expectedSymbols = {"Person"},
                                         .match = ct::SymbolMatch::ExactSet});
  }));
  // Two symbols of one name are two answers.
  (void)ct::parseDocument(world.language, "entity Person {\n}\n");
  const auto matches = [&](ct::SymbolMatch match, std::size_t persons) {
    return passes([&] {
      ct::expectWorkspaceSymbols(
          world.shared,
          ct::ExpectedWorkspaceSymbolsList{
              .query = "Person",
              .expectedSymbols = std::vector<std::string>(persons, "Person"),
              .match = match});
    });
  };
  CHECK(!matches(ct::SymbolMatch::ExactSet, 1));
  CHECK(matches(ct::SymbolMatch::ExactSet, 2));
  CHECK(matches(ct::SymbolMatch::Contains, 1));
  CHECK(matches(ct::SymbolMatch::Contains, 2));
  CHECK(!matches(ct::SymbolMatch::Contains, 3));
  CHECK(!passes([&] {
    ct::expectWorkspaceSymbols(
        world.shared, ct::ExpectedWorkspaceSymbolsList{
                          .query = "Person",
                          .match = ct::SymbolMatch::Contains,
                          .kinds = {{"Person", lsp::SymbolKind::File}}});
  }));
  struct TwoKinds final : cursiv::WorkspaceSymbolProvider {
    std::vector<lsp::WorkspaceSymbol> getSymbols(
        std::string_view, const cursiv::CancellationToken&) const override {
      std::vector<lsp::WorkspaceSymbol> two(2);
      two[0].name = two[1].name = "Person";
      two[0].kind = lsp::SymbolKind::Class;
      two[1].kind = lsp::SymbolKind::Enum;
      return two;
    }
  };
  World twice;
  twice.shared.workspaceSymbolProvider = std::make_unique<TwoKinds>();
  for (const auto& [kind, found] : {std::pair{lsp::SymbolKind::Class, true},
                                    {lsp::SymbolKind::Enum, true},
                                    {lsp::SymbolKind::File, false}})
    CHECK(found == passes([&] {
            ct::expectWorkspaceSymbols(twice.shared,
                                       ct::ExpectedWorkspaceSymbolsList{
                                           .match = ct::SymbolMatch::Contains,
                                           .kinds = {{"Person", kind}}});
          }));
  std::size_t count = 1;
  ct::expectWorkspaceSymbols(
      world.shared,
      ct::ExpectedWorkspaceSymbolsCallback{
          .query = "zzz-nothing-declares-this",
          .assertion = [&count](std::span<const lsp::WorkspaceSymbol> symbols) {
            count = symbols.size();
          }});
  CHECK(count == 0);
}

}  // namespace

int main() {
  the_workspace_query_reads_the_index();
  return cursiv::test::report("ExpectedWorkspaceSymbols_test");
}
