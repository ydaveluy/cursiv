// What one reference site can see. The site and the name looked up in it
// are separate: a completion asks the same site for many prefixes.

#include "cursiv/references/DefaultScopeProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/Sites.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/core/references/WorkspaceScopeProvider.hpp"

namespace {

using support::scoped;
using support::site;

struct World : support::CoreWorkspace {
  std::vector<std::string> visible(const cursiv::ReferenceInfo& context) const {
    std::vector<std::string> names;
    (void)ws->scopeProvider->visitScopeEntries(
        context, [&names](const cursiv::AstNodeDescription& entry) {
          names.emplace_back(entry.name);
          return true;
        });
    return names;
  }
};

void a_site_describes_itself_without_a_name() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  CHECK(!document->parseResult.references->handles.empty());

  auto context = site(*document);
  context.referenceText = {};
  CHECK(context.container != nullptr);
  CHECK(context.propertyName() == "type");
  CHECK(!context.index.has_value());

  const cursiv::AstNodeDescription* const found =
      world.ws->scopeProvider->getScopeEntry(context, "String");
  CHECK(found != nullptr);
  CHECK(found->name == "String");
  CHECK(found->node != nullptr);
}

void the_site_supplies_its_own_type_filter() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  const cursiv::ReferenceInfo context = site(*document);
  const auto filter = context.filter();
  CHECK(filter.types.size() == 1);
  CHECK(filter.types.front() == &cursiv::kAstTypeTag<ws::ast::Type>);
  CHECK(filter.accepts(&cursiv::kAstTypeTag<ws::ast::DataType>));
  CHECK(filter.accepts(&cursiv::kAstTypeTag<ws::ast::Entity>));
  CHECK(!filter.accepts(&cursiv::kAstTypeTag<ws::ast::Feature>));
  CHECK(cursiv::ReferenceInfo{}.filter().accepts(nullptr));
}

void one_site_answers_many_names() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  const cursiv::ReferenceInfo context = site(*document);

  CHECK(world.ws->scopeProvider->getScopeEntry(context, "String") != nullptr);
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "Person") != nullptr);
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "Str") == nullptr);
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "") == nullptr);
}

// A completion knows the container and the property before it has a name.
void a_site_can_be_filled_by_hand() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  const cursiv::ReferenceInfo real = site(*document);

  cursiv::ReferenceInfo typed;
  typed.container = real.container;
  typed.property =
      world.ws->astReflection->referenceProperty(typed.container->type, "type");
  CHECK(typed.property == real.property);
  CHECK(world.ws->scopeProvider->getScopeEntry(typed, "String") != nullptr);
  CHECK(!world.visible(typed).empty());
}

// `Feature::type` accepts a DataType and an Entity: both families resolve. A
// filter naming only the first would silently refuse the second.
void the_whole_candidate_set_is_honoured() {
  const World world;
  const auto document =
      scoped(*world.ws,
             "datatype String\nentity A { }\nentity B { f : A g : String }\n");
  CHECK(document->parseResult.references->handles.size() == 2);

  for (std::size_t i = 0; i < 2; ++i) {
    const auto context = site(*document, i);
    const auto text = context.referenceText;
    const cursiv::AstNodeDescription* const found =
        world.ws->scopeProvider->getScopeEntry(context, text);
    CHECK(found != nullptr);
    CHECK(found->name == text);
  }
}

// A candidate the reference cannot hold is not in its scope, however close.
void the_type_filter_skips_the_homonyms() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity E { String : String }\n");
  const cursiv::ReferenceInfo context = site(*document);

  const std::vector<std::string> names = world.visible(context);
  CHECK(names.size() == 2);  // the datatype and the entity, not the member

  const cursiv::AstNodeDescription* const found =
      world.ws->scopeProvider->getScopeEntry(context, "String");
  CHECK(found != nullptr);
  // The top-level declaration, the nearer homonym having been refused.
  CHECK(found->node->parent == document->parseResult.value);
}

// Innermost first, once nothing filters.
void the_walk_goes_from_the_site_outwards() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity E { String : String }\n");
  cursiv::ReferenceInfo context = site(*document);
  context.property = nullptr;  // an unfiltered enumeration

  const std::vector<std::string> names = world.visible(context);
  CHECK(names.size() == 3);
  CHECK(names.front() == "String");  // the member, innermost

  const cursiv::AstNodeDescription* const first =
      world.ws->scopeProvider->getScopeEntry(context, "String");
  CHECK(first != nullptr);
  CHECK(first->node->parent != document->parseResult.value);
}

