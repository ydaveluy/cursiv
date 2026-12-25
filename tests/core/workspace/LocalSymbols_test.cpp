// What one document declares, by container and by name: the order the
// source wrote, and the flat storage `buildIndex` turns it into.

#include "cursiv/workspace/LocalSymbols.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/NameQuery.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
#include "workspace/core/CoreServices.hpp"
#include "workspace/core/ast.hpp"

namespace {

// A description borrows its name, so one made from a temporary would hand the
// table a dangling view. The corpus outlives every table built from it.
std::deque<std::string>& corpus() {
  static std::deque<std::string> kept;
  return kept;
}

cursiv::AstNodeDescription named(std::string name, cursiv::NodeId id) {
  cursiv::AstNodeDescription d;
  d.name = corpus().emplace_back(std::move(name));
  d.documentId = static_cast<cursiv::DocumentId>(1);
  d.symbolId = id;
  return d;
}

// One name's entries at one container, in declaration order.
std::vector<const cursiv::AstNodeDescription*> by_name(
    const cursiv::LocalSymbols& symbols, const cursiv::AstNode* container,
    std::string_view name) {
  std::vector<const cursiv::AstNodeDescription*> found;
  symbols.visitNamed(container, {name, false},
                     [&](const cursiv::AstNodeDescription& entry) {
                       found.push_back(&entry);
                       return true;
                     });
  return found;
}

void nothing_is_declared_until_something_is() {
  const cursiv::LocalSymbols symbols = cursiv::LocalSymbols::Builder{}.build();
  CHECK(symbols.empty());
  CHECK(symbols.forContainer(nullptr).empty());
}

// The name table is built over the grouped entries, so a document large enough
// to have rehashed a map several times still answers in declaration order.
void the_index_survives_growth() {
  const cursiv::AstNode container;
  cursiv::LocalSymbols::Builder table;
  for (cursiv::NodeId i{0}; i < cursiv::NodeId{512}; ++i)
    table.add(&container, named("n" + std::to_string(i % 8), i));
  const cursiv::LocalSymbols symbols = table.build();

  CHECK(symbols.forContainer(&container).size() == 512);
  const auto n0 = by_name(symbols, &container, "n0");
  CHECK(n0.size() == 64);
  CHECK(n0.front()->symbolId == cursiv::NodeId{0});
  CHECK(n0.front()->name == "n0");
  CHECK(n0.back()->symbolId == cursiv::NodeId{504});
}

// A run per container, interleaved declarations, and declarations split
// over two joined builders answer the same public scopes.
void grouping_keeps_each_containers_declarations_and_homonyms() {
  constexpr std::size_t groups = 37;
  constexpr std::string_view names[] = {"Alpha", "ALPHA", "β", "other"};
  std::vector<cursiv::AstNode> containers(groups + 1);
  for (const bool grouped : {true, false})
    for (const bool split : {false, true}) {
      cursiv::LocalSymbols::Builder first, second;
      std::size_t added = 0;
      const auto add = [&](std::size_t group, std::size_t position) {
        auto& table =
            split && added++ >= groups * std::size(names) / 2 ? second : first;
        table.add(&containers[group],
                  named(std::string(names[position]),
                        static_cast<cursiv::NodeId>(group * std::size(names) +
                                                    position)));
      };
      if (grouped) {
        for (std::size_t group = 0; group < groups; ++group)
          for (std::size_t position = 0; position < std::size(names);
               ++position)
            add(group, position);
      } else {
        for (std::size_t position = 0; position < std::size(names); ++position)
          for (std::size_t group = 0; group < groups; ++group)
            add(group, position);
      }
      first.append(std::move(second));
      cursiv::LocalSymbols symbols = first.build();
      CHECK(symbols.size() == groups * std::size(names));
      for (std::size_t group = 0; group < groups; ++group) {
        const auto entries = symbols.forContainer(&containers[group]);
        CHECK(entries.size() == std::size(names));
        if (entries.size() != std::size(names)) continue;
        for (std::size_t position = 0; position < std::size(names);
             ++position) {
          CHECK(entries[position].name == names[position]);
          CHECK(entries[position].symbolId ==
                group * std::size(names) + position);
        }
        const auto alpha = by_name(symbols, &containers[group], "alpha");
        CHECK(alpha.size() == 2);
        if (alpha.size() == 2) {
          CHECK(alpha[0]->symbolId == group * std::size(names));
          CHECK(alpha[1]->symbolId == group * std::size(names) + 1);
        }
        const auto beta = by_name(symbols, &containers[group], "Β");
        CHECK(beta.size() == 1);
        if (beta.size() == 1)
          CHECK(beta[0]->symbolId == group * std::size(names) + 2);
        CHECK(by_name(symbols, &containers[group], "nope").empty());
      }
      CHECK(symbols.forContainer(&containers.back()).empty());
      CHECK(by_name(symbols, &containers.back(), "alpha").empty());

      symbols = {};
      CHECK(symbols.empty());
      CHECK(symbols.forContainer(&containers.front()).empty());
    }
}

// A builder that was moved from starts on texts of its own, or on those of the
// builder it takes in.
void a_builder_is_reused_after_a_move(bool takesAnother) {
  cursiv::LocalSymbols::Builder source, other;
  (void)other.keepText("other");
  // Joined twice: the second text has room to grow in place.
  const auto kept = source.keepText(source.keepText("th"), "ree");
  auto target = std::move(source);
  // NOLINTBEGIN(bugprone-use-after-move): what is tested
  if (takesAnother) source.append(std::move(other));
  const auto next = source.keepText(kept, "+");
  // NOLINTEND(bugprone-use-after-move)
  CHECK(target.keepText(kept, "-") == "three-");
  CHECK(kept == "three" && next == "three+");
}

// A folded hash collision must not join different names.
void a_folded_lookup_keeps_distinct_names_apart() {
  CHECK(cursiv::foldedHash("localkeypbddwrda") ==
        cursiv::foldedHash("iivjprnk14lwn42b"));
  cursiv::LocalSymbols::Builder table;
  const cursiv::AstNode container;
  table.add(&container, named("localkeypbddwrda", 1));
  table.add(&container, named("iivjprnk14lwn42b", 2));
  table.add(&container, named("LOCALKEYPBDDWRDA", 3));
  table.add(&container, named("iivjprnk14lwn42b", 4));
  const cursiv::LocalSymbols symbols = table.build();

  std::vector<cursiv::NodeId> ids;
  symbols.visitNamed(&container, {"Localkeypbddwrda", false},
                     [&](const auto& entry) {
                       ids.push_back(entry.symbolId);
                       return true;
                     });
  CHECK((ids == std::vector<cursiv::NodeId>{1, 3}));
  ids.clear();
  CHECK(!symbols.visitNamed(&container, {"LOCALKEYPBDDWRDA", true},
                            [&](const auto& entry) {
                              ids.push_back(entry.symbolId);
                              return false;
                            }));
  CHECK((ids == std::vector<cursiv::NodeId>{3}));
  const auto other = by_name(symbols, &container, "IIVJPRNK14LWN42B");
  CHECK(other.size() == 2 && other.front()->symbolId == 2 &&
        other.back()->symbolId == 4);
}

// Reassigning the caller's view does not change the query.
void a_callback_cannot_change_the_lookup_spelling() {
  const cursiv::AstNode container;
  cursiv::LocalSymbols::Builder table;
  table.add(&container, named("Alpha", cursiv::NodeId{1}));
  table.add(&container, named("ALPHA", cursiv::NodeId{2}));
  const cursiv::LocalSymbols symbols = table.build();

  std::string_view name = "Alpha";
  unsigned visited = 0;
  CHECK(symbols.visitNamed(&container, {name, true},
                           [&](const cursiv::AstNodeDescription&) {
                             name = "ALPHA";
                             return ++visited == 1;
                           }));
  CHECK(visited == 1);
  CHECK(name == "ALPHA");
}

// A scope walk reuses one query at several containers. Case policy and a
// rejected homonym still select the first fitting declaration at each level.
void a_query_keeps_its_policy_across_containers() {
  const cursiv::AstNode a, b;
  cursiv::LocalSymbols::Builder table;
  table.add(&a, named("Alpha", cursiv::NodeId{1}));
  table.add(&a, named("ALPHA", cursiv::NodeId{2}));
  table.add(&a, named("Alpha", cursiv::NodeId{3}));
  table.add(&b, named("ALPHA", cursiv::NodeId{4}));
  table.add(&b, named("Alpha", cursiv::NodeId{5}));
  const cursiv::LocalSymbols symbols = table.build();

  const cursiv::NameQuery exact{"Alpha", true};
  const cursiv::NameQuery folded{"alpha", false};
  const auto first = [&](const cursiv::AstNode* container,
                         const cursiv::NameQuery& query) {
    const cursiv::AstNodeDescription* found = nullptr;
    symbols.visitNamed(container, query,
                       [&](const cursiv::AstNodeDescription& entry) {
                         if (entry.symbolId == cursiv::NodeId{1}) return true;
                         found = &entry;
                         return false;
                       });
    return found;
  };
  const auto* exactA = first(&a, exact);
  const auto* exactB = first(&b, exact);
  const auto* foldedA = first(&a, folded);
  const auto* foldedB = first(&b, folded);
  CHECK(exactA != nullptr && exactA->symbolId == cursiv::NodeId{3});
  CHECK(exactB != nullptr && exactB->symbolId == cursiv::NodeId{5});
  CHECK(foldedA != nullptr && foldedA->symbolId == cursiv::NodeId{2});
  CHECK(foldedB != nullptr && foldedB->symbolId == cursiv::NodeId{4});
}

// Homonyms have the same spelling and the same container, and every group is
// given whole, in declaration order.
void homonyms_are_visited_by_group() {
  const cursiv::AstNode a, b;
  cursiv::LocalSymbols::Builder table;
  std::uint32_t id = 0;
  for (const auto* name : {"Alpha", "ALPHA", "Beta", "Alpha", "ALPHA", "Alpha"})
    table.add(&a, named(name, cursiv::NodeId{++id}));
  table.add(&b, named("Beta", cursiv::NodeId{++id}));
  const cursiv::LocalSymbols symbols = table.build();

  std::set<std::vector<cursiv::NodeId>> groups;
  const auto keep = [&](std::span<const cursiv::AstNodeDescription* const> g) {
    std::vector<cursiv::NodeId> ids;
    for (const auto* entry : g) ids.push_back(entry->symbolId);
    CHECK(groups.insert(ids).second);
  };
  symbols.visitHomonyms(&a, cursiv::kNoCancel, keep);
  CHECK((groups == std::set<std::vector<cursiv::NodeId>>{{1, 4, 6}, {2, 5}}));
  groups.clear();
  symbols.visitHomonyms(&b, cursiv::kNoCancel, keep);
  CHECK(groups.empty());
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { symbols.visitHomonyms(&a, support::stopped_token(), keep); }));
  // Alpha and ALPHA share a chain: a stop still holds between their groups.
  cursiv::CancellationTokenSource source;
  int visited = 0;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    symbols.visitHomonyms(&a, source.get_token(), [&](auto) {
      ++visited;
      source.request_stop();
    });
  }));
  CHECK(visited == 1);
}

