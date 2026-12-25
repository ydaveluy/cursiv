#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedHighlight.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/navigation/DocumentHighlightProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/ModuleWorld.hpp"
#include "support/UnplacedNames.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

using support::ModuleWorld;
using support::UnplacedNames;

struct World : ModuleWorld {
  [[nodiscard]] std::vector<lsp::DocumentHighlight> at(
      const cursiv::Document& document, cursiv::Position caret) const {
    return services.language.documentHighlightProvider->getDocumentHighlight(
        document, caret, cursiv::kNoCancel);
  }
};

// No kind is set, so a client draws the same highlight on the declaration and
// the reference.
void a_highlight_is_a_range_and_nothing_more() {
  const World world;
  ct::expectHighlight(world.services.language,
                      {.text = "datatype <|S<|>tring|>\n"
                               "entity E { f : <|String|> }\n"
                               "entity F { g : <|String|> }\n"});
  const auto documents =
      world.built({{"file:///w/a.ws", "datatype A\nentity E { f : A }\n"}});
  const auto painted = world.at(*documents[0], {0, 9});
  CHECK(painted.size() == 2);
  for (const lsp::DocumentHighlight& highlight : painted)
    CHECK(!highlight.kind.has_value());
}

void large_highlight_results_stay_in_source_order() {
  const World world;
  std::string text = "datatype T\nentity E {\n";
  constexpr std::uint32_t count = 2051;
  for (std::uint32_t i = 0; i < count; ++i)
    text += "  f" + std::to_string(i) + " : T\n";
  text += "}\n";
  const auto docs = world.built({{"file:///w/a.ws", std::move(text)}});
  const auto highlights = world.at(*docs[0], {0, 9});
  CHECK(highlights.size() == count + 1);
  if (highlights.size() != count + 1) return;
  CHECK(ct::isRangeEqual(highlights.front().range, {{0, 9}, {0, 10}}));
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto column =
        6 + static_cast<std::uint32_t>(std::to_string(i).size());
    CHECK(ct::isRangeEqual(highlights[i + 1].range,
                           {{i + 2, column}, {i + 2, column + 1}}));
  }
}

// Only the occurrences in the document asked.
void a_declaration_elsewhere_is_not_painted_here() {
  const World world;
  (void)world.built({{"file:///w/a.ws", "datatype String\n"}});
  ct::expectHighlight(world.services.language,
                      {.text = "entity E { f : <|String|> }\n"
                               "entity F { g : <|S<|>tring|> }\n"});
}

// A declaration here that writes no name is not painted: its site would be
// its whole record.
void a_declaration_without_a_name_is_not_painted() {
  const World world;
  world.services.language.nameProvider =
      std::make_unique<UnplacedNames>(world.services.language);
  ct::expectHighlight(world.services.language,
                      {.text = "datatype String\n"
                               "entity E { f : <|S<|>tring|> }\n"
                               "entity F { g : <|String|> }\n"});
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_highlight_is_a_range_and_nothing_more();
  large_highlight_results_stay_in_source_order();
  a_declaration_elsewhere_is_not_painted_here();
  a_declaration_without_a_name_is_not_painted();
  return cursiv::test::report("DefaultDocumentHighlightProvider_test");
}
