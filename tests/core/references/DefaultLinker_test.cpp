// What a name points at. Reading a reference resolves it, through the linker.

#include "cursiv/references/DefaultLinker.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/references/NarrowedSiteGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"
#include "narrowedsite/generated/NarrowedSite/Module.hpp"
#include "narrowedsite/generated/NarrowedSite/Table.hpp"
#include "support/CountingReferences.hpp"
#include "support/Sites.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/core/references/WorkspaceScopeProvider.hpp"
#include "ws/generated/Workspace/Table.hpp"

namespace {

using support::CountingReferences;
using support::scoped;
using support::site;

using World = support::CoreWorkspace;

// The first feature of the first entity -- the one reference the fixture has.
// The owner is what the work list names, so no walk and no cast is needed.
ws::ast::Feature& feature(const cursiv::Document& document) {
  return *static_cast<ws::ast::Feature*>(
      document.parseResult.references->handles.front().owner);
}

void a_name_points_at_what_it_declares() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  world.ws->linker->link(*document, cursiv::kNoCancel);

  ws::ast::Feature& age = feature(*document);
  const ws::ast::Type* const target = age.type.get();
  CHECK(target != nullptr);
  CHECK(world.ws->nameProvider->getName(*target) ==
        std::optional<std::string_view>("String"));
}

// Reading the reference resolves it: nothing forced this one.
void reading_a_reference_resolves_it() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  ws::ast::Feature& age = feature(*document);
  CHECK(age.type.get() != nullptr);
}

// A read made while the document is below `ComputedScopes` fails and is not
// kept: once the scopes are computed, the same reference resolves.
void an_early_read_is_read_again() {
  const World world;
  cursiv::Document* const document = world.add(
      "file:///w/a.ws", "datatype String\nentity Person { age : String }\n");
  ws::ast::Feature& age = feature(*document);
  // Read by itself, then by a direct `link`.
  CHECK(age.type.get() == nullptr);
  CHECK(age.type.resolve() == cursiv::RefState::Unresolved);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(age.type.resolve() == cursiv::RefState::Unresolved);

  support::compute_scopes(*world.ws, *document);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(age.type.get() != nullptr);
}

// A scope provider may ask the public linker while resolving another site:
// the nested lookup finds nothing, and the outer one still resolves.
void a_nested_public_lookup_keeps_its_message() {
  World world;
  struct Nested final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    mutable std::string message;

    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo& context,
        std::string_view name) const override {
      if (name == "String") {
        auto missing = context;
        missing.referenceText = "Absent";
        CHECK(services.linker->getCandidate(missing) == nullptr);
        message = services.linker->buildErrorMessage(missing);
      }
      return DefaultScopeProvider::getScopeEntry(context, name);
    }
  };
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  auto provider = std::make_unique<Nested>(*world.ws);
  const Nested* const nested = provider.get();
  world.ws->scopeProvider = std::move(provider);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(feature(*document).type.get() != nullptr);
  CHECK(nested->message ==
        "Could not resolve reference to Type named 'Absent'.");
}

// `unlink` clears every answer: the next read asks the scope again.
void unlink_forgets_every_answer() {
  struct Counting final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    mutable int asked = 0;
    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo& context,
        std::string_view name) const override {
      ++asked;
      return DefaultScopeProvider::getScopeEntry(context, name);
    }
  };
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  auto provider = std::make_unique<Counting>(*world.ws);
  const Counting* const counting = provider.get();
  world.ws->scopeProvider = std::move(provider);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(feature(*document).type.get() != nullptr);
  CHECK(counting->asked == 1);  // kept: a second read asks nothing

  world.ws->linker->unlink(*document);
  CHECK(feature(*document).type.get() != nullptr);
  CHECK(counting->asked == 2);
}

void the_candidate_is_the_scope_s_first_fit() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  const cursiv::ReferenceInfo at = site(*document);

  const cursiv::AstNodeDescription* const found =
      world.ws->linker->getCandidate(at);
  CHECK(found != nullptr && found->name == "String");

  // A site that spells nothing resolves to nothing, worded like any failure.
  cursiv::ReferenceInfo nameless = at;
  nameless.referenceText = {};
  CHECK(world.ws->linker->getCandidate(nameless) == nullptr);
  CHECK(world.ws->linker->getCandidates(nameless).empty());
  CHECK(world.ws->linker->buildErrorMessage(nameless) ==
        "Could not resolve reference to Type named ''.");
}

