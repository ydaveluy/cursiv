#include "cursiv/ExpectedGoToDefinition.hpp"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void the_caret_reaches_its_declaration() {
  World world;
  const ct::ExpectedGoToDefinition input{.text =
                                             "datatype <|String|>\n"
                                             "entity Person {\n"
                                             "  name: <|>String\n"
                                             "}\n",
                                         .index = 0,
                                         .rangeIndex = std::size_t{0}};
  CHECK(passes([&] { ct::expectGoToDefinition(world.language, input); }));
  CHECK(world.shared.documents->all().empty());

  // The same span in another document is not the declaration.
  struct Elsewhere final : cursiv::DefinitionProvider {
    const cursiv::DefinitionProvider& inner;
    explicit Elsewhere(const cursiv::DefinitionProvider& provider)
        : inner(provider) {}
    [[nodiscard]] std::vector<lsp::LocationLink> getDefinition(
        const cursiv::Document& document, cursiv::Position position,
        const cursiv::CancellationToken& cancel) const override {
      auto links = inner.getDefinition(document, position, cancel);
      for (lsp::LocationLink& link : links)
        link.targetUri = "file:///elsewhere.ws";
      return links;
    }
  };
  const std::unique_ptr<const cursiv::DefinitionProvider> language =
      std::move(world.language.definitionProvider);
  world.language.definitionProvider = std::make_unique<Elsewhere>(*language);
  CHECK(!passes([&] { ct::expectGoToDefinition(world.language, input); }));
  CHECK(world.shared.documents->all().empty());
}

}  // namespace

int main() {
  the_caret_reaches_its_declaration();
  return cursiv::test::report("ExpectedGoToDefinition_test");
}
