#include "cursiv/symbols/DefaultWorkspaceSymbolProvider.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/TestWorkspace.hpp"
#include "cursiv/completion/DefaultFuzzyMatcher.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/symbols/WorkspaceSymbolProvider.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "support/ModuleWorld.hpp"
#include "support/SessionClient.hpp"
#include "support/Throws.hpp"
#include "support/UnplacedNames.hpp"
#include "support/WorkspaceWorld.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

using support::UnplacedNames;

using World = support::LspWorkspace;

constexpr std::string_view kModel = support::kPackage;

// The workspace symbols that `query` finds, by name.
void expect_found(
    const World& world, std::string query, std::vector<std::string> names,
    const std::source_location& at = std::source_location::current()) {
  ct::expectWorkspaceSymbols(
      world.shared,
      ct::ExpectedWorkspaceSymbolsList{.query = std::move(query),
                                       .expectedSymbols = std::move(names)},
      at);
}

// A query that matches nothing gives an empty list, not every symbol.
void a_query_that_matches_nothing_answers_nothing() {
  const World world;
  cursiv::CancellationTokenSource cancelled;
  cancelled.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.shared.workspaceSymbolProvider->getSymbols(
        "", cancelled.get_token());
  }));
  (void)world.built("file:///w/a.ws", std::string(kModel));
  // `kModel` exports only its package, so `Person` is declared at the top of a
  // second document.
  (void)world.built("file:///w/b.ws", "entity Person {\n}\n");
  expect_found(world, "Person", {"Person"});
  expect_found(world, "zzz-nothing-declares-this", {});
}

void a_qualified_name_is_found_by_its_simple_name() {
  const support::ModuleWorld world;
  (void)world.built({{"file:///w/a.ws",
                      "package shop.orders {\n  entity Invoice {\n  }\n}\n"}});
  ct::expectWorkspaceSymbols(
      world.shared,
      ct::ExpectedWorkspaceSymbolsList{
          .query = "Invoice", .expectedSymbols = {"shop.orders.Invoice"}});
}

// The matcher reads the query in lower case, and the name as written.
void the_matcher_reads_a_folded_query() {
  struct Matcher final : cursiv::DefaultFuzzyMatcher {
    std::optional<std::uint64_t> match(std::string_view query,
                                       std::string_view text) const override {
      if (query != "person" || text != "Person") return std::nullopt;
      return 0;
    }
  };
  World world;
  world.shared.fuzzyMatcher = std::make_unique<Matcher>();
  (void)world.built("file:///w/a.ws", "entity Person {}\n");
  expect_found(world, "PeRsOn", {"Person"});
}

// A client gets the first thousand symbols of a query that matches more.
void a_wide_query_is_cut() {
  const World world;
  std::string text;
  for (int i = 0; i < 1100; ++i)
    text += "datatype D" + std::to_string(i) + "\n";
  (void)world.built("file:///w/a.ws", text);
  const auto symbols =
      world.shared.workspaceSymbolProvider->getSymbols("", cursiv::kNoCancel);
  CHECK(symbols.size() == 1000 && symbols.back().name == "D999");
  expect_found(world, "D1099", {"D1099"});
}

// The symbols nearest to the query are kept, and come first.
void the_nearest_symbols_are_kept() {
  const World world;
  std::string text;
  for (int i = 0; i < 1100; ++i)
    text += "datatype MyItem" + std::to_string(i) + "\n";
  (void)world.built("file:///w/a.ws",
                    text + "datatype ItemList\ndatatype Item\n");
  const auto symbols = world.shared.workspaceSymbolProvider->getSymbols(
      "item", cursiv::kNoCancel);
  CHECK(symbols.size() == 1000);
  CHECK(symbols[0].name == "Item" && symbols[1].name == "ItemList" &&
        symbols[2].name == "MyItem0");
}

