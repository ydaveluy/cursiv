#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/TestWorkspace.hpp"
#include "cursiv/hierarchy/HierarchyProviderSupport.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "multiref/generated/MultiG/Module.hpp"
#include "support/ModuleWorld.hpp"
#include "support/UnplacedNames.hpp"
#include "ws/generated/Workspace/Module.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

template <std::unique_ptr<cursiv::Parser> (*MakeParser)(),
          std::unique_ptr<cursiv::AstReflection> (*MakeReflection)()>
struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* language;

  World(std::string id, std::string extension)
      : language(&support::add_language<cursiv::LspServices>(
            shared, {std::move(id), {std::move(extension)}, {}}, MakeParser(),
            MakeReflection())) {}

  [[nodiscard]] std::vector<lsp::LocationLink> at(
      const cursiv::Document& document, cursiv::Position caret) const {
    return language->definitionProvider->getDefinition(document, caret,
                                                       cursiv::kNoCancel);
  }
};

using Workspace = World<&ws::generated::Workspace::createParser,
                        &ws::generated::Workspace::createAstReflection>;
using MultiRef = World<&fmulti::generated::MultiG::createParser,
                       &fmulti::generated::MultiG::createAstReflection>;

// The three ranges of a link: the declaration a peek previews, the name the
// caret goes to inside it, and the origin underlined under the mouse. The
// declaration is in the first file, the origin in the last.
void a_link_previews_the_declaration_and_selects_its_name() {
  const auto check = [](std::initializer_list<ct::TestFile> files) {
    const Workspace world("workspace", ".ws");
    ct::TestWorkspace fixture(world.shared);
    const auto documents = fixture.parse(files, cursiv::kNoCancel);
    const auto& target = fixture.at(documents.front()->uri);
    const auto& source = fixture.at(documents.back()->uri);
    const auto links =
        world.at(*source.document, source.lspRange("caret").start);
    CHECK(links.size() == 1);
    if (links.size() != 1) return;
    const lsp::LocationLink& link = links.front();
    CHECK(link.targetUri == "file:///w/a.ws");
    CHECK(ct::isRangeEqual(link.targetRange, target.lspRange("whole")));
    CHECK(ct::isRangeEqual(link.targetSelectionRange, target.lspRange("name")));
    CHECK(link.originSelectionRange.has_value() &&
          ct::isRangeEqual(*link.originSelectionRange,
                           source.lspRange("origin")));
  };
  check({{"file:///w/a.ws",
          "<|whole:datatype <|name:String|>|>\n"
          "entity E { f : <|origin:S<|caret>tring|> }\n"}});
  check({{"file:///w/a.ws", "<|whole:datatype <|name:String|>|>\n"},
         {"file:///w/b.ws", "entity E { f : <|origin:S<|caret>tring|> }\n"}});
}

// One link per member of the group, all from the same origin.
void a_multi_reference_links_every_member() {
  const MultiRef world("multiref", ".mref");
  ct::TestWorkspace fixture(world.shared);
  constexpr auto uri = "file:///w/q.mref";
  fixture.parse({{uri,
                  "SELECT <|origin:<|target>t|> "
                  "FROM <|target:t|>, <|target:t|>"}},
                cursiv::kNoCancel);
  fixture.expectDefinition(uri, "target", cursiv::kNoCancel);
  const auto origin = fixture.at(uri).lspRange("origin");
  const auto links = world.at(*fixture.at(uri).document, origin.start);
  CHECK(!links.empty() &&
        std::ranges::all_of(links, [&](const lsp::LocationLink& link) {
          return link.originSelectionRange.has_value() &&
                 ct::isRangeEqual(*link.originSelectionRange, origin);
        }));
}

void a_hierarchy_item_keeps_the_selected_overload() {
  const MultiRef world("multiref", ".mref");
  const auto documents =
      world.built({{"file:///w/q.mref", "SELECT t FROM t, t"}});
  const auto targets = cursiv::hierarchyNodesAt(
      *world.language->references, *documents[0], {0, 7}, cursiv::kNoCancel);
  CHECK(targets.size() == 2);
  if (targets.size() != 2) return;
  for (std::size_t index = 0; index < targets.size(); ++index) {
    const auto name =
        world.language->nameProvider->getNameNode(*targets[index]);
    CHECK(name);
    if (!name) continue;
    const auto position = documents[0]->textDocument().positionAt(
        name.begin(), cursiv::kNoCancel);
    const auto* selected = cursiv::hierarchyNodeOfItem(
        *world.shared.documents, *world.language->references, documents[0]->uri,
        {static_cast<std::uint32_t>(position.line),
         static_cast<std::uint32_t>(position.character)},
        cursiv::kNoCancel);
    CHECK(selected == targets[index]);
  }
}

// A keyword denotes nothing.
void nothing_is_linked_from_a_keyword() {
  const Workspace world("workspace", ".ws");
  const auto* document = world.built("file:///w/a.ws", "datatype String\n");
  CHECK(world.at(*document, {0, 2}).empty());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_link_previews_the_declaration_and_selects_its_name();
  a_multi_reference_links_every_member();
  a_hierarchy_item_keeps_the_selected_overload();
  nothing_is_linked_from_a_keyword();
  return cursiv::test::report("DefaultDefinitionProvider_test");
}