void plural_candidates_keep_first_identity_in_scope_order() {
  World world;
  struct Repeated final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    using DefaultScopeProvider::visitScopeEntries;
    std::vector<cursiv::AstNodeDescription> entries;
    bool visitScopeEntries(
        const cursiv::ReferenceInfo&, std::string_view,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
        const override {
      for (const auto& entry : entries)
        if (!visitor(entry)) return false;
      return true;
    }
  };
  auto scope = std::make_unique<Repeated>(*world.ws);
  Repeated* rows = scope.get();
  for (unsigned i = 0; i < 1024; ++i)
    rows->entries.push_back({.name = "Same",
                             .documentId = cursiv::DocumentId{i % 2},
                             .symbolId = i / 2});
  for (unsigned i = 0; i < 1024; ++i)
    rows->entries.push_back(rows->entries[1023 - i]);
  world.ws->scopeProvider = std::move(scope);
  cursiv::ReferenceInfo site{};
  site.referenceText = "Same";
  const auto candidates = world.ws->linker->getCandidates(site);
  CHECK(candidates.size() == 1024);
  for (std::size_t i = 0; i < candidates.size(); ++i)
    CHECK(candidates[i] == &rows->entries[i]);
}

// The sentence names the type the member wanted, whether the name is a
// declaration of another type or nobody's: `Entity::superType` holds entities,
// and `String` is a datatype.
void the_failure_names_the_expected_type() {
  for (const std::string name : {"String", "Absent"}) {
    const World world;
    const auto* const document = scoped(
        *world.ws, "datatype String\nentity Person extends " + name + " { }\n");
    const cursiv::ReferenceInfo at = site(*document);
    CHECK(world.ws->linker->getCandidate(at) == nullptr);
    CHECK(world.ws->linker->buildErrorMessage(at) ==
          "Could not resolve reference to Entity named '" + name + "'.");
  }
}

// `StrinG` resolves `String` under an insensitive provider, and the linker
// itself compares nothing: `getCandidate` and `getCandidates` answer the same
// walk, under both policies.
void the_policy_decides_what_a_reference_reaches() {
  World world;
  const auto document = scoped(
      *world.ws, "datatype String\nentity HasAuthor { author : StrinG }\n");

  // Case-sensitive (the default): no target.
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(feature(*document).type.get() == nullptr);

  // The same document under an insensitive provider: the reference reaches
  // the `String` the author declared, spelling untouched.
  world.ws->scopeProvider =
      std::make_unique<ws::WorkspaceScopeProvider>(*world.ws);
  world.ws->linker->unlink(*document);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  const ws::ast::Type* const target = feature(*document).type.get();
  CHECK(target != nullptr);
  CHECK(world.ws->nameProvider->getName(*target) ==
        std::optional<std::string_view>("String"));

  // The two candidate questions agree, head and set.
  const cursiv::ReferenceInfo at = site(*document);
  const cursiv::AstNodeDescription* const one =
      world.ws->linker->getCandidate(at);
  const auto all = world.ws->linker->getCandidates(at);
  CHECK(one != nullptr && !all.empty() && all.front() == one);
  CHECK(one != nullptr && one->name == "String");
}

// An alias-chasing provider: its answer depends on the candidate's own
// references, read as any reader reads them.
struct ChasingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;

  mutable std::atomic<std::size_t> lookups{0};

  [[nodiscard]] const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    ++lookups;
    const cursiv::AstNodeDescription* const found =
        cursiv::DefaultScopeProvider::getScopeEntry(context, name);
    if (found == nullptr || found->node == nullptr) return found;
    bool failed = false;
    if (const auto* const entity =
            cursiv::ast_cast<const ws::ast::Entity>(found->node)) {
      failed = !entity->superType.refText.empty() &&
               entity->superType.get() == nullptr;
      for (const auto* const feature : entity->features)
        failed |= feature->type.get() == nullptr;
    }
    return failed ? nullptr : found;
  }
};

// A lookup that reads through a document without scopes is an error like
// another: the update that follows their computation asks it again.
void a_lookup_through_a_failed_document_is_asked_again(bool byAnother) {
  struct Faulty final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    bool fail = true;
    cursiv::LocalSymbols collectLocalSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      if (fail && document.uri == "file:///w/b.ws")
        throw std::runtime_error("no scopes");
      return DefaultScopeComputation::collectLocalSymbols(document, token);
    }
  };
  World world;
  world.ws->scopeProvider = std::make_unique<ChasingProvider>(*world.ws);
  auto computation = std::make_unique<Faulty>(*world.ws);
  bool& fail = computation->fail;
  world.ws->scopeComputation = std::move(computation);
  const auto docs = support::built(
      world.shared, {{"file:///w/a.ws", "entity A extends B { }"},
                     {"file:///w/b.ws", "entity B extends C { }\nentity C { }"},
                     {"file:///w/c.ws", "datatype Other"}});
  cursiv::Document* const a = docs[0];
  cursiv::Document* b = docs[1];
  CHECK(b->buildFailed);
  CHECK(a->hasLinkingErrors() && a->diagnostics.size() == 1);

  // A caret that comes before the link settles nothing.
  world.ws->linker->unlink(*a);
  a->parseResult.references->forceAt(17, cursiv::kNoCancel);
  CHECK(!a->hasLinkingErrors());
  world.ws->linker->link(*a, cursiv::kNoCancel);
  CHECK(a->hasLinkingErrors());

  // Built for itself, or by the build of another document that completes it.
  fail = false;
  auto& builder = *world.shared.documentBuilder;
  if (byAnother)
    builder.resetToState(*b, cursiv::DocumentState::IndexedContent);
  builder.build({byAnother ? &docs[2] : &b, 1}, cursiv::kNoCancel);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(a->state == cursiv::DocumentState::Validated);
  CHECK(!a->hasLinkingErrors() && a->diagnostics.empty());
  int edges = 0;
  const auto& site = *b->parseResult.references->handles.front().owner;
  (void)world.shared.indexManager->visitReferences(
      {b->id, site.cstNodeId}, cursiv::kNoCancel, [&](const auto& edge) {
        CHECK(edge.sourceDocumentId == a->id);
        return ++edges != 0;
      });
  CHECK(edges == 1);
}