void a_visitor_can_stop_the_walk() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  cursiv::ReferenceInfo context = site(*document);
  context.property = nullptr;

  std::size_t seen = 0;
  const bool ranToEnd = world.ws->scopeProvider->visitScopeEntries(
      context, [&seen](const cursiv::AstNodeDescription&) {
        ++seen;
        return false;
      });
  CHECK(seen == 1);
  CHECK(!ranToEnd);
}

void a_detached_site_sees_nothing() {
  const World world;
  const cursiv::ReferenceInfo detached;
  CHECK(world.ws->scopeProvider->getScopeEntry(detached, "x") == nullptr);
  CHECK(world.visible(detached).empty());
}

void the_policy_defaults_to_case_sensitive() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : StrinG }\n");
  const cursiv::ReferenceInfo context = site(*document);
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "StrinG") == nullptr);
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "String") != nullptr);
}

void an_insensitive_provider_matches_across_case() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : StrinG }\n");
  const cursiv::ReferenceInfo context = site(*document);
  const ws::WorkspaceScopeProvider provider(*world.ws);

  const cursiv::AstNodeDescription* const found =
      provider.getScopeEntry(context, "StrinG");
  CHECK(found != nullptr);
  CHECK(found->name == "String");  // the spelling stays the author's
}

// Shadowing follows the policy: the closest declaration equal once folded
// wins, whatever its case, as the closest exact name does.
void shadowing_respects_the_policy() {
  const World world;
  const auto document =
      scoped(*world.ws,
             "datatype STRING\n"
             "package p {\n  datatype String\n  entity E { f : string }\n}\n");
  const cursiv::ReferenceInfo context = site(*document);
  const ws::WorkspaceScopeProvider insensitive(*world.ws);

  const cursiv::AstNodeDescription* const inner =
      insensitive.getScopeEntry(context, "string");
  CHECK(inner != nullptr);
  CHECK(inner->name == "String");  // the package's, not the root's
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "string") == nullptr);
}

// One container, two spellings of one name: an exact reader passes the first
// when it only folds to the name, and a folded reader takes it.
void an_exact_name_passes_a_folded_homonym() {
  const World world;
  const auto document = scoped(
      *world.ws, "datatype string\ndatatype String\nentity E { f : String }\n");
  const cursiv::ReferenceInfo context = site(*document);
  const ws::WorkspaceScopeProvider insensitive(*world.ws);

  const cursiv::AstNodeDescription* const exact =
      world.ws->scopeProvider->getScopeEntry(context, "String");
  CHECK(exact != nullptr && exact->name == "String");
  const cursiv::AstNodeDescription* const folded =
      insensitive.getScopeEntry(context, "String");
  CHECK(folded != nullptr && folded->name == "string");
}

// The named visit answers what `getScopeEntry` answers first, under both
// policies -- `getCandidate` and `getCandidates` read the same walk.
void the_named_visit_leads_with_the_entry() {
  const World world;
  const auto document =
      scoped(*world.ws,
             "datatype STRING\n"
             "package p {\n  datatype String\n  entity E { f : string }\n}\n");
  const cursiv::ReferenceInfo context = site(*document);
  const ws::WorkspaceScopeProvider insensitive(*world.ws);

  std::vector<std::string> matched;
  CHECK(insensitive.visitScopeEntries(
      context, "string", [&](const cursiv::AstNodeDescription& entry) {
        matched.emplace_back(entry.name);
        return true;
      }));
  CHECK(!matched.empty());
  CHECK(matched.front() == insensitive.getScopeEntry(context, "string")->name);

  matched.clear();
  CHECK(world.ws->scopeProvider->visitScopeEntries(
      context, "STRING", [&](const cursiv::AstNodeDescription& entry) {
        matched.emplace_back(entry.name);
        return true;
      }));
  for (const std::string& name : matched) CHECK(name == "STRING");
  CHECK(matched.front() ==
        world.ws->scopeProvider->getScopeEntry(context, "STRING")->name);

  // An empty name names nothing, in both shapes.
  CHECK(insensitive.getScopeEntry(context, "") == nullptr);
  CHECK(insensitive.visitScopeEntries(
      context, "", [](const cursiv::AstNodeDescription&) { return false; }));
}