// Probing past a collision never exposes another container's declarations.
void absent_containers_have_no_declarations() {
  cursiv::LocalSymbols::Builder table;
  const std::vector<cursiv::AstNode> containers(8 + 4096);
  const auto at = [&](std::size_t k) { return &containers[k]; };
  for (std::uintptr_t k = 0; k < 8; ++k)
    table.add(at(k), named("x", static_cast<cursiv::NodeId>(k)));
  const cursiv::LocalSymbols symbols = table.build();
  bool nothing = true;
  for (std::uintptr_t k = 8; k < 8 + 4096; ++k)
    nothing = nothing && by_name(symbols, at(k), "x").empty() &&
              symbols.forContainer(at(k)).empty();
  CHECK(nothing);
  for (std::uintptr_t k = 0; k < 8; ++k)
    CHECK(by_name(symbols, at(k), "x").size() == 1);
}

// A document of packages nested `depth` deep, built through the workspace.
// `inner` is written inside the innermost package, `at` inside the package
// of that index, and `top` before the first package.
const cursiv::Document* nested_packages(
    const cursiv::SharedCoreServices& shared, int depth, std::string_view top,
    int at, std::string_view middle, std::string_view inner) {
  std::string text(top);
  for (int i = 0; i < depth; ++i) {
    text += "package p" + std::to_string(i) + " {\n";
    if (i == at) text += middle;
  }
  text += inner;
  text += std::string(static_cast<std::size_t>(depth), '}');
  return support::built(shared, "file:///deep.ws", std::move(text));
}