// A language says what a declaration's group is and where it is declared, and
// the queries follow: the declaration answers with its group, and a reference
// search lists the declaration sites it gives.
void the_self_hooks_take_effect() {
  World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity P { age : String }\n");
  world.ws->linker->link(*document, cursiv::kNoCancel);
  const CountingReferences references(*world.ws);
  const auto text = document->textDocument().getText();
  const auto at = static_cast<cursiv::TextOffset>(text.find("String"));
  const cursiv::Declaration found =
      references.findDeclarations(*document, at, cursiv::kNoCancel);
  CHECK(references.nodes == 1 && found.targets.size() == 1);
  if (found.targets.empty()) return;
  (void)references.findReferences(found.targets, {.includeDeclaration = true},
                                  cursiv::kNoCancel);
  CHECK(references.nodes == 2 && references.sites == 1);
}

// A provider reading through its own resolution says cycle, not "not found",
// and so does the diagnostic, in the linker's words.
void a_cycle_is_told_apart_from_a_missing_name() {
  World world;
  world.ws->scopeProvider = std::make_unique<ChasingProvider>(*world.ws);
  const auto* const document =
      world.built("file:///w/a.ws", "entity A extends A { }\n");

  const auto& a = *static_cast<const ws::ast::Entity*>(
      document->parseResult.references->handles.front().owner);
  CHECK(a.superType.resolve() == cursiv::RefState::ErrorCycle);
  CHECK(document->diagnostics.size() == 1);
  if (!document->diagnostics.empty())
    CHECK(document->diagnostics.front().message ==
          "Cyclic reference resolution detected for 'A'.");
}

// Every link of the loop says cycle, not just the one that noticed: a loop of
// two failed because of the loop, on both sides.
void every_link_of_a_loop_says_cycle() {
  World world;
  const auto document =
      scoped(*world.ws, "entity A extends B { }\nentity B extends A { }\n");
  world.ws->scopeProvider = std::make_unique<ChasingProvider>(*world.ws);
  world.ws->linker->link(*document, cursiv::kNoCancel);

  const auto& refs = *document->parseResult.references;
  CHECK(refs.handles.size() == 2);
  const auto& a =
      *static_cast<const ws::ast::Entity*>(refs.handles.front().owner);
  const auto& b =
      *static_cast<const ws::ast::Entity*>(refs.handles.back().owner);
  CHECK(a.superType.resolve() == cursiv::RefState::ErrorCycle);
  CHECK(b.superType.resolve() == cursiv::RefState::ErrorCycle);
}

// A reference that leads into a loop is in none: here `P` stands in a loop with
// `Q`, and reaches the loop of `L` through `C`.
void a_reference_into_another_loop_is_not_a_cycle() {
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  world.ws->scopeProvider = std::make_unique<ChasingProvider>(*world.ws);
  const auto document = scoped(*world.ws,
                               "entity L extends L { }\n"
                               "entity Q extends P { }\n"
                               "entity P extends Q { c : C }\n"
                               "entity C extends L { }\n");
  world.ws->linker->link(*document, cursiv::kNoCancel);

  std::string cyclic;
  for (const auto& handle : document->parseResult.references->handles) {
    if (const auto* const entity =
            cursiv::ast_cast<const ws::ast::Entity>(handle.owner)) {
      if (entity->superType.resolve() == cursiv::RefState::ErrorCycle)
        cyclic += entity->name;
    } else {
      const auto& feature = *static_cast<const ws::ast::Feature*>(handle.owner);
      CHECK(feature.type.resolve() == cursiv::RefState::ErrorNotFound);
    }
  }
  CHECK(cyclic == "LQP");
}

// A provider that reads the candidate's own reference before it answers,
// counts its lookups and how many stand on one another, and stops `stop` at
// lookup `stopAt`.
struct NestingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;

  mutable std::atomic<std::size_t> deepest{0};
  mutable std::atomic<std::size_t> lookups{0};
  cursiv::CancellationTokenSource* stop = nullptr;
  std::size_t stopAt = 0;

  [[nodiscard]] const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    if (lookups.fetch_add(1) + 1 == stopAt && stop != nullptr)
      stop->request_stop();
    thread_local std::size_t standing = 0;
    struct Call {
      Call() noexcept { ++standing; }
      ~Call() { --standing; }
    } const call;
    std::size_t seen = deepest.load();
    while (seen < standing && !deepest.compare_exchange_weak(seen, standing)) {
    }
    const cursiv::AstNodeDescription* const found =
        cursiv::DefaultScopeProvider::getScopeEntry(context, name);
    if (found != nullptr && found->node != nullptr)
      if (const auto* const entity =
              cursiv::ast_cast<const ws::ast::Entity>(found->node))
        (void)entity->superType.get();
    return found;
  }
};