void one_visibility_rule_filters_all_scope_queries() {
  struct Visible final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    cursiv::DocumentId allowed = cursiv::kNoDocument;
    bool isVisible(const cursiv::ReferenceInfo&,
                   const cursiv::AstNodeDescription& entry) const override {
      return entry.documentId == allowed;
    }
  };
  const World world;
  world.built("file:///hidden.ws", "datatype T");
  const auto* const shown = world.built("file:///shown.ws", "datatype T");
  const auto* const local = scoped(*world.ws, "datatype T entity E { f : T }");

  Visible provider(*world.ws);
  provider.allowed = shown->id;
  const auto context = site(*local);
  const auto* winner = provider.getScopeEntry(context, "T");
  CHECK(winner != nullptr && winner->documentId == shown->id);
  unsigned visits = 0;
  const auto count = [&](const cursiv::AstNodeDescription& entry) {
    CHECK(&entry == winner);
    ++visits;
    return true;
  };
  CHECK(provider.visitScopeEntries(context, "T", count));
  CHECK(visits == 1);
  CHECK(provider.visitScopeEntries(context, count));
  CHECK(visits == 2);
}

void global_aliases_keep_local_precedence_and_track_the_indexed_name() {
  struct Alias final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    bool visitGlobalScope(
        const cursiv::ReferenceInfo& context, const cursiv::NameQuery& query,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visit)
        const override {
      if (query.name == "T")
        return DefaultScopeProvider::visitGlobalScope(context, {"Target", true},
                                                      visit);
      return DefaultScopeProvider::visitGlobalScope(context, query, visit);
    }
  };
  const World world;
  const auto* const global = world.built("file:///b.ws", "datatype Target");
  const auto* const local = scoped(*world.ws, "datatype T entity E { f : T }");
  const auto context = site(*local);
  Alias provider(*world.ws);
  auto& imported = local->parseResult.references->importedNames;
  const auto* first = provider.getScopeEntry(context, "T");
  CHECK(first && first->documentId == local->id);
  CHECK(imported.snapshot(cursiv::kNoCancel).empty());
  std::vector<std::string_view> names;
  const auto collect = [&](const cursiv::AstNodeDescription& entry) {
    names.push_back(entry.name);
    return true;
  };
  CHECK(provider.visitScopeEntries(context, "T", collect));
  CHECK((names == std::vector<std::string_view>{"T", "Target"}));
  CHECK(imported.snapshot(cursiv::kNoCancel) ==
        std::vector{cursiv::foldedHash("Target")});
  names.clear();
  CHECK(provider.visitScopeEntries(context, collect));
  CHECK(std::ranges::count(names, "Target") == 1);

  const auto* const use = world.add("file:///use.ws", "entity Other { f : T }");
  const auto other = site(*use);
  const auto* target = provider.getScopeEntry(other, "T");
  CHECK(target && target->documentId == global->id);
  CHECK(!provider.visitScopeEntries(
      other, "T", [](const cursiv::AstNodeDescription&) { return false; }));
  CHECK(other.propertyName() == "type");
  CHECK(cursiv::ReferenceInfo{}.propertyName().empty());
}

// Asked without a name, the provider enumerates: what the site spells is a
// fact about the text, not a filter, which would hide every other completion.
void a_lookup_without_a_name_ignores_what_the_site_spells() {
  const World world;
  const auto* const document = world.built(
      "file:///w/a.ws",
      "datatype String\ndatatype Number\nentity Person { age : String }\n");
  const cursiv::ReferenceInfo context = site(*document);
  CHECK(context.referenceText == "String");
  const std::vector<std::string> names = world.visible(context);
  // Once from the local walk, once from the global index: a spelled site
  // must not shrink the global arm to its own text.
  CHECK(std::ranges::count(names, std::string("Number")) == 2);
  CHECK(std::ranges::count(names, std::string("String")) == 2);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_site_describes_itself_without_a_name();
  the_site_supplies_its_own_type_filter();
  one_site_answers_many_names();
  a_site_can_be_filled_by_hand();
  the_whole_candidate_set_is_honoured();
  the_type_filter_skips_the_homonyms();
  the_walk_goes_from_the_site_outwards();
  a_visitor_can_stop_the_walk();
  a_detached_site_sees_nothing();
  the_policy_defaults_to_case_sensitive();
  an_insensitive_provider_matches_across_case();
  shadowing_respects_the_policy();
  an_exact_name_passes_a_folded_homonym();
  the_named_visit_leads_with_the_entry();
  one_visibility_rule_filters_all_scope_queries();
  global_aliases_keep_local_precedence_and_track_the_indexed_name();
  a_lookup_without_a_name_ignores_what_the_site_spells();
  return cursiv::test::report("DefaultScopeProvider_test");
}
