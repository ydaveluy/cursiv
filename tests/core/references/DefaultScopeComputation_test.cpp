// The two symbol tables one document derives from its own tree: what it
// shows the world, and what is visible from inside it.

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"

namespace {

using World = support::CoreWorkspace;

bool has(const std::vector<cursiv::AstNodeDescription>& all,
         std::string_view name) {
  for (const cursiv::AstNodeDescription& d : all)
    if (d.name == name) return true;
  return false;
}

// A document exports its types, not the features nested inside them.
void exported_symbols_are_the_top_level_ones() {
  const World world;
  const auto document = world.add(
      "file:///w/a.ws", "datatype String\nentity Person { age : String }\n");
  const auto exported = world.ws->scopeComputation->collectExportedSymbols(
      *document, cursiv::kNoCancel);

  CHECK(has(exported, "String"));
  CHECK(has(exported, "Person"));
  // `age` is a feature of `Person`: another document cannot see it.
  CHECK(!has(exported, "age"));

  // Every description names its document and carries a live node.
  for (const cursiv::AstNodeDescription& d : exported) {
    CHECK(d.documentId == document->id);
    CHECK(d.symbolId != cursiv::kNoNode);
    CHECK(d.node != nullptr);
    CHECK(d.type != nullptr);
  }
}

// Inside, every named node is visible from its own container.
void local_symbols_are_bound_to_their_container() {
  const World world;
  const auto document = world.add(
      "file:///w/a.ws",
      "datatype String\nentity Person { age : String name2 : String }\n");
  const cursiv::LocalSymbols symbols =
      world.ws->scopeComputation->collectLocalSymbols(*document,
                                                      cursiv::kNoCancel);

  CHECK(!symbols.empty());
  const cursiv::AstNode* const root = document->parseResult.value;
  // One name's entries at one container, through the built name table.
  const auto at = [&](const cursiv::AstNode* container, std::string_view name) {
    std::vector<const cursiv::AstNodeDescription*> found;
    symbols.visitNamed(container, {name, false},
                       [&](const cursiv::AstNodeDescription& entry) {
                         found.push_back(&entry);
                         return true;
                       });
    return found;
  };

  CHECK(!symbols.forContainer(root).empty());
  CHECK(!at(root, "String").empty());
  CHECK(!at(root, "Person").empty());
  // `age` is not the root's: it belongs to the entity that contains it.
  CHECK(at(root, "age").empty());

  const cursiv::AstNodeDescription* const person = at(root, "Person").front();
  CHECK(!symbols.forContainer(person->node).empty());
  CHECK(!at(person->node, "age").empty());
  CHECK(!at(person->node, "name2").empty());

  // The document is nobody's scope: the root is not bound to it.
  CHECK(symbols.forContainer(document).empty());
}

// A document with nothing named derives nothing, and does not fail.
void an_empty_document_derives_nothing() {
  const World world;
  const auto document = world.add("file:///w/a.ws", "");
  CHECK(world.ws->scopeComputation
            ->collectLocalSymbols(*document, cursiv::kNoCancel)
            .empty());
  // The root itself is unnamed, so even the export list is empty.
  CHECK(world.ws->scopeComputation
            ->collectExportedSymbols(*document, cursiv::kNoCancel)
            .empty());
}

// A large document is collected in runs of nodes, on workers when there are
// some: each container still lists its symbols in node order.
void a_split_collection_keeps_node_order() {
  World world;
  std::string text = "datatype String\n";
  for (int i = 0; i < 6000; ++i)
    text += "entity E" + std::to_string(i) + " { a : String b : String }\n";
  const auto document = world.add("file:///w/a.ws", std::move(text));
  const auto nodes = document->parseResult.nodes();
  CHECK(nodes.size() > 3 * 4096);
  std::unordered_map<const cursiv::AstNode*, std::size_t> rank;
  for (std::size_t i = 0; i < nodes.size(); ++i) rank[nodes[i]] = i;
  for (const std::size_t workers : {0, 3}) {
    world.shared.taskScheduler =
        std::make_unique<cursiv::TaskScheduler>(workers);
    const cursiv::LocalSymbols symbols =
        world.ws->scopeComputation->collectLocalSymbols(*document,
                                                        cursiv::kNoCancel);
    CHECK(symbols.size() == 6001 + 6000 * 2);
    for (const cursiv::AstNode* const node : nodes) {
      const auto entries = symbols.forContainer(node);
      for (std::size_t i = 1; i < entries.size(); ++i)
        CHECK(rank.at(entries[i - 1].node) < rank.at(entries[i].node));
    }
  }
}

void a_cancelled_walk_stops() {
  const World world;
  const auto document = world.add(
      "file:///w/a.ws", "datatype String\nentity Person { age : String }\n");
  cursiv::CancellationTokenSource source;
  source.request_stop();

  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.ws->scopeComputation->collectLocalSymbols(*document,
                                                          source.get_token());
  }));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  exported_symbols_are_the_top_level_ones();
  local_symbols_are_bound_to_their_container();
  an_empty_document_derives_nothing();
  a_split_collection_keeps_node_order();
  a_cancelled_walk_stops();
  return cursiv::test::report("DefaultScopeComputation_test");
}