// Entities that each extend the next, `links` references long.
std::string chain(std::size_t links) {
  std::string text;
  for (std::size_t i = 0; i < links; ++i)
    text += "entity E" + std::to_string(i) + " extends E" +
            std::to_string(i + 1) + " { }\n";
  return text + "entity E" + std::to_string(links) + " { }\n";
}

// A chain of forward references nests one resolution per link. Past a bound
// of native stack the deepest link is resolved first: every link resolves, and
// the calls never stand as deep as the chain is long.
void a_long_chain_resolves_on_a_bounded_stack() {
  constexpr std::size_t kLinks = 20000;
  World world;
  // One thread walks the whole list, so nothing but the bound cuts the chain.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  const auto document = scoped(*world.ws, chain(kLinks));
  auto provider = std::make_unique<NestingProvider>(*world.ws);
  const NestingProvider& measured = *provider;
  world.ws->scopeProvider = std::move(provider);
  world.ws->linker->link(*document, cursiv::kNoCancel);

  const auto& refs = *document->parseResult.references;
  CHECK(refs.handles.size() == kLinks);
  std::size_t resolved = 0;
  for (const auto& handle : refs.handles)
    if (static_cast<const ws::ast::Entity*>(handle.owner)
            ->superType.resolve() == cursiv::RefState::Resolved)
      ++resolved;
  CHECK(resolved == kLinks);
  CHECK(measured.deepest.load() < kLinks / 4);
}

// A loop too long for that stack says cycle on every link, and only there: the
// `before` references that lead into it are not part of it.
void every_link_of_a_long_loop_says_cycle(std::size_t before,
                                          std::size_t links) {
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  world.ws->scopeProvider = std::make_unique<ChasingProvider>(*world.ws);
  std::string text = chain(before + links - 1);
  text.resize(text.rfind('{'));
  text += "extends E" + std::to_string(before) + " { }\n";
  const auto document = scoped(*world.ws, text);
  world.ws->linker->link(*document, cursiv::kNoCancel);

  const auto& refs = *document->parseResult.references;
  CHECK(refs.handles.size() == before + links);
  std::size_t wrong = 0;
  for (std::size_t i = 0; i < refs.handles.size(); ++i)
    if (static_cast<const ws::ast::Entity*>(refs.handles[i].owner)
            ->superType.resolve() != (i < before
                                          ? cursiv::RefState::ErrorNotFound
                                          : cursiv::RefState::ErrorCycle))
      ++wrong;
  CHECK(wrong == 0);
}

// A link answers each reference of a chain once, even where the chain ends in a
// document without scopes.
void a_chain_into_a_document_without_scopes_is_read_once() {
  constexpr std::size_t kLinks = 300;
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  auto provider = std::make_unique<ChasingProvider>(*world.ws);
  const ChasingProvider& measured = *provider;
  world.ws->scopeProvider = std::move(provider);
  auto* const unscoped =
      world.add("file:///w/unscoped.ws",
                "entity Far extends Base { }\nentity Base { }\n");
  world.shared.indexManager->updateContent(*unscoped, cursiv::kNoCancel);
  std::string text = chain(kLinks - 1);
  text.resize(text.rfind('{'));
  const auto document = scoped(*world.ws, text + "extends Far { }\n");
  world.ws->linker->link(*document, cursiv::kNoCancel);

  const auto& refs = *document->parseResult.references;
  CHECK(refs.handles.size() == kLinks);
  CHECK(std::ranges::all_of(refs.handles, [](const auto& handle) {
    return static_cast<const ws::ast::Entity*>(handle.owner)
               ->superType.resolve() == cursiv::RefState::ErrorNotFound;
  }));
  CHECK(measured.lookups.load() < 4 * kLinks);
}

// A link cancelled inside such a chain stops at its next nested resolution:
// what it left is unresolved, not failed, and a later link resolves it.
void a_cancelled_chain_stops_where_it_is() {
  constexpr std::size_t kLinks = 4000;
  constexpr std::size_t kStopAt = 1000;
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  const auto document = scoped(*world.ws, chain(kLinks));
  cursiv::CancellationTokenSource source;
  auto provider = std::make_unique<NestingProvider>(*world.ws);
  provider->stop = &source;
  provider->stopAt = kStopAt;
  const NestingProvider& measured = *provider;
  world.ws->scopeProvider = std::move(provider);
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { world.ws->linker->link(*document, source.get_token()); }));
  CHECK(measured.lookups.load() == kStopAt);

  const auto& refs = *document->parseResult.references;
  const auto& meta = *ws::generated::Workspace::kAst.meta;
  std::size_t unresolved = 0;
  for (const auto& h : refs.handles) {
    const cursiv::RefState state = meta.reference(h).load();
    CHECK(state == cursiv::RefState::Resolved ||
          state == cursiv::RefState::Unresolved);
    if (state == cursiv::RefState::Unresolved) ++unresolved;
  }
  CHECK(unresolved > kLinks / 2);

  world.ws->linker->link(*document, cursiv::kNoCancel);
  for (const auto& h : refs.handles)
    CHECK(meta.reference(h).load() == cursiv::RefState::Resolved);
}