// A walk from deep in a real tree reaches the containers that hold something
// in parent chain order, around and past the shortcut spacing, without
// visiting every level.
void a_deep_walk_reaches_the_holders_in_order() {
  const support::CoreWorkspace world;
  const auto* document =
      nested_packages(world.shared, 300, "", -1, "", "entity E { f : E }\n");
  const cursiv::AstNode* feature = nullptr;
  for (const cursiv::AstNode* node : document->parseResult.nodes())
    if (node->type == &cursiv::kAstTypeTag<ws::ast::Feature>) feature = node;
  CHECK(feature != nullptr);
  if (feature == nullptr) return;
  // The feature, its entity, the 300 packages, the root.
  std::vector<const cursiv::AstNode*> chain;
  for (const cursiv::AstNode* at = feature; at != document; at = at->parent)
    chain.push_back(at);
  CHECK(chain.size() == 303);
  if (chain.size() != 303) return;

  const std::vector<std::vector<std::size_t>> holders = {{},
                                                         {0},
                                                         {302},
                                                         {0, 302},
                                                         {40},
                                                         {31, 32, 33},
                                                         {63, 64, 65, 96, 97},
                                                         {46, 78, 110, 142},
                                                         {5, 150, 298, 302},
                                                         {0, 1, 2, 301, 302}};
  for (const std::vector<std::size_t>& held : holders) {
    cursiv::LocalSymbols::Builder table;
    for (const std::size_t at : held)
      table.add(chain[at], named("x", static_cast<cursiv::NodeId>(at)));
    auto built = table.build();
    const cursiv::LocalSymbols symbols = std::move(built);
    CHECK(built.forContainer(chain.back()).empty());

    std::vector<const cursiv::AstNode*> expected;
    for (const std::size_t at : held) expected.push_back(chain[at]);
    // A walk that ends nowhere goes up level by level and reads no tree, so
    // later walks still use shortcuts.
    std::vector<const cursiv::AstNode*> unbounded;
    CHECK(!symbols.walkScopes(feature, nullptr,
                              [&](const cursiv::AstNode* scope) {
                                if (!symbols.forContainer(scope).empty())
                                  unbounded.push_back(scope);
                                return false;
                              }));
    CHECK(unbounded == expected);
    std::vector<const cursiv::AstNode*> bounded;
    std::size_t visits = 0;
    const bool stopped = symbols.walkScopes(
        feature, document, [&](const cursiv::AstNode* scope) {
          ++visits;
          if (!symbols.forContainer(scope).empty()) bounded.push_back(scope);
          return false;
        });
    CHECK(!stopped);
    CHECK(bounded == expected);
    // Each level once at most; with one holder or none, a fraction of them.
    CHECK(visits <= chain.size());
    if (held == std::vector<std::size_t>{302}) CHECK(visits == 1);
    if (held.size() <= 1) CHECK(visits < chain.size() / 4);

    // Stopped at a holder, the walk goes no further.
    if (held.size() < 2) continue;
    std::size_t seen = 0;
    const cursiv::AstNode* last = nullptr;
    CHECK(symbols.walkScopes(
        feature, document, [&](const cursiv::AstNode* scope) {
          last = scope;
          return !symbols.forContainer(scope).empty() && ++seen == 2;
        }));
    CHECK(last == chain[held[1]]);
  }
}