// Only ASCII letters are folded: a name written exactly is found, whatever its
// other letters.
void a_name_past_ascii_is_found_as_written() {
  const World world;
  (void)world.built("file:///w/a.ws", "datatype École\n");
  expect_found(world, "École", {"École"});
}

// A symbol needs a place to go to: a name that is not written gives none.
void a_name_that_is_not_written_is_not_found() {
  const World world;
  (void)world.built("file:///w/a.ws", "entity Person {}\n");
  expect_found(world, "Person", {"Person"});
  world.ws->nameProvider = std::make_unique<UnplacedNames>(*world.ws);
  expect_found(world, "Person", {});
}

// Sets a container name on every symbol.
struct ContainerNaming final : cursiv::DefaultWorkspaceSymbolProvider {
  using DefaultWorkspaceSymbolProvider::DefaultWorkspaceSymbolProvider;

 protected:
  [[nodiscard]] std::optional<lsp::WorkspaceSymbol> getWorkspaceSymbol(
      const cursiv::AstNodeDescription& description,
      const cursiv::CancellationToken& token) const override {
    std::optional<lsp::WorkspaceSymbol> symbol =
        DefaultWorkspaceSymbolProvider::getWorkspaceSymbol(description, token);
    if (symbol.has_value()) symbol->containerName = std::string("named");
    return symbol;
  }
};

// A language overrides `getWorkspaceSymbol` to change one symbol without
// rewriting the index walk; the symbol keeps its own document's location.
void one_symbol_is_changed_through_get_workspace_symbol() {
  World world;
  world.shared.workspaceSymbolProvider =
      std::make_unique<ContainerNaming>(world.shared);
  (void)world.built("file:///w/b.ws", "entity Person {\n}\n");
  const std::vector<lsp::WorkspaceSymbol> symbols =
      world.shared.workspaceSymbolProvider->getSymbols("Person",
                                                       cursiv::kNoCancel);
  CHECK(!symbols.empty());
  for (const lsp::WorkspaceSymbol& symbol : symbols) {
    CHECK(symbol.containerName.has_value() && *symbol.containerName == "named");
    const auto* located = std::get_if<lsp::Location>(&symbol.location);
    CHECK(located != nullptr && located->uri == "file:///w/b.ws");
  }
}

struct ResolvingProvider final : cursiv::WorkspaceSymbolProvider {
  [[nodiscard]] std::vector<lsp::WorkspaceSymbol> getSymbols(
      std::string_view query, const cursiv::CancellationToken&) const override {
    lsp::WorkspaceSymbol symbol;
    symbol.name = query.empty() ? "Person" : std::string(query);
    symbol.location = lsp::LocationUriOnly{"file:///w/a.ws"};
    return {std::move(symbol)};
  }
  [[nodiscard]] bool resolvesSymbols() const noexcept override { return true; }
  [[nodiscard]] lsp::WorkspaceSymbol resolveSymbol(
      lsp::WorkspaceSymbol symbol,
      const cursiv::CancellationToken&) const override {
    if (symbol.name == "Gone") return symbol;
    symbol.containerName = std::string("resolved");
    symbol.location = lsp::Location{"file:///w/a.ws", {{5, 9}, {5, 15}}};
    return symbol;
  }
};

[[nodiscard]] bool announces_resolve(const lsp::InitializeResult& result) {
  if (!result.capabilities.workspaceSymbolProvider.has_value()) return false;
  const auto* options = std::get_if<lsp::WorkspaceSymbolOptions>(
      &*result.capabilities.workspaceSymbolProvider);
  return options != nullptr && options->resolveProvider == true;
}