struct ThrowingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;

  [[nodiscard]] const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    if (name == "Boom") throw std::runtime_error("provider exploded");
    return cursiv::DefaultScopeProvider::getScopeEntry(context, name);
  }
};

// A provider that throws fails the reference it was resolving; the rest of
// the work list still links, and the failure is told to the sink.
void a_throwing_provider_fails_only_its_reference() {
  World world;
  const support::CaptureSink& sunk =
      support::capture_observations(world.shared);
  const auto document = scoped(
      *world.ws,
      "datatype String\nentity P { a : Boom }\nentity Q { b : String }\n");
  world.ws->scopeProvider = std::make_unique<ThrowingProvider>(*world.ws);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(sunk.seen.size() == 1);
  if (!sunk.seen.empty()) {
    const cursiv::Observation& said = sunk.seen.front();
    CHECK(said.code == cursiv::ObservationCode::ReferenceResolutionThrew);
    CHECK(said.message ==
          "resolving the reference to 'Boom' threw: provider exploded");
    CHECK(said.uri == document->uri);
  }

  const auto& refs = *document->parseResult.references;
  CHECK(refs.handles.size() == 2);
  const auto& boomed =
      *static_cast<const ws::ast::Feature*>(refs.handles.front().owner);
  const auto& sound =
      *static_cast<const ws::ast::Feature*>(refs.handles.back().owner);
  CHECK(boomed.type.resolve() == cursiv::RefState::ErrorThrown);
  CHECK(sound.type.get() != nullptr);
  // Said as a failure of the lookup, not as a name nobody declares.
  std::vector<std::string> messages;
  refs.visitUnresolved(
      cursiv::kNoCancel,
      [&](cursiv::LinkingErrorKind why, cursiv::TextOffset, cursiv::TextOffset,
          const cursiv::ReferenceInfo& site) {
        messages.push_back(world.ws->linker->buildErrorMessage(site, why));
      });
  CHECK(messages ==
        std::vector<std::string>{
            "An error occurred while resolving reference to 'Boom': provider "
            "exploded"});
}

// Throws on `Boom`, and reads each found entity's own reference without
// needing it to resolve.
struct PeekingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;

  [[nodiscard]] const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    if (name == "Boom") throw std::runtime_error("provider exploded");
    const cursiv::AstNodeDescription* const found =
        cursiv::DefaultScopeProvider::getScopeEntry(context, name);
    if (found != nullptr && found->node != nullptr)
      if (const auto* const entity =
              cursiv::ast_cast<const ws::ast::Entity>(found->node))
        (void)entity->superType.get();
    return found;
  }
};

// The exception stays on the reference whose provider threw: a read of it
// answers the failure, and a provider that read it carries on.
void a_throwing_provider_stays_on_its_reference() {
  World world;
  const auto document =
      scoped(*world.ws, "entity A extends B { }\nentity B extends Boom { }\n");
  world.ws->scopeProvider = std::make_unique<PeekingProvider>(*world.ws);
  const auto& refs = *document->parseResult.references;
  const auto& a =
      *static_cast<const ws::ast::Entity*>(refs.handles.front().owner);
  const auto& b =
      *static_cast<const ws::ast::Entity*>(refs.handles.back().owner);

  CHECK(a.superType.get() == &b);
  CHECK(b.superType.resolve() == cursiv::RefState::ErrorThrown);
}

// Echoes every entry twice, as an outer scope re-surfacing what an inner one
// already gave does.
struct EchoingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  using DefaultScopeProvider::visitScopeEntries;

  [[nodiscard]] bool visitScopeEntries(
      const cursiv::ReferenceInfo& context, std::string_view name,
      cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
      const override {
    return cursiv::DefaultScopeProvider::visitScopeEntries(
        context, name, [&](const cursiv::AstNodeDescription& entry) {
          return visitor(entry) && visitor(entry);
        });
  }
};

void a_candidate_is_answered_once() {
  World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity Person { age : String }\n");
  world.ws->scopeProvider = std::make_unique<EchoingProvider>(*world.ws);

  CHECK(world.ws->linker->getCandidates(site(*document)).size() == 1);
}

// (subtype, supertype), the reference's own order: an Entity is a Type, a
// Type is not an Entity.
void is_subtype_reads_subtype_first() {
  const World world;
  const cursiv::AstReflection& r = *world.ws->astReflection;
  const cursiv::AstTypeTag* entity = &cursiv::kAstTypeTag<ws::ast::Entity>;
  const cursiv::AstTypeTag* type = &cursiv::kAstTypeTag<ws::ast::Type>;
  CHECK(r.isSubtype(entity, type));
  CHECK(!r.isSubtype(type, entity));
  CHECK(r.isSubtype(entity, nullptr));  // null supertype accepts everything
  CHECK(!r.isSubtype(nullptr, type));
}