// Through the scope provider: a name the root and a package deep in a chain
// both declare resolves to the deep package, and a name only the root
// declares resolves from the bottom too.
void a_deep_reference_resolves_to_the_nearest_declaration() {
  const support::CoreWorkspace world;
  const auto* document =
      nested_packages(world.shared, 300, "datatype U\ndatatype T\n", 150,
                      "datatype T\n", "entity E { f : T\n g : U }\n");
  const ws::ast::Feature* f = nullptr;
  const ws::ast::Feature* g = nullptr;
  for (const cursiv::AstNode* node : document->parseResult.nodes())
    if (const auto* feature = cursiv::ast_cast<ws::ast::Feature>(node))
      (feature->name == "f" ? f : g) = feature;
  CHECK(f != nullptr && g != nullptr);
  if (f == nullptr || g == nullptr) return;
  const cursiv::AstNode* const t = f->type.get();
  const cursiv::AstNode* const u = g->type.get();
  CHECK(t != nullptr && u != nullptr);
  if (t == nullptr || u == nullptr) return;
  const auto* const declaring =
      cursiv::ast_cast<ws::ast::PackageDeclaration>(t->parent);
  CHECK(declaring != nullptr && declaring->name == "p150");
  CHECK(u->parent == document->parseResult.value);
}