// A resolving provider is announced and reached through the resolve request;
// the default does not resolve and returns the symbol unchanged.
void a_resolving_provider_is_announced_and_reached() {
  lsp::InitializeParams handshake;
  lsp::WorkspaceSymbol symbol;
  symbol.name = "Person";
  symbol.location = lsp::LocationUriOnly{"file:///w/a.ws"};

  struct Resolving : World {
    Resolving() {
      shared.workspaceSymbolProvider = std::make_unique<ResolvingProvider>();
    }
  };
  const auto query = [](support::SessionClient& client, std::string name) {
    lsp::WorkspaceSymbolParams params;
    params.query = std::move(name);
    return client.ask<lsp::WorkspaceSymbolRequest>(params).value();
  };
  Resolving ranging;
  support::SessionClient older(ranging.shared);
  CHECK(announces_resolve(older.initialize(handshake)));
  (void)ranging.built("file:///w/a.ws", std::string(kModel));
  // Sent with its range, the symbol reads as the protocol's older form.
  const auto eager = query(older, {});
  const auto* const ranged =
      std::get_if<std::vector<lsp::SymbolInformation>>(&eager);
  CHECK(ranged != nullptr && ranged->size() == 1);
  if (ranged != nullptr && ranged->size() == 1)
    CHECK(ranged->front().location.range.start.line == 5 &&
          ranged->front().location.range.start.character == 9);
  CHECK(std::visit([](const auto& found) { return found.empty(); },
                   query(older, "Gone")));
  handshake.capabilities.workspace.emplace()
      .symbol.emplace()
      .resolveSupport.emplace()
      .properties = {"location.range"};
  Resolving resolving;
  support::SessionClient client(resolving.shared);
  (void)client.initialize(handshake);
  (void)resolving.built("file:///w/a.ws", std::string(kModel));
  const auto deferred = query(client, {});
  const auto* const bare =
      std::get_if<std::vector<lsp::WorkspaceSymbol>>(&deferred);
  CHECK(bare != nullptr && bare->size() == 1 &&
        std::holds_alternative<lsp::LocationUriOnly>(bare->front().location));
  CHECK(client.ask<lsp::WorkspaceSymbolResolveRequest>(symbol).containerName ==
        "resolved");

  World plain;
  support::SessionClient other(plain.shared);
  const lsp::InitializeResult silent = other.initialize(handshake);
  CHECK(silent.capabilities.workspaceSymbolProvider.has_value());
  CHECK(!announces_resolve(silent));
  (void)plain.built("file:///w/a.ws", std::string(kModel));
  CHECK(!other.ask<lsp::WorkspaceSymbolResolveRequest>(symbol)
             .containerName.has_value());
}

// A hit selects the name, not the declaration it opens -- whether the name
// is one token or a data-type rule's whole match.
void a_workspace_symbol_ranges_over_its_name() {
  const World world;
  ct::TestWorkspace fixture(world.shared);
  fixture.parse({{"file:///w/a.ws", "package <|p|> {\n}\n"},
                 {"file:///w/b.ws", "entity <|Person|> {\n}\n"}},
                cursiv::kNoCancel);
  for (const std::string_view uri : {"file:///w/a.ws", "file:///w/b.ws"}) {
    const auto& file = fixture.at(uri);
    const std::string& name = file.markers.front().label;
    const auto symbols = world.shared.workspaceSymbolProvider->getSymbols(
        name, cursiv::kNoCancel);
    const auto found =
        std::ranges::find(symbols, name, &lsp::WorkspaceSymbol::name);
    CHECK(found != symbols.end());
    if (found == symbols.end()) continue;
    const auto& location = std::get<lsp::Location>(found->location);
    CHECK(location.uri == uri);
    CHECK(ct::isRangeEqual(location.range, file.lspRange(name)));
  }
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_query_that_matches_nothing_answers_nothing();
  a_qualified_name_is_found_by_its_simple_name();
  the_matcher_reads_a_folded_query();
  a_wide_query_is_cut();
  the_nearest_symbols_are_kept();
  a_name_past_ascii_is_found_as_written();
  a_name_that_is_not_written_is_not_found();
  one_symbol_is_changed_through_get_workspace_symbol();
  a_resolving_provider_is_announced_and_reached();
  a_workspace_symbol_ranges_over_its_name();
  return cursiv::test::report("DefaultWorkspaceSymbolProvider_test");
}