// Cancellation is the one exception `force` does not isolate: it aborts
// the list, where a provider's own failure loses one reference.
struct CancellingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  cursiv::CancellationTokenSource* source = nullptr;

  [[nodiscard]] const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    if (source != nullptr) source->request_stop();
    cursiv::throwIfCancelled(source->get_token());
    return cursiv::DefaultScopeProvider::getScopeEntry(context, name);
  }
};

void cancellation_aborts_the_whole_link() {
  World world;
  const auto document = scoped(
      *world.ws,
      "datatype String\nentity P { a : String }\nentity Q { b : String }\n");
  auto provider = std::make_unique<CancellingProvider>(*world.ws);
  cursiv::CancellationTokenSource source;
  provider->source = &source;
  world.ws->scopeProvider = std::move(provider);

  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { world.ws->linker->link(*document, source.get_token()); }));
}

// Failed means an error state: before a link everything is unresolved and
// nothing has failed yet.
void any_unresolved_means_failed_not_pending() {
  const World world;
  const auto document =
      scoped(*world.ws, "datatype String\nentity P { a : Absent }\n");
  CHECK(!document->parseResult.references->anyUnresolved());
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(document->parseResult.references->anyUnresolved());
  CHECK(feature(*document).type.get() == nullptr);
  world.ws->linker->unlink(*document);
  CHECK(!document->parseResult.references->anyUnresolved());
}

void sparse_failures_keep_rank_order_across_relinks() {
  World world;
  std::string source = "datatype String\nentity P {\n";
  std::vector<std::string> missing;
  for (int i = 0; i < 4096; ++i) {
    source += "f" + std::to_string(i) + " : ";
    if (i == 0 || i == 63 || i == 64 || i == 2048 || i == 4095)
      source += missing.emplace_back("Missing" + std::to_string(i));
    else
      source += "String";
    source += '\n';
  }
  const auto document = scoped(*world.ws, source + "}\n");
  auto& refs = *document->parseResult.references;
  const auto failures = [&] {
    std::vector<std::string> names;
    refs.visitUnresolved(
        cursiv::kNoCancel,
        [&](cursiv::LinkingErrorKind, cursiv::TextOffset, cursiv::TextOffset,
            const cursiv::ReferenceInfo& site) {
          names.emplace_back(site.referenceText);
        });
    return names;
  };
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(failures() == missing);
  world.ws->linker->unlink(*document);
  CHECK(failures().empty());
  refs.force(std::span(refs.handles).last(1), cursiv::kNoCancel);
  CHECK(failures() == std::vector<std::string>{missing.back()});
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(failures() == missing);

  // Two runs meet at the unresolved handle in the middle. The index keeps one
  // row of a site repeated on either side of it.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(1);
  const auto& provider = *world.ws->referenceDescriptionProvider;
  const auto rows = provider.createDescriptions(*document, cursiv::kNoCancel);
  CHECK(rows.size() == refs.handles.size() - missing.size());
  CHECK(std::ranges::is_sorted(rows.forTarget(document->id), {},
                               &cursiv::ReferenceSite::sourceBegin));
  const auto middle = refs.handles.size() / 2;
  refs.handles[middle + 1] = refs.handles[middle - 1];
  world.shared.indexManager->updateReferences(*document, cursiv::kNoCancel);
  std::size_t indexed = 0;
  const auto target = rows.forTarget(document->id).front().targetSymbolId;
  CHECK(world.shared.indexManager->visitReferences(
      {document->id, target}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription&) { return ++indexed != 0; }));
  CHECK(indexed == rows.size() - 1);
}

namespace ns {

using tns::Kind1;
using tns::Kind2;
using tns::Use;

struct NsWorld : support::World<> {
  cursiv::CoreServices* lang = &support::add_language<cursiv::CoreServices>(
      shared, {"narrowedsite", {".ns"}, {}},
      tns::generated::NarrowedSite::createParser(),
      tns::generated::NarrowedSite::createAstReflection());