// A name is visible at every level of nesting: through 1500 packages from the
// root, and from halfway with the packages below only. A name one level short
// resolves nowhere. The language itself declares a type under these names.
void a_qualified_name_resolves_at_every_level() {
  constexpr int kDepth = 1500;
  std::string whole;
  std::string half;
  for (int i = 0; i < kDepth; ++i) {
    whole += "p" + std::to_string(i) + ".";
    if (i > kDepth / 2) half += "p" + std::to_string(i) + ".";
  }
  const auto language = cursiv::createLanguage<ws::WorkspaceCoreServices,
                                               ws::WorkspaceSharedCoreServices,
                                               ws::install_core_module>();
  const auto* document = nested_packages(
      *language.shared, kDepth,
      "entity Root { r : " + whole + "E\n s : " + whole.substr(3) + "E }\n",
      kDepth / 2, "entity Half { h : " + half + "E }\n", "entity E {}\n");
  int seen = 0;
  for (const cursiv::AstNode* node : document->parseResult.nodes())
    if (const auto* feature = cursiv::ast_cast<ws::ast::Feature>(node)) {
      const auto* const target =
          cursiv::ast_cast<ws::ast::Entity>(feature->type.get());
      CHECK(feature->name == "s" ? target == nullptr
                                 : target != nullptr && target->name == "E");
      ++seen;
    }
  CHECK(seen == 3);
}

// The packages are grouped in no given order: whichever comes last, a name
// resolves in its own.
void a_reference_resolves_in_its_package_among_many() {
  const support::CoreWorkspace world;
  std::string text = "datatype T\n";
  for (int i = 0; i < 200; ++i)
    text += "package p" + std::to_string(i) +
            " { datatype T entity E { f : T } }\n";
  const auto* document = world.built("file:///many.ws", text);
  int resolved = 0;
  for (const cursiv::AstNode* node : document->parseResult.nodes())
    if (const auto* feature = cursiv::ast_cast<ws::ast::Feature>(node)) {
      const cursiv::AstNode* const target = feature->type.get();
      resolved +=
          target != nullptr && target->parent == feature->parent->parent;
    }
  CHECK(resolved == 200);
}

}  // namespace

int main() {
  nothing_is_declared_until_something_is();
  the_index_survives_growth();
  grouping_keeps_each_containers_declarations_and_homonyms();
  a_builder_is_reused_after_a_move(false);
  a_builder_is_reused_after_a_move(true);
  a_folded_lookup_keeps_distinct_names_apart();
  a_callback_cannot_change_the_lookup_spelling();
  a_query_keeps_its_policy_across_containers();
  homonyms_are_visited_by_group();
  absent_containers_have_no_declarations();
  a_deep_walk_reaches_the_holders_in_order();
  a_deep_reference_resolves_to_the_nearest_declaration();
  a_qualified_name_resolves_at_every_level();
  a_reference_resolves_in_its_package_among_many();
  return cursiv::test::report("LocalSymbols_test");
}