  // The `use` site: the first reference the work list names.
  static Use& use(const cursiv::Document& document) {
    return *static_cast<Use*>(
        document.parseResult.references->handles.front().owner);
  }
};

// The member admits both kinds and the site narrows to `Kind1`: the name is
// looked up among the `Kind1` only, so a nearer `Kind2` of that name is no
// candidate.
void a_homonym_of_another_class_is_skipped() {
  const NsWorld world;
  const auto document = scoped(*world.lang, "two b one b use b");
  world.lang->linker->link(*document, cursiv::kNoCancel);

  Use& site = NsWorld::use(*document);
  CHECK(site.what.resolve() == cursiv::RefState::Resolved);
  CHECK(cursiv::ast_cast<Kind1>(site.what.get()) != nullptr);
}

// Nothing of the site's class carries the name: not found, with no fallback
// target.
void a_name_only_another_class_holds_is_not_found() {
  const NsWorld world;
  const auto document = scoped(*world.lang, "one a two b use b");
  world.lang->linker->link(*document, cursiv::kNoCancel);

  Use& site = NsWorld::use(*document);
  CHECK(site.what.resolve() == cursiv::RefState::ErrorNotFound);
  CHECK(site.what.get() == nullptr);
  CHECK(cursiv::detail::RefAccess::of(site.what).node() == nullptr);
  CHECK(document->parseResult.references->anyUnresolved());
}

// The same site with a fitting name: the narrowed site resolves.
void a_narrow_that_fits_still_resolves() {
  const NsWorld world;
  const auto document = scoped(*world.lang, "one a two b use a");
  world.lang->linker->link(*document, cursiv::kNoCancel);

  Use& site = NsWorld::use(*document);
  CHECK(site.what.resolve() == cursiv::RefState::Resolved);
  CHECK(site.what.get() != nullptr);
  CHECK(cursiv::ast_cast<Kind1>(
            cursiv::detail::RefAccess::of(site.what).node()) != nullptr);

  // The site holds the narrowed class and no other the member declares.
  const cursiv::ReferenceInfo info =
      tns::generated::NarrowedSite::kAst.meta->referenceInfo(
          document->parseResult.references->handles.front());
  CHECK(info.filter().accepts(&cursiv::kAstTypeTag<Kind1>));
  CHECK(!info.filter().accepts(&cursiv::kAstTypeTag<Kind2>));
}

// A failed narrowing draws no edge: navigation follows what resolved.
void a_failed_narrowing_draws_no_edge() {
  const NsWorld world;
  const auto document = scoped(*world.lang, "one a two b use b");
  world.lang->linker->link(*document, cursiv::kNoCancel);

  bool seen = false;
  const auto& refs = *document->parseResult.references;
  refs.visitResolved(refs.handles, cursiv::kNoCancel,
                     [&](cursiv::TextOffset, cursiv::TextOffset,
                         const cursiv::AstNode&, bool) { seen = true; });
  CHECK(!seen);
}

// A multi reference site also looks up its own class only.
void a_multi_site_looks_up_its_class_only() {
  const NsWorld world;
  constexpr std::string_view text = "two b one b use b all b";
  const auto fits = scoped(*world.lang, std::string(text));
  world.lang->linker->link(*fits, cursiv::kNoCancel);
  Use& skipped = NsWorld::use(*fits);
  CHECK(skipped.all.resolve() == cursiv::RefState::Resolved);
  CHECK(skipped.all.size() == 1);
  CHECK(skipped.all.get<Kind2>(0) == nullptr);
  CHECK(cursiv::ast_cast<Kind1>(skipped.all.get<tns::Symbol>(0)) != nullptr);

  // Completion and the written name select the same branch of the union.
  const auto& tree = fits->parseResult;
  const auto info = tns::generated::NarrowedSite::kAst.meta->referenceInfo(
      tree.references->handles.back());
  CHECK(info.filter().branch(&cursiv::kAstTypeTag<Kind1>) == 1);
  std::vector<cursiv::NextFeature> next;
  constexpr cursiv::TextOffset at = text.size() - 1;
  world.lang->parser->nextFeaturesAt(tree.cst(), at, at, next,
                                     cursiv::kNoCancel);
  CHECK(std::ranges::any_of(next, [&](const auto& feature) {
    return feature.property == info.property && feature.narrow == info.narrow;
  }));

  const NsWorld other;
  const auto missing = scoped(*other.lang, "one a two b use a all b");
  other.lang->linker->link(*missing, cursiv::kNoCancel);
  Use& site = NsWorld::use(*missing);
  CHECK(site.what.resolve() == cursiv::RefState::Resolved);
  CHECK(site.all.resolve() == cursiv::RefState::ErrorNotFound);
  CHECK(cursiv::detail::RefAccess::of(site.all).items().empty());
}

// The sentence names the site's class, and the linker's one method rewords it
// for the diagnostic too.
struct Reworded final : cursiv::DefaultLinker {
  using DefaultLinker::DefaultLinker;

  [[nodiscard]] std::string buildErrorMessage(
      const cursiv::ReferenceInfo& site,
      cursiv::LinkingErrorKind) const override {
    return "not that kind: '" + std::string(site.referenceText) + "'";
  }
};

void the_diagnostic_names_the_site_s_class() {
  const auto said = [](const NsWorld& world) {
    std::vector<std::string> messages;
    for (const cursiv::Diagnostic& diagnostic :
         world.built("file:///w/a.ns", "one a two b use b")->diagnostics)
      messages.push_back(diagnostic.message);
    return messages;
  };
  NsWorld world;
  world.lang->linker = std::make_unique<Reworded>(*world.lang);
  CHECK(said(world) == std::vector<std::string>{"not that kind: 'b'"});
  CHECK(said(NsWorld()) ==
        std::vector<std::string>{
            "Could not resolve reference to Kind1 named 'b'."});
}

// Both lookups use a derived linker's methods, and every failed reference's
// diagnostic is worded by its `buildErrorMessage`, which linking never calls.
void a_derived_linker_keeps_its_lookup_and_error_hooks() {
  NsWorld world;
  struct Hooked final : cursiv::DefaultLinker {
    using DefaultLinker::DefaultLinker;
    mutable unsigned single = 0, plural = 0, errors = 0;

    const cursiv::AstNodeDescription* getCandidate(
        const cursiv::ReferenceInfo& site) const override {
      ++single;
      return DefaultLinker::getCandidate(site);
    }
    std::vector<const cursiv::AstNodeDescription*> getCandidates(
        const cursiv::ReferenceInfo& site) const override {
      ++plural;
      return DefaultLinker::getCandidates(site);
    }
    std::string buildErrorMessage(const cursiv::ReferenceInfo& site,
                                  cursiv::LinkingErrorKind why) const override {
      ++errors;
      return "custom: " + DefaultLinker::buildErrorMessage(site, why);
    }
  };
  auto service = std::make_unique<Hooked>(*world.lang);
  const Hooked* const hooked = service.get();
  world.lang->linker = std::move(service);
  const auto document = scoped(*world.lang, "two b use b all b");
  world.lang->linker->link(*document, cursiv::kNoCancel);
  Use& use = NsWorld::use(*document);
  CHECK(use.what.resolve() == cursiv::RefState::ErrorNotFound);
  CHECK(use.all.resolve() == cursiv::RefState::ErrorNotFound);
  CHECK(hooked->single == 1 && hooked->plural == 1 && hooked->errors == 0);

  const auto diagnostics = world.lang->documentValidator->validateDocument(
      *document, cursiv::kNoCancel);
  CHECK(hooked->errors == 2);
  CHECK(std::ranges::count_if(diagnostics, [](const cursiv::Diagnostic& d) {
          return d.message ==
                 "custom: Could not resolve reference to Kind1 named 'b'.";
        }) == 2);
}

void early_single_and_multi_lookups_are_reported_and_retried() {
  NsWorld world;
  const auto& sunk = support::capture_observations(world.shared);
  cursiv::Document* const document =
      world.add("file:///w/a.ns", "one a use a all a");
  CHECK(document->parseResult.references->handles.size() == 2);
  world.lang->linker->link(*document, cursiv::kNoCancel);
  CHECK(!document->hasLinkingErrors());
  CHECK(sunk.seen.size() == 2);
  for (const auto& observation : sunk.seen)
    CHECK(observation.code == cursiv::ObservationCode::ScopeReadBeforeComputed);
  support::compute_scopes(*world.lang, *document);
  world.lang->linker->link(*document, cursiv::kNoCancel);
  const Use& site = NsWorld::use(*document);
  CHECK(site.what.get() != nullptr);
  CHECK(site.all.size() == 1);
}

}  // namespace ns

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_self_hooks_take_effect();
  a_name_points_at_what_it_declares();
  reading_a_reference_resolves_it();
  a_nested_public_lookup_keeps_its_message();
  unlink_forgets_every_answer();
  the_candidate_is_the_scope_s_first_fit();
  plural_candidates_keep_first_identity_in_scope_order();
  the_failure_names_the_expected_type();
  the_policy_decides_what_a_reference_reaches();
  a_cycle_is_told_apart_from_a_missing_name();
  every_link_of_a_loop_says_cycle();
  a_reference_into_another_loop_is_not_a_cycle();
  a_lookup_through_a_failed_document_is_asked_again(false);
  a_lookup_through_a_failed_document_is_asked_again(true);
  a_long_chain_resolves_on_a_bounded_stack();
  every_link_of_a_long_loop_says_cycle(0, 1000);
  every_link_of_a_long_loop_says_cycle(10, 1000);
  every_link_of_a_long_loop_says_cycle(200, 20000);
  a_chain_into_a_document_without_scopes_is_read_once();
  a_cancelled_chain_stops_where_it_is();
  a_throwing_provider_fails_only_its_reference();
  a_throwing_provider_stays_on_its_reference();
  a_candidate_is_answered_once();
  an_early_read_is_read_again();
  is_subtype_reads_subtype_first();
  ns::a_homonym_of_another_class_is_skipped();
  ns::a_name_only_another_class_holds_is_not_found();
  ns::a_narrow_that_fits_still_resolves();
  ns::a_failed_narrowing_draws_no_edge();
  ns::a_multi_site_looks_up_its_class_only();
  ns::the_diagnostic_names_the_site_s_class();
  ns::a_derived_linker_keeps_its_lookup_and_error_hooks();
  ns::early_single_and_multi_lookups_are_reported_and_retried();
  any_unresolved_means_failed_not_pending();
  sparse_failures_keep_rank_order_across_relinks();
  cancellation_aborts_the_whole_link();
  return cursiv::test::report("DefaultLinker_test");
}
