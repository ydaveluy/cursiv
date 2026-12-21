// Names and what they reach: the linker, the name provider, references across
// documents, and the scopes computed and provided.

#include "cursiv/references/References.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/references/NarrowedSiteGrammar.hpp"
#include "core/references/SharedRecordGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectedFindReferences.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/DefaultLinker.hpp"
#include "cursiv/references/DefaultNameProvider.hpp"
#include "cursiv/references/DefaultReferences.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/references/LinkingError.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DefaultAstReflection.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/validation/DefaultDocumentValidator.hpp"
#include "cursiv/workspace/AstNodeLocator.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "languages/multiref/MultiRefGrammar.hpp"
#include "multiref/generated/MultiG/Module.hpp"
#include "multiref/generated/MultiG/Table.hpp"
#include "narrowedsite/generated/NarrowedSite/Module.hpp"
#include "narrowedsite/generated/NarrowedSite/Table.hpp"
#include "sharedrecord/generated/SharedRecord/Module.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/core/references/WorkspaceScopeProvider.hpp"
#include "workspace/generated/Workspace/Module.hpp"
#include "workspace/generated/Workspace/Table.hpp"

namespace {

struct CountingReferences final : cursiv::DefaultReferences {
  using DefaultReferences::DefaultReferences;
  mutable int nodes = 0;
  mutable int sites = 0;
  std::vector<const cursiv::AstNode*> getSelfNodes(
      const cursiv::AstNode& node,
      const std::optional<cursiv::ReferenceDescription>& group,
      const cursiv::CancellationToken& token) const override {
    ++nodes;
    return DefaultReferences::getSelfNodes(node, group, token);
  }
  std::vector<cursiv::ReferenceDescription> getSelfReferences(
      std::span<const cursiv::AstNode* const> members,
      const cursiv::CancellationToken& token) const override {
    ++sites;
    return DefaultReferences::getSelfReferences(members, token);
  }
};

}  // namespace

// What a name points at. Reading a reference resolves it, through the linker.
namespace linker {

namespace {

struct World : support::CoreWorkspace {
  std::shared_ptr<cursiv::Document> scoped(std::string text) const {
    auto document = shared.documentFactory->fromString(
        std::move(text), "file:///w/a.ws", cursiv::kNoCancel);
    shared.documents->addDocument(document);
    document->localSymbols =
        ws->scopeComputation->collectLocalSymbols(*document, cursiv::kNoCancel);
    document->state = cursiv::DocumentState::ComputedScopes;
    return document;
  }

  // The first feature of the first entity -- the one reference the fixture has.
  // The owner is what the work list names, so no walk and no cast is needed.
  static ws::ast::Feature& feature(const cursiv::Document& document) {
    return *static_cast<ws::ast::Feature*>(
        document.parseResult.references->handles.front().owner);
  }
};

void a_name_points_at_what_it_declares() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity Person { age : String }\n");
  world.ws->linker->link(*document, cursiv::kNoCancel);

  ws::ast::Feature& age = World::feature(*document);
  const ws::ast::Type* const target = age.type.get();
  CHECK(target != nullptr);
  CHECK(world.ws->nameProvider->getName(*target) ==
        std::optional<std::string_view>("String"));
}

// Reading the reference resolves it: nothing forced this one.
void reading_a_reference_resolves_it() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity Person { age : String }\n");
  // No `link` call at all: only the linker set, as a build would.
  document->parseResult.references->linker = world.ws->linker.get();

  ws::ast::Feature& age = World::feature(*document);
  CHECK(age.type.get() != nullptr);
}

// A read made while the document is below `ComputedScopes` fails and is not
// kept: once the scopes are computed, the same reference resolves.
void an_early_read_is_read_again() {
  const World world;
  const auto document = world.shared.documentFactory->fromString(
      "datatype String\nentity Person { age : String }\n", "file:///w/a.ws",
      cursiv::kNoCancel);
  world.shared.documents->addDocument(document);
  ws::ast::Feature& age = World::feature(*document);
  // Before any linker is set, then with one set below `ComputedScopes`.
  CHECK(age.type.get() == nullptr);
  CHECK(age.type.resolve() == cursiv::RefState::Unresolved);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(age.type.resolve() == cursiv::RefState::Unresolved);

  document->localSymbols = world.ws->scopeComputation->collectLocalSymbols(
      *document, cursiv::kNoCancel);
  document->state = cursiv::DocumentState::ComputedScopes;
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(age.type.get() != nullptr);
}

// A name nothing declares stays unresolved, and says so rather than lying.
void an_unknown_name_resolves_to_nothing() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity Person { age : Absent }\n");
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(World::feature(*document).type.get() == nullptr);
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
        message = services.linker->createLinkingError(missing).message;
      }
      return DefaultScopeProvider::getScopeEntry(context, name);
    }
  };
  const auto document =
      world.scoped("datatype String\nentity Person { age : String }\n");
  auto provider = std::make_unique<Nested>(*world.ws);
  const Nested* const nested = provider.get();
  world.ws->scopeProvider = std::move(provider);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(World::feature(*document).type.get() != nullptr);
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
      world.scoped("datatype String\nentity Person { age : String }\n");
  auto provider = std::make_unique<Counting>(*world.ws);
  const Counting* const counting = provider.get();
  world.ws->scopeProvider = std::move(provider);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(World::feature(*document).type.get() != nullptr);
  CHECK(counting->asked == 1);  // kept: a second read asks nothing

  world.ws->linker->unlink(*document);
  CHECK(World::feature(*document).type.get() != nullptr);
  CHECK(counting->asked == 2);
}

void the_candidate_is_the_scope_s_first_fit() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity Person { age : String }\n");
  const cursiv::ReferenceInfo site =
      ws::generated::Workspace::kAst.meta->referenceInfo(
          document->parseResult.references->handles.front());

  const cursiv::AstNodeDescription* const found =
      world.ws->linker->getCandidate(site);
  CHECK(found != nullptr && found->name == "String");

  // A site that spells nothing resolves to nothing, worded like any failure.
  cursiv::ReferenceInfo nameless = site;
  nameless.referenceText = {};
  CHECK(world.ws->linker->getCandidate(nameless) == nullptr);
  CHECK(world.ws->linker->getCandidates(nameless).empty());
  CHECK(world.ws->linker->createLinkingError(nameless).message ==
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

// The sentence names the type the member wanted, which is the half that tells
// a reader why a visible name was refused: `Entity::superType` holds entities,
// and `String` is a datatype.
void the_failure_names_the_expected_type() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity Person extends String { }\n");
  const cursiv::ReferenceInfo site =
      ws::generated::Workspace::kAst.meta->referenceInfo(
          document->parseResult.references->handles.front());

  CHECK(world.ws->linker->getCandidate(site) == nullptr);
  CHECK(world.ws->linker->createLinkingError(site).message ==
        "Could not resolve reference to Entity named 'String'.");
}

// A name nothing declares reads the same way, and that is deliberate: the
// member's type is what the reader has to satisfy either way.
void a_name_nothing_declares_reads_the_same() {
  const World world;
  const auto document = world.scoped("entity Person extends Absent { }\n");
  const cursiv::ReferenceInfo site =
      ws::generated::Workspace::kAst.meta->referenceInfo(
          document->parseResult.references->handles.front());

  CHECK(world.ws->linker->getCandidate(site) == nullptr);
  CHECK(world.ws->linker->createLinkingError(site).message ==
        "Could not resolve reference to Entity named 'Absent'.");
}

// `StrinG` resolves `String` under an insensitive provider, and the linker
// itself compares nothing: `getCandidate` and `getCandidates` answer the same
// walk, under both policies.
void the_policy_decides_what_a_reference_reaches() {
  World world;
  const auto document =
      world.scoped("datatype String\nentity HasAuthor { author : StrinG }\n");

  // Case-sensitive (the default): no target.
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(World::feature(*document).type.get() == nullptr);

  // The same document under an insensitive provider: the reference reaches
  // the `String` the author declared, spelling untouched.
  world.ws->scopeProvider =
      std::make_unique<ws::WorkspaceScopeProvider>(*world.ws);
  world.ws->linker->unlink(*document);
  world.ws->linker->link(*document, cursiv::kNoCancel);
  const ws::ast::Type* const target = World::feature(*document).type.get();
  CHECK(target != nullptr);
  CHECK(world.ws->nameProvider->getName(*target) ==
        std::optional<std::string_view>("String"));

  // The two candidate questions agree, head and set.
  const cursiv::ReferenceInfo site =
      ws::generated::Workspace::kAst.meta->referenceInfo(
          document->parseResult.references->handles.front());
  const cursiv::AstNodeDescription* const one =
      world.ws->linker->getCandidate(site);
  const auto all = world.ws->linker->getCandidates(site);
  CHECK(one != nullptr && !all.empty() && all.front() == one);
  CHECK(one != nullptr && one->name == "String");
}

// An alias-chasing provider: its answer depends on the candidate's own
// reference, read as any reader reads it.
struct ChasingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;

  [[nodiscard]] const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    const cursiv::AstNodeDescription* const found =
        cursiv::DefaultScopeProvider::getScopeEntry(context, name);
    if (found == nullptr || found->node == nullptr) return found;
    if (const auto* const entity =
            cursiv::ast_cast<const ws::ast::Entity>(found->node))
      if (entity->superType.get() == nullptr)
        return nullptr;  // the chase failed, so the answer is unknown
    return found;
  }
};

// A language says what a declaration's group is and where it is declared, and
// the queries follow: the declaration answers with its group, and a reference
// search lists the declaration sites it gives.
void the_self_hooks_take_effect() {
  World world;
  const auto document =
      world.scoped("datatype String\nentity P { age : String }\n");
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
  const auto document = world.scoped("entity A extends A { }\n");
  world.ws->scopeProvider = std::make_unique<ChasingProvider>(*world.ws);
  world.ws->linker->link(*document, cursiv::kNoCancel);

  const auto& a = *static_cast<const ws::ast::Entity*>(
      document->parseResult.references->handles.front().owner);
  CHECK(a.superType.resolve() == cursiv::RefState::ErrorCycle);

  std::vector<cursiv::Diagnostic> diagnostics;
  world.ws->documentValidator->validateDocument(*document, diagnostics,
                                                cursiv::kNoCancel);
  bool said = false;
  for (const cursiv::Diagnostic& d : diagnostics)
    said = said || d.message == "Cyclic reference resolution detected for 'A'.";
  CHECK(said);
}

// Every link of the loop says cycle, not just the one that noticed: a loop of
// two failed because of the loop, on both sides.
void every_link_of_a_loop_says_cycle() {
  World world;
  const auto document =
      world.scoped("entity A extends B { }\nentity B extends A { }\n");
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

// A chain of forward references nests one resolution per link. Past a bound
// of native stack the deepest link is resolved first: every link resolves, and
// the calls never stand as deep as the chain is long.
void a_long_chain_resolves_on_a_bounded_stack() {
  constexpr std::size_t kLinks = 20000;
  std::string text;
  for (std::size_t i = 0; i < kLinks; ++i)
    text += "entity E" + std::to_string(i) + " extends E" +
            std::to_string(i + 1) + " { }\n";
  text += "entity E" + std::to_string(kLinks) + " { }\n";
  World world;
  // One thread walks the whole list, so nothing but the bound cuts the chain.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  const auto document = world.scoped(text);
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

// A link cancelled inside such a chain stops at its next nested resolution:
// what it left is unresolved, not failed, and a later link resolves it.
void a_cancelled_chain_stops_where_it_is() {
  constexpr std::size_t kLinks = 4000;
  constexpr std::size_t kStopAt = 1000;
  std::string text;
  for (std::size_t i = 0; i < kLinks; ++i)
    text += "entity E" + std::to_string(i) + " extends E" +
            std::to_string(i + 1) + " { }\n";
  text += "entity E" + std::to_string(kLinks) + " { }\n";
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  const auto document = world.scoped(text);
  cursiv::CancellationTokenSource source;
  auto provider = std::make_unique<NestingProvider>(*world.ws);
  provider->stop = &source;
  provider->stopAt = kStopAt;
  const NestingProvider& measured = *provider;
  world.ws->scopeProvider = std::move(provider);
  bool cancelled = false;
  try {
    world.ws->linker->link(*document, source.get_token());
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled);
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
  const auto document = world.scoped(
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
        messages.push_back(
            world.ws->linker->createLinkingError(site, why).message);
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
      world.scoped("entity A extends B { }\nentity B extends Boom { }\n");
  world.ws->scopeProvider = std::make_unique<PeekingProvider>(*world.ws);
  document->parseResult.references->linker = world.ws->linker.get();
  document->parseResult.references->document = document.get();
  const auto& refs = *document->parseResult.references;
  const auto& a =
      *static_cast<const ws::ast::Entity*>(refs.handles.front().owner);
  const auto& b =
      *static_cast<const ws::ast::Entity*>(refs.handles.back().owner);

  bool threw = false;
  try {
    CHECK(a.superType.get() == &b);
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(!threw);
  CHECK(b.superType.resolve() == cursiv::RefState::ErrorThrown);
}

// Moves the site's document past `ComputedScopes` while it looks, as the
// worker scoping that document does beside a read, and finds nothing.
struct StateMovingProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  cursiv::Document* moved = nullptr;

  [[nodiscard]] const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo&, std::string_view) const override {
    moved->state = cursiv::DocumentState::ComputedScopes;
    return nullptr;
  }
};

// Judged on the state the read began at: a failure that started below
// `ComputedScopes` is not kept, whatever state the document reached meanwhile.
void an_early_failure_is_judged_where_the_read_began() {
  World world;
  const auto document = world.shared.documentFactory->fromString(
      "datatype String\nentity Person { age : String }\n", "file:///w/a.ws",
      cursiv::kNoCancel);
  world.shared.documents->addDocument(document);
  document->state = cursiv::DocumentState::IndexedContent;
  auto provider = std::make_unique<StateMovingProvider>(*world.ws);
  provider->moved = document.get();
  world.ws->scopeProvider = std::move(provider);
  document->parseResult.references->linker = world.ws->linker.get();
  document->parseResult.references->document = document.get();

  CHECK(World::feature(*document).type.resolve() ==
        cursiv::RefState::Unresolved);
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
      world.scoped("datatype String\nentity Person { age : String }\n");
  world.ws->scopeProvider = std::make_unique<EchoingProvider>(*world.ws);

  const cursiv::ReferenceInfo site =
      ws::generated::Workspace::kAst.meta->referenceInfo(
          document->parseResult.references->handles.front());
  CHECK(world.ws->linker->getCandidates(site).size() == 1);
}

// A lookup before the local symbols exist fails, and the sink says so.
void an_early_read_is_said() {
  World world;
  const support::CaptureSink& sunk =
      support::capture_observations(world.shared);

  const auto document = world.shared.documentFactory->fromString(
      "datatype String\nentity Person { age : String }\n", "file:///w/a.ws",
      cursiv::kNoCancel);
  world.shared.documents->addDocument(document);

  const cursiv::ReferenceInfo site =
      ws::generated::Workspace::kAst.meta->referenceInfo(
          document->parseResult.references->handles.front());
  (void)world.ws->linker->getCandidate(site);
  CHECK(!sunk.seen.empty());
  if (!sunk.seen.empty())
    CHECK(sunk.seen.front().code ==
          cursiv::ObservationCode::ScopeReadBeforeComputed);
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
  const auto document = world.scoped(
      "datatype String\nentity P { a : String }\nentity Q { b : String }\n");
  auto provider = std::make_unique<CancellingProvider>(*world.ws);
  cursiv::CancellationTokenSource source;
  provider->source = &source;
  world.ws->scopeProvider = std::move(provider);

  bool cancelled = false;
  try {
    world.ws->linker->link(*document, source.get_token());
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled);
}

// Failed means an error state: before a link everything is unresolved and
// nothing has failed yet.
void any_unresolved_means_failed_not_pending() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity P { a : Absent }\n");
  CHECK(!document->parseResult.references->anyUnresolved());
  world.ws->linker->link(*document, cursiv::kNoCancel);
  CHECK(document->parseResult.references->anyUnresolved());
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
  const auto document = world.scoped(source + "}\n");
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

  // One row per resolved name, in rank order, and a site listed twice across
  // the seam of two runs is still one row. Runs have the same boundaries with
  // or without workers.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(1);
  const auto& provider = *world.ws->referenceDescriptionProvider;
  const auto rows = provider.createDescriptions(*document, cursiv::kNoCancel);
  CHECK(rows.size() == refs.handles.size() - missing.size());
  CHECK(
      std::ranges::is_sorted(rows.byTarget.at(document->id) | std::views::join,
                             {}, &cursiv::ReferenceSite::sourceBegin));
  refs.handles[cursiv::detail::kReferenceRun] =
      refs.handles[cursiv::detail::kReferenceRun - 1];
  CHECK(provider.createDescriptions(*document, cursiv::kNoCancel).size() ==
        rows.size() - 1);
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

  std::shared_ptr<cursiv::Document> scoped(std::string text) const {
    auto document = shared.documentFactory->fromString(
        std::move(text), "file:///w/a.ns", cursiv::kNoCancel);
    shared.documents->addDocument(document);
    document->localSymbols = lang->scopeComputation->collectLocalSymbols(
        *document, cursiv::kNoCancel);
    document->state = cursiv::DocumentState::ComputedScopes;
    return document;
  }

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
  const auto document = world.scoped("two b one b use b");
  world.lang->linker->link(*document, cursiv::kNoCancel);

  Use& site = NsWorld::use(*document);
  CHECK(site.what.resolve() == cursiv::RefState::Resolved);
  CHECK(cursiv::ast_cast<Kind1>(site.what.get()) != nullptr);
}

// Nothing of the site's class carries the name: not found, with no fallback
// target.
void a_name_only_another_class_holds_is_not_found() {
  const NsWorld world;
  const auto document = world.scoped("one a two b use b");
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
  const auto document = world.scoped("one a two b use a");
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
  const auto document = world.scoped("one a two b use b");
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
  const auto fits = world.scoped(std::string(text));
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
  const auto missing = other.scoped("one a two b use a all b");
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

  [[nodiscard]] cursiv::LinkingError createLinkingError(
      const cursiv::ReferenceInfo& site, cursiv::LinkingErrorKind,
      const cursiv::AstNodeDescription* description) const override {
    return {"not that kind: '" + std::string(site.referenceText) + "'", site,
            description};
  }
};

void the_diagnostic_names_the_site_s_class() {
  NsWorld world;
  const auto document = world.scoped("one a two b use b");
  world.lang->linker->link(*document, cursiv::kNoCancel);

  const auto has = [](const std::vector<cursiv::Diagnostic>& diagnostics,
                      std::string_view message) {
    for (const cursiv::Diagnostic& d : diagnostics)
      if (d.message == message) return true;
    return false;
  };

  std::vector<cursiv::Diagnostic> diagnostics;
  world.lang->documentValidator->validateDocument(*document, diagnostics,
                                                  cursiv::kNoCancel);
  CHECK(has(diagnostics, "Could not resolve reference to Kind1 named 'b'."));

  world.lang->linker = std::make_unique<Reworded>(*world.lang);
  world.lang->linker->unlink(*document);
  world.lang->linker->link(*document, cursiv::kNoCancel);
  diagnostics.clear();
  world.lang->documentValidator->validateDocument(*document, diagnostics,
                                                  cursiv::kNoCancel);
  CHECK(has(diagnostics, "not that kind: 'b'"));
}

// Both lookups use a derived linker's methods, and every failed reference's
// diagnostic is worded by its `createLinkingError`, which linking never calls.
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
    cursiv::LinkingError createLinkingError(
        const cursiv::ReferenceInfo& site, cursiv::LinkingErrorKind why,
        const cursiv::AstNodeDescription* description) const override {
      ++errors;
      auto error = DefaultLinker::createLinkingError(site, why, description);
      error.message = "custom: " + error.message;
      return error;
    }
  };
  auto service = std::make_unique<Hooked>(*world.lang);
  const Hooked* const hooked = service.get();
  world.lang->linker = std::move(service);
  const auto document = world.scoped("two b use b all b");
  world.lang->linker->link(*document, cursiv::kNoCancel);
  Use& use = NsWorld::use(*document);
  CHECK(use.what.resolve() == cursiv::RefState::ErrorNotFound);
  CHECK(use.all.resolve() == cursiv::RefState::ErrorNotFound);
  CHECK(hooked->single == 1 && hooked->plural == 1 && hooked->errors == 0);

  std::vector<cursiv::Diagnostic> diagnostics;
  world.lang->documentValidator->validateDocument(*document, diagnostics,
                                                  cursiv::kNoCancel);
  CHECK(hooked->errors == 2);
  CHECK(std::ranges::count_if(diagnostics, [](const cursiv::Diagnostic& d) {
          return d.message ==
                 "custom: Could not resolve reference to Kind1 named 'b'.";
        }) == 2);
}

void early_single_and_multi_lookups_are_reported_and_retried() {
  NsWorld world;
  const auto& sunk = support::capture_observations(world.shared);
  const auto document = world.shared.documentFactory->fromString(
      "one a use a all a", "file:///w/a.ns", cursiv::kNoCancel);
  world.shared.documents->addDocument(document);
  CHECK(document->parseResult.references->handles.size() == 2);
  world.lang->linker->link(*document, cursiv::kNoCancel);
  CHECK(!document->hasLinkingErrors());
  CHECK(sunk.seen.size() == 2);
  for (const auto& observation : sunk.seen)
    CHECK(observation.code == cursiv::ObservationCode::ScopeReadBeforeComputed);
  document->localSymbols = world.lang->scopeComputation->collectLocalSymbols(
      *document, cursiv::kNoCancel);
  document->state = cursiv::DocumentState::ComputedScopes;
  const Use& site = NsWorld::use(*document);
  CHECK(site.what.get() != nullptr);
  CHECK(site.all.size() == 1);
}

}  // namespace ns

}  // namespace

void run() {
  the_self_hooks_take_effect();
  a_name_points_at_what_it_declares();
  reading_a_reference_resolves_it();
  an_unknown_name_resolves_to_nothing();
  a_nested_public_lookup_keeps_its_message();
  unlink_forgets_every_answer();
  the_candidate_is_the_scope_s_first_fit();
  plural_candidates_keep_first_identity_in_scope_order();
  the_failure_names_the_expected_type();
  a_name_nothing_declares_reads_the_same();
  the_policy_decides_what_a_reference_reaches();
  a_cycle_is_told_apart_from_a_missing_name();
  every_link_of_a_loop_says_cycle();
  a_long_chain_resolves_on_a_bounded_stack();
  a_cancelled_chain_stops_where_it_is();
  a_throwing_provider_fails_only_its_reference();
  a_throwing_provider_stays_on_its_reference();
  an_early_failure_is_judged_where_the_read_began();
  a_candidate_is_answered_once();
  an_early_read_is_said();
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
}

}  // namespace linker

// The declared name of a node and where it was written.
namespace name_provider {

namespace {

// A container, because `getNameNode` asks the grammar which record wrote the
// name.
cursiv::CoreServices& language() {
  static cursiv::SharedCoreServices shared;
  static cursiv::CoreServices services(shared);
  static const bool ready = [] {
    services.languageMetaData = {"workspace", {".ws"}, {}};
    services.parser = ws::generated::Workspace::createParser();
    return true;
  }();
  (void)ready;
  return services;
}

const cursiv::NameProvider& provider() {
  static const cursiv::DefaultNameProvider instance(language());
  return instance;
}

// A real document, because that is what a caller has: the tree the node's id
// indexes lives in it, and the AST borrows every identifier it holds.
struct Parsed {
  cursiv::Document document;
  cursiv::ParseResult& result;

  explicit Parsed(std::string text)
      : document(cursiv::TextDocument::create("file:///t.ws", "ws", 1,
                                              std::move(text))),
        result(document.parseResult) {
    result = language().parser->parse(document.textDocument().getText(),
                                      cursiv::kNoCancel);
    if (result.value != nullptr) result.value->parent = &document;
  }
};

// Walks the AST for the first node whose name matches.
const cursiv::AstNode* find_named(const cursiv::ParseResult& r,
                                  std::string_view name) {
  for (const cursiv::AstNode* const node : r.nodes()) {
    const auto found = provider().getName(*node);
    if (found.has_value() && *found == name) return node;
  }
  return nullptr;
}

void a_named_node_answers_its_name() {
  const Parsed p("datatype String\nentity Person { age : String }\n");
  CHECK(p.result.value != nullptr);

  const cursiv::AstNode* const person = find_named(p.result, "Person");
  CHECK(person != nullptr);
  CHECK(find_named(p.result, "String") != nullptr);
  CHECK(find_named(p.result, "age") != nullptr);
  // Nothing declares this.
  CHECK(find_named(p.result, "nope") == nullptr);
}

// The root of a workspace is unnamed: it declares no `name` member.
void an_unnamed_node_answers_nothing() {
  const Parsed p("datatype String\n");
  CHECK(!provider().getName(*p.result.value).has_value());
}

// The range is where the text is, the name is what it means.
void the_name_node_is_the_text_it_was_read_from() {
  const Parsed p("datatype String\nentity Person { age : String }\n");
  const std::string_view src = p.document.textDocument().getText();
  const cursiv::AstNode* const person = find_named(p.result, "Person");

  // The document is found by the walk up; passing it explicitly is the same
  // answer, one lookup cheaper.
  const auto nameNode = provider().getNameNode(*person, cursiv::kNoCancel);
  const auto passed =
      provider().getNameNode(*person, cursiv::kNoCancel, &p.document);
  CHECK(nameNode);
  CHECK(passed && passed.id == nameNode.id);
  CHECK(static_cast<bool>(nameNode));
  CHECK(nameNode.text() == "Person");
  CHECK(nameNode.begin() == src.find("Person"));
  CHECK(nameNode.end() == src.find("Person") + 6);
}

void an_unnamed_node_has_no_name_node() {
  const Parsed p("datatype String\n");
  CHECK(!provider().getNameNode(*p.result.value, cursiv::kNoCancel));
}

// A node built by hand belongs to no tree: it has a name and no range.
void a_handmade_node_has_a_name_and_no_range() {
  const Parsed p("datatype String\n");
  ws::ast::DataType made;
  made.type = &cursiv::kAstTypeTag<ws::ast::DataType>;
  made.name = "Invented";
  CHECK(provider().getName(made) ==
        std::optional<std::string_view>("Invented"));
  CHECK(made.cstNodeId == cursiv::kNoNode);
  CHECK(!provider().getNameNode(made, cursiv::kNoCancel));
}

// A declared name that matched nothing is the empty name, not "no name": the
// class answers, and what it spells is the caller's to judge.
void an_empty_name_is_still_a_name() {
  ws::ast::DataType made;
  made.type = &cursiv::kAstTypeTag<ws::ast::DataType>;
  const std::optional<std::string_view> name = provider().getName(made);
  CHECK(name.has_value());
  CHECK(name->empty());
}

}  // namespace

void run() {
  a_named_node_answers_its_name();
  an_unnamed_node_answers_nothing();
  the_name_node_is_the_text_it_was_read_from();
  an_unnamed_node_has_no_name_node();
  a_handmade_node_has_a_name_and_no_range();
  an_empty_name_is_still_a_name();
}

}  // namespace name_provider

// Navigation over a multi reference: a declaration one targets stands
// for its whole overload set -- in the answer under the caret, and in the
// rows find-references emits.
namespace references {

namespace {

namespace ct = cursiv::test;

// With LSP services too: the editor gets the same answer about a group.
struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* mref = &support::add_language<cursiv::LspServices>(
      shared, {"multiref", {".mref"}, {}},
      fmulti::generated::MultiG::createParser(),
      fmulti::generated::MultiG::createAstReflection());

  cursiv::Document* built(std::string text) const {
    return support::built(shared, "file:///q.mref", std::move(text));
  }
};

void reading_a_multi_reference_before_scopes_keeps_it_pending() {
  World world;
  struct Read final : cursiv::DocumentPhaseListener {
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (state != cursiv::DocumentState::IndexedContent) return;
      const auto* model = document.parseResult.valueAs<fmulti::ast::Model>();
      CHECK(model->query->pick->name.empty());
      CHECK(!document.hasLinkingErrors());
    }
  } read;
  world.shared.documentBuilder->addDocumentPhaseListener(read);
  const auto* document = world.built("SELECT t FROM t, t");
  world.shared.documentBuilder->removeDocumentPhaseListener(read);
  const auto* model = document->parseResult.valueAs<fmulti::ast::Model>();
  CHECK(model->query->pick->name.size() == 2);
  CHECK(document->diagnostics.empty());
}

void a_single_child_accepts_no_index() {
  World world;
  auto* document = world.built("SELECT t FROM t");
  auto* model = document->parseResult.valueAs<fmulti::ast::Model>();
  const auto& locator = *world.mref->astNodeLocator;
  CHECK(locator.getAstNode(*model, "/query") == model->query);
  CHECK(locator.getAstNode(*model, "/query@0") == nullptr);
  CHECK(locator.getAstNode(*model, "/query@4294967295") == nullptr);
}

void navigation_uses_the_documents_language_id() {
  World world;
  auto document = world.shared.documentFactory->fromTextDocument(
      cursiv::TextDocument::create("file:///without-extension", "multiref", 1,
                                   "SELECT t FROM t, t"),
      cursiv::kNoCancel);
  world.shared.documents->addDocument(document);
  cursiv::Document* const set[] = {document.get()};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  const auto declaration = world.mref->references->findDeclarations(
      *document, 14, cursiv::kNoCancel);
  CHECK(declaration.targets.size() == 2);
  if (declaration.targets.size() != 2) return;
  const auto references = world.mref->references->findReferences(
      {declaration.targets.data(), 1}, {.includeDeclaration = true},
      cursiv::kNoCancel);
  CHECK(references.size() == 3);
  CHECK(references[1].sourceBegin == 14 && references[1].sourceEnd == 15);
  CHECK(references[2].sourceBegin == 17 && references[2].sourceEnd == 18);
}

// The document's own edges, and one more multi site that starts where the
// first one does and ends further: another reference.
struct WiderSiteReferences final : cursiv::DocumentReferences {
  WiderSiteReferences(std::unique_ptr<cursiv::DocumentReferences> in,
                      const cursiv::AstNode& foreign)
      : inner(std::move(in)), other(&foreign) {}
  std::unique_ptr<cursiv::DocumentReferences> inner;
  const cursiv::AstNode* other;

  cursiv::RefState resolve(
      const cursiv::detail::RefAccess& ref) const override {
    return inner->resolve(ref);
  }
  void force(std::span<const cursiv::detail::RefHandle> which,
             const cursiv::CancellationToken& token) override {
    inner->force(which, token);
  }
  void forceAt(cursiv::TextOffset offset,
               const cursiv::CancellationToken& token) override {
    inner->forceAt(offset, token);
  }
  void visitResolved(std::span<const cursiv::detail::RefHandle> which,
                     const cursiv::CancellationToken& token,
                     cursiv::ResolvedReferenceVisitor visitor) const override {
    std::optional<cursiv::TextOffset> first;
    inner->visitResolved(which, token,
                         [&](cursiv::TextOffset begin, cursiv::TextOffset end,
                             const cursiv::AstNode& target, bool multi) {
                           if (multi && !first) first = begin;
                           visitor(begin, end, target, multi);
                         });
    if (first)
      visitor(*first, static_cast<cursiv::TextOffset>(*first + 4), *other,
              true);
  }
  void reset() noexcept override { inner->reset(); }
  [[nodiscard]] bool anyUnresolved() const noexcept override {
    return inner->anyUnresolved();
  }
  void visitUnresolved(
      const cursiv::CancellationToken& token,
      cursiv::UnresolvedReferenceVisitor visitor) const override {
    inner->visitUnresolved(token, visitor);
  }
  // The wider site too, where the whole visit draws it.
  void visitIn(cursiv::TextOffset from, cursiv::TextOffset to,
               const cursiv::CancellationToken& token,
               cursiv::ResolvedReferenceVisitor resolved,
               cursiv::UnresolvedReferenceVisitor unresolved) const override {
    inner->visitIn(from, to, token, resolved, unresolved);
    visitResolved(inner->handles, token,
                  [&](cursiv::TextOffset begin, cursiv::TextOffset end,
                      const cursiv::AstNode& target, bool multi) {
                    if (&target == other && begin <= to && end >= from)
                      resolved(begin, end, target, multi);
                  });
  }
};

// A multi reference is told apart by the whole span of its name: another one
// that starts at the same offset adds none of its targets to the group.
void a_group_is_its_own_sites_targets() {
  World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  document->parseResult.references = std::make_unique<WiderSiteReferences>(
      std::move(document->parseResult.references),
      *document->parseResult.value);
  const auto declaration = world.mref->references->findDeclarations(
      *document, 14, cursiv::kNoCancel);
  CHECK(declaration.targets.size() == 2);
  CHECK(std::ranges::find(declaration.targets, document->parseResult.value) ==
        declaration.targets.end());
}

// A name that resolved over [0, 10), and inside it one that failed over
// [3, 6). The document's own references are kept, unread, for their tree.
struct NestedFailureReferences final : cursiv::DocumentReferences {
  NestedFailureReferences(std::unique_ptr<cursiv::DocumentReferences> in,
                          const cursiv::AstNode& node)
      : inner(std::move(in)), target(&node) {}
  std::unique_ptr<cursiv::DocumentReferences> inner;
  const cursiv::AstNode* target;

  cursiv::RefState resolve(const cursiv::detail::RefAccess&) const override {
    return cursiv::RefState::ErrorNotFound;
  }
  void force(std::span<const cursiv::detail::RefHandle>,
             const cursiv::CancellationToken&) override {}
  void forceAt(cursiv::TextOffset, const cursiv::CancellationToken&) override {}
  void visitResolved(std::span<const cursiv::detail::RefHandle>,
                     const cursiv::CancellationToken&,
                     cursiv::ResolvedReferenceVisitor visitor) const override {
    visitor(0, 10, *target, false);
  }
  void reset() noexcept override {}
  [[nodiscard]] bool anyUnresolved() const noexcept override { return true; }
  void visitUnresolved(
      const cursiv::CancellationToken&,
      cursiv::UnresolvedReferenceVisitor visitor) const override {
    static constexpr cursiv::PropertyMetaData property{"inner"};
    cursiv::ReferenceInfo site;
    site.property = &property;
    visitor(cursiv::LinkingErrorKind::NotFound, 3, 6, site);
  }
  void visitIn(cursiv::TextOffset, cursiv::TextOffset,
               const cursiv::CancellationToken& token,
               cursiv::ResolvedReferenceVisitor resolved,
               cursiv::UnresolvedReferenceVisitor unresolved) const override {
    visitResolved(handles, token, resolved);
    visitUnresolved(token, unresolved);
  }
};

// The narrowest name under the caret keeps it, even one that resolved to
// nothing: the target of the name around it is not offered.
void a_failed_name_inside_a_resolved_one_keeps_the_caret() {
  World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  document->parseResult.references = std::make_unique<NestedFailureReferences>(
      std::move(document->parseResult.references),
      *document->parseResult.value);
  const auto declaration =
      world.mref->references->findDeclarations(*document, 4, cursiv::kNoCancel);
  CHECK(declaration.targets.empty());
  CHECK(declaration.span.begin == 3 && declaration.span.end == 6);

  std::vector<cursiv::Diagnostic> diagnostics;
  world.mref->documentValidator->validateDocument(*document, diagnostics,
                                                  cursiv::kNoCancel);
  CHECK(diagnostics.size() == 1);
  if (diagnostics.empty()) return;
  const auto& diagnostic = diagnostics.front();
  const auto* property = diagnostic.dataField(cursiv::kLinkingProperty);
  CHECK(property && property->string() == "inner");
  CHECK(!diagnostic.dataField(cursiv::kLinkingContainerType));
}

void navigation_resolves_a_reference_at_computed_scopes() {
  linker::World world;
  cursiv::CancellationTokenSource lookupCancellation;
  struct CancellingScope final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    cursiv::CancellationTokenSource* source = nullptr;
    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo& context,
        std::string_view name) const override {
      const auto* found = DefaultScopeProvider::getScopeEntry(context, name);
      if (source != nullptr) source->request_stop();
      return found;
    }
  };
  auto scope = std::make_unique<CancellingScope>(*world.ws);
  auto* customScope = scope.get();
  customScope->source = &lookupCancellation;
  world.ws->scopeProvider = std::move(scope);
  const std::string text = "datatype T entity E { f : T g : T }";
  auto document = world.shared.documents->createDocument(
      "file:///lazy.ws", text, cursiv::kNoCancel);
  cursiv::Document* documents[] = {document.get()};
  cursiv::CancellationTokenSource buildCancellation;
  struct Cut final : cursiv::DocumentPhaseListener {
    cursiv::CancellationTokenSource* source;
    void onDocumentPhase(cursiv::Document&, cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (state == cursiv::DocumentState::ComputedScopes)
        source->request_stop();
    }
  } cut;
  cut.source = &buildCancellation;
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  builder.addDocumentPhaseListener(cut);
  lock.write([&](const cursiv::CancellationToken&) {
    builder.build(documents, buildCancellation.get_token());
  });
  builder.removeDocumentPhaseListener(cut);
  CHECK(document->state.load() == cursiv::DocumentState::ComputedScopes);
  const auto offset = static_cast<cursiv::TextOffset>(text.find("T g"));
  bool cancelled = false;
  (void)lock.read(
      [&] {
        try {
          (void)world.ws->references->findDeclarations(
              *document, offset, lookupCancellation.get_token());
        } catch (const cursiv::OperationCancelled&) {
          cancelled = true;
        }
      },
      cursiv::kNoCancel);
  CHECK(cancelled);
  customScope->source = nullptr;
  (void)lock.read(
      [&] {
        const auto found = world.ws->references->findDeclarations(
            *document, offset, cursiv::kNoCancel);
        CHECK(found.targets.size() == 1);
        CHECK(found.span.begin == offset && found.span.end == offset + 1);
      },
      cursiv::kNoCancel);
}

void cancelled_visits_stop_even_without_a_target() {
  const World world;
  const auto& refs = *world.built("SELECT x FROM t")->parseResult.references;
  CHECK(refs.anyUnresolved());
  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  const auto ignore = [](const auto&...) {};
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { refs.visitResolved(refs.handles, stop.get_token(), ignore); }));
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { refs.visitUnresolved(stop.get_token(), ignore); }));
}

void unlinking_during_a_visit_drops_the_remaining_targets() {
  const World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  auto& refs = *document->parseResult.references;
  unsigned visited = 0;
  refs.visitResolved(refs.handles, cursiv::kNoCancel,
                     [&](auto, auto, const cursiv::AstNode&, bool) {
                       ++visited;
                       world.mref->linker->unlink(*document);
                     });
  CHECK(visited == 1);
}

// A written column can refer to both table items at once.
void a_declaration_stands_for_its_group() {
  const World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  //                                          0123456789012345678

  // Caret on the first table item's name: the answer is the whole group,
  // whichever member the caret sat on.
  const cursiv::Declaration found = world.mref->references->findDeclarations(
      *document, 14, cursiv::kNoCancel);
  CHECK(found.targets.size() == 2);
  if (found.targets.size() != 2) return;

  // find-references from one member: the group's two declarations and the
  // one written site, in reading order.
  const std::vector<cursiv::ReferenceDescription> rows =
      world.mref->references->findReferences({found.targets.data(), 1},
                                             {.includeDeclaration = true},
                                             cursiv::kNoCancel);
  CHECK(rows.size() == 3);
  if (rows.size() != 3) return;
  CHECK(rows[0].sourceBegin == 7 && rows[0].multiReference);
  CHECK(rows[1].sourceBegin == 14 && rows[1].isLocal());
  CHECK(rows[2].sourceBegin == 17 && rows[2].isLocal());

  // ...and the editor is answered those same three sites, from that caret.
  (void)ct::expectFindReferences(*world.mref,
                                 {.text = "SELECT <|t|> FROM <|><|t|>, <|t|>",
                                  .includeDeclaration = true,
                                  .disposeAfterCheck = true});
}

// Without the declarations, only the written site remains -- the group adds
// rows to `includeDeclaration`, never to the plain question.
void the_group_does_not_leak_into_plain_references() {
  const World world;
  // The caret sits on a table item, and the answer is the written name alone.
  (void)ct::expectFindReferences(*world.mref,
                                 {.text = "SELECT <|t|> FROM <|>t, t",
                                  .includeDeclaration = false,
                                  .disposeAfterCheck = true});
}

// Two documents submitted together take the builder's real pool path
// (`DefaultDocumentBuilder`'s `parallelFor`), not the single-document case
// every other test here takes: each keeps its own group.
void two_documents_built_together_keep_their_own_group() {
  const World world;
  auto docA = world.shared.documentFactory->fromString(
      "SELECT t FROM t, t", "file:///a.mref", cursiv::kNoCancel);
  auto docB = world.shared.documentFactory->fromString(
      "SELECT u FROM u, u, u", "file:///b.mref", cursiv::kNoCancel);
  cursiv::Document* const a = docA.get();
  cursiv::Document* const b = docB.get();
  world.shared.documents->addDocument(std::move(docA));
  world.shared.documents->addDocument(std::move(docB));
  cursiv::Document* const set[] = {a, b};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);

  const cursiv::Declaration foundA =
      world.mref->references->findDeclarations(*a, 14, cursiv::kNoCancel);
  CHECK(foundA.targets.size() == 2);
  const cursiv::Declaration foundB =
      world.mref->references->findDeclarations(*b, 14, cursiv::kNoCancel);
  CHECK(foundB.targets.size() == 3);
}

// A site every target of a multi reference reaches is one row: the first
// target's, however many share it.
void a_shared_site_keeps_the_first_target_s_row() {
  const World world;
  std::string text = "SELECT t FROM t";
  for (int i = 0; i < 39; ++i) text += ", t";
  cursiv::Document* const document = world.built(std::move(text));
  const cursiv::Declaration found =
      world.mref->references->findDeclarations(*document, 7, cursiv::kNoCancel);
  CHECK(found.targets.size() == 40);
  if (found.targets.size() != 40) return;
  const std::vector<cursiv::ReferenceDescription> rows =
      world.mref->references->findReferences(found.targets, {},
                                             cursiv::kNoCancel);
  CHECK(rows.size() == 1);
  if (rows.size() != 1) return;
  CHECK(rows[0].sourceBegin == 7);
  CHECK(rows[0].targetSymbolId == found.targets.front()->cstNodeId);
}

// Every member of a wide group asks for its declarations: each site is one
// row, in reading order, and a declaration's row names its own member.
void a_wide_group_draws_each_declaration_once() {
  constexpr std::size_t kMembers = 200;
  const World world;
  std::string text = "SELECT t FROM t";
  for (std::size_t i = 1; i < kMembers; ++i) text += ", t";
  cursiv::Document* const document = world.built(std::move(text));
  const cursiv::Declaration found =
      world.mref->references->findDeclarations(*document, 7, cursiv::kNoCancel);
  CHECK(found.targets.size() == kMembers);
  if (found.targets.size() != kMembers) return;
  const CountingReferences references(*world.mref);
  const auto rows = references.findReferences(
      found.targets, {.includeDeclaration = true}, cursiv::kNoCancel);
  CHECK(references.nodes == 1 && references.sites == 1);
  CHECK(rows.size() == kMembers + 1);
  if (rows.size() != kMembers + 1) return;
  CHECK(rows[0].sourceBegin == 7 && rows[0].multiReference);
  CHECK(rows[0].targetSymbolId == found.targets.front()->cstNodeId);
  for (std::size_t i = 1; i < rows.size(); ++i) {
    CHECK(rows[i - 1].sourceBegin < rows[i].sourceBegin);
    CHECK(rows[i].targetSymbolId == found.targets[i - 1]->cstNodeId);
  }
}

// The FROM items of every document, or of the one `only` names, are exported:
// a multi reference elsewhere sees them.
struct ExportItems final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;
  std::string_view only;

  std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    std::vector<cursiv::AstNodeDescription> exported;
    const auto* model = document.parseResult.valueAs<fmulti::ast::Model>();
    if (model == nullptr || model->query == nullptr ||
        (!only.empty() && document.uri != only))
      return exported;
    for (auto* item : model->query->items) {
      cursiv::throwIfCancelled(token);
      addExportedSymbol(*item, exported, document);
    }
    return exported;
  }
};

// A group whose members sit at the same offset of identical documents: its
// declarations are drawn once, not once for each member.
void a_group_over_identical_documents_is_drawn_fast() {
  // Unoptimised code runs the same work many times slower.
#ifdef NDEBUG
  constexpr auto kLimit = std::chrono::milliseconds(100);
#else
  constexpr auto kLimit = std::chrono::seconds(2);
#endif
  constexpr std::size_t kMembers = 2000;
  World world;
  world.mref->scopeComputation = std::make_unique<ExportItems>(*world.mref);
  std::vector<cursiv::Document*> set;
  for (std::size_t i = 0; i < kMembers; ++i) {
    auto document = world.shared.documentFactory->fromString(
        "SELECT x FROM t", "file:///t" + std::to_string(i) + ".mref",
        cursiv::kNoCancel);
    set.push_back(document.get());
    world.shared.documents->addDocument(std::move(document));
  }
  auto consumer = world.shared.documentFactory->fromString(
      "SELECT t FROM u", "file:///consumer.mref", cursiv::kNoCancel);
  cursiv::Document* const reader = consumer.get();
  set.push_back(reader);
  world.shared.documents->addDocument(std::move(consumer));
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  const cursiv::Declaration found =
      world.mref->references->findDeclarations(*reader, 7, cursiv::kNoCancel);
  CHECK(found.targets.size() == kMembers);
  const auto start = std::chrono::steady_clock::now();
  const std::vector<cursiv::ReferenceDescription> rows =
      world.mref->references->findReferences(
          found.targets, {.includeDeclaration = true}, cursiv::kNoCancel);
  CHECK(std::chrono::steady_clock::now() - start < kLimit);
  CHECK(rows.size() == kMembers + 1);
}

// Asking for many targets at once answers what asking each alone gives, row
// for row, each site once: over groups that overlap, under a document filter,
// and when a language splits the groups.
void many_targets_answer_as_each_target_alone() {
  struct Split final : cursiv::DefaultReferences {
    using DefaultReferences::DefaultReferences;
    std::vector<const cursiv::AstNode*> getSelfNodes(
        const cursiv::AstNode& node,
        const std::optional<cursiv::ReferenceDescription>&,
        const cursiv::CancellationToken&) const override {
      return {&node};
    }
  };
  World world;
  auto exports = std::make_unique<ExportItems>(*world.mref);
  exports->only = "file:///e.mref";
  world.mref->scopeComputation = std::move(exports);
  // `a` and `b` see their own `t` and `e`'s: `e`'s items belong to `a`'s
  // group, which reaches past what `b` names.
  std::vector<cursiv::Document*> set;
  for (const auto& [uri, text] :
       {std::pair{"file:///a.mref", "SELECT t FROM t"},
        std::pair{"file:///b.mref", "SELECT t FROM t, t"},
        std::pair{"file:///e.mref", "SELECT x FROM t, t"}}) {
    auto document =
        world.shared.documentFactory->fromString(text, uri, cursiv::kNoCancel);
    set.push_back(document.get());
    world.shared.documents->addDocument(std::move(document));
  }
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  const cursiv::Document& b = *set[1];

  const cursiv::DefaultReferences plain(*world.mref);
  // Only another file names these declarations as members of a group.
  const auto* model = set[2]->parseResult.valueAs<fmulti::ast::Model>();
  const cursiv::AstNode* exported = model->query->items.front();
  const auto declarations = plain.findReferences(
      {&exported, 1}, {.includeDeclaration = true, .documentId = set[2]->id},
      cursiv::kNoCancel);
  CHECK(declarations.size() == 2);
  CHECK(plain
            .findReferences({&exported, 1}, {.documentId = set[2]->id},
                            cursiv::kNoCancel)
            .empty());
  const Split split(*world.mref);
  using Options = cursiv::FindReferencesOptions;
  const Options asks[] = {{.includeDeclaration = true},
                          {.includeDeclaration = true, .documentId = b.id},
                          {}};
  const auto site = [](const cursiv::ReferenceDescription& row) {
    return std::tuple{row.sourceDocumentId, row.sourceBegin, row.sourceEnd};
  };
  const cursiv::References* const kinds[] = {&plain, &split};
  for (const cursiv::References* const references : kinds)
    for (const cursiv::Document* const at : {set[0], set[1]})
      for (const Options& ask : asks) {
        const std::vector<const cursiv::AstNode*> targets =
            plain.findDeclarations(*at, 7, cursiv::kNoCancel).targets;
        CHECK(targets.size() == (at == set[0] ? 3U : 4U));
        std::vector<cursiv::ReferenceDescription> alone;
        for (const cursiv::AstNode* const target : targets) {
          const auto rows =
              references->findReferences({&target, 1}, ask, cursiv::kNoCancel);
          alone.insert(alone.end(), rows.begin(), rows.end());
        }
        std::ranges::stable_sort(alone, {}, site);
        const auto repeats = std::ranges::unique(alone, {}, site);
        alone.erase(repeats.begin(), repeats.end());
        CHECK(references->findReferences(targets, ask, cursiv::kNoCancel) ==
              alone);
      }
  const std::vector<cursiv::ReferenceDescription> fromB = plain.findReferences(
      plain.findDeclarations(b, 7, cursiv::kNoCancel).targets, asks[0],
      cursiv::kNoCancel);
  CHECK(fromB.size() == 7 && fromB.front().sourceDocumentId == set[0]->id);
}

void a_multi_reference_tracks_new_global_candidates(bool ignoreCase) {
  World world;
  world.mref->scopeComputation = std::make_unique<ExportItems>(*world.mref);
  if (ignoreCase)
    world.mref->scopeProvider =
        std::make_unique<ws::WorkspaceScopeProvider>(*world.mref);

  constexpr std::string_view kA = "file:///a.mref";
  constexpr std::string_view kB = "file:///b.mref";
  constexpr std::string_view kC = "file:///c.mref";
  constexpr std::string_view kZ = "file:///z.mref";
  const auto buildExport = [&](std::string_view uri, std::string_view name) {
    std::shared_ptr<cursiv::Document> document;
    world.shared.workspaceLock->write(
        [&](const cursiv::CancellationToken& token) {
          document = world.shared.documents->createDocument(
              uri, "SELECT " + std::string(name) + " FROM " + std::string(name),
              token);
          cursiv::Document* const changed[] = {document.get()};
          world.shared.documentBuilder->build(changed, token);
        });
    return document;
  };

  (void)buildExport(kB, "Shared");
  std::shared_ptr<cursiv::Document> consumer;
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        consumer = world.shared.documents->createDocument(
            kC,
            ignoreCase ? "SELECT sHaReD FROM Local"
                       : "SELECT Shared FROM Local",
            token);
        cursiv::Document* const changed[] = {consumer.get()};
        world.shared.documentBuilder->build(changed, token);
      });
  const auto* root = consumer->parseResult.value;
  const auto revision = consumer->buildRevision;
  const auto expectTargets =
      [&](std::initializer_list<std::string_view> expected) {
        CHECK(consumer->parseResult.value == root);
        CHECK(consumer->buildRevision == revision);
        CHECK(consumer->state.load() == cursiv::DocumentState::Validated);
        CHECK(!consumer->hasLinkingErrors());
        const auto* model = consumer->parseResult.valueAs<fmulti::ast::Model>();
        CHECK(model != nullptr && model->query != nullptr &&
              model->query->pick != nullptr);
        if (model == nullptr || model->query == nullptr ||
            model->query->pick == nullptr)
          return;
        const auto& reference = model->query->pick->name;
        std::vector<std::string_view> actual;
        for (std::size_t i = 0; i < reference.size(); ++i) {
          const auto* target = reference.get(i);
          CHECK(target != nullptr && target->getDocument() != nullptr);
          if (target != nullptr && target->getDocument() != nullptr)
            actual.push_back(target->getDocument()->uri);
        }
        CHECK(actual == std::vector<std::string_view>(expected));
      };
  expectTargets({kB});

  const auto a = buildExport(kA, ignoreCase ? "SHARED" : "Shared");
  expectTargets({kA, kB});
  (void)buildExport(kZ, ignoreCase ? "shared" : "Shared");
  expectTargets({kA, kB, kZ});

  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        const std::string_view deleted[] = {kA};
        world.shared.documentBuilder->update({}, deleted, token);
      });
  CHECK(!world.shared.documents->hasDocument(kA));
  expectTargets({kB, kZ});

  const auto recreated = buildExport(kA, ignoreCase ? "SHARED" : "Shared");
  CHECK(recreated->id == a->id);
  expectTargets({kA, kB, kZ});
}

// Throws on `Boom`; asked for `good`, first reads another document's multi
// reference, as a provider consulting another site may.
struct PeekingMultiProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  using DefaultScopeProvider::visitScopeEntries;
  const fmulti::ast::Pick* other = nullptr;

  [[nodiscard]] bool visitScopeEntries(
      const cursiv::ReferenceInfo& context, std::string_view name,
      cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
      const override {
    if (name == "Boom") throw std::runtime_error("provider exploded");
    if (name == "good" && other != nullptr) (void)other->name.size();
    return cursiv::DefaultScopeProvider::visitScopeEntries(context, name,
                                                           visitor);
  }
};

// The exception stays on the multi reference whose provider threw, whichever
// document links first: the site that read it still resolves, and only the
// failed one is reported.
void a_throwing_provider_stays_on_its_multi_reference(bool failedFirst) {
  World world;
  // Inline, so the documents link in the order they are given.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  auto provider = std::make_unique<PeekingMultiProvider>(*world.mref);
  PeekingMultiProvider* const peeking = provider.get();
  world.mref->scopeProvider = std::move(provider);
  const auto add = [&](std::string text, std::string uri) {
    auto document = world.shared.documentFactory->fromString(
        std::move(text), std::move(uri), cursiv::kNoCancel);
    cursiv::Document* const raw = document.get();
    world.shared.documents->addDocument(std::move(document));
    return raw;
  };
  cursiv::Document* const good =
      add("SELECT good FROM good", "file:///good.mref");
  cursiv::Document* const bad =
      add("SELECT Boom FROM good", "file:///bad.mref");
  const auto pick = [](const cursiv::Document& document) -> fmulti::ast::Pick& {
    return *document.parseResult.valueAs<fmulti::ast::Model>()->query->pick;
  };
  peeking->other = &pick(*bad);

  std::vector<cursiv::Document*> order{good, bad};
  if (failedFirst) std::ranges::reverse(order);
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        world.shared.documentBuilder->build(order, token);
      });

  CHECK(good->state.load() == cursiv::DocumentState::Validated);
  CHECK(pick(*good).name.resolve() == cursiv::RefState::Resolved);
  CHECK(pick(*good).name.size() == 1);
  CHECK(good->diagnostics.empty());
  CHECK(pick(*bad).name.resolve() == cursiv::RefState::ErrorThrown);
  CHECK(bad->diagnostics.size() == 1);
}

// Exports both nodes of the pair: a child is no top-level symbol until a
// language widens its exports, as this one does.
struct ExportPair final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;

  std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken&) const override {
    std::vector<cursiv::AstNodeDescription> exported;
    auto* const model = document.parseResult.valueAs<tsr::Model>();
    if (model == nullptr || model->pair == nullptr) return exported;
    addExportedSymbol(*model->pair, exported, document);
    if (model->pair->child != nullptr)
      addExportedSymbol(*model->pair->child, exported, document);
    return exported;
  }
};

void an_unresolved_reference_names_every_type_it_accepts() {
  support::World<> world;
  (void)support::add_language<cursiv::CoreServices>(
      world.shared, {"sharedrecord", {".srm"}, {}},
      tsr::generated::SharedRecord::createParser(),
      tsr::generated::SharedRecord::createAstReflection());

  const cursiv::Document* const document =
      world.built("file:///absent.srm", "same;absent");
  CHECK(document->diagnostics.size() == 1);
  if (document->diagnostics.empty()) return;
  CHECK(document->diagnostics.front().message ==
        "Could not resolve reference to Outer or Inner named 'absent'.");
}

// `same;same`: an `Outer` and its `Inner` share one CST record and symbol,
// and are still two nodes. Find-references lists their one declaration site
// and their one reference once each.
void two_nodes_on_one_record_are_two_targets() {
  support::World<> world;
  const cursiv::CoreServices* const srm =
      &support::add_language<cursiv::CoreServices>(
          world.shared, {"sharedrecord", {".srm"}, {}},
          tsr::generated::SharedRecord::createParser(),
          tsr::generated::SharedRecord::createAstReflection(),
          [](cursiv::CoreServices& language) {
            language.scopeComputation = std::make_unique<ExportPair>(language);
          });

  const cursiv::Document* const raw =
      world.built("file:///same.srm", "same;same");
  //                                   012345678

  const auto* const model = raw->parseResult.valueAs<tsr::Model>();
  CHECK(model != nullptr && model->pair != nullptr &&
        model->pair->child != nullptr && model->use != nullptr);
  if (model == nullptr || model->pair == nullptr ||
      model->pair->child == nullptr || model->use == nullptr)
    return;
  const tsr::Outer* const outer = model->pair;
  const tsr::Inner* const inner = outer->child;
  CHECK(outer->cstNodeId == inner->cstNodeId);
  CHECK(raw->diagnostics.empty());

  const auto& target = model->use->target;
  CHECK(target.size() == 2);
  CHECK(target.get<tsr::Outer>(0) == outer);
  CHECK(target.get<tsr::Inner>(1) == inner);

  const cursiv::AstNode* const declared[] = {outer, inner};
  for (const cursiv::AstNode* const node : declared) {
    const std::vector<cursiv::ReferenceDescription> rows =
        srm->references->findReferences(
            {&node, 1}, {.includeDeclaration = true}, cursiv::kNoCancel);
    CHECK(rows.size() == 2);
    if (rows.size() != 2) continue;
    CHECK(rows[0].sourceBegin == 0 && rows[0].sourceEnd == 4);
    CHECK(rows[1].sourceBegin == 5 && rows[1].sourceEnd == 9);
  }
}

// A caret before any node reads its reference from the root: the rule the
// grammar opens there still owns the member.
void a_reference_before_any_node_reads_from_the_root() {
  support::World<> world;
  const cursiv::CoreServices* const srm =
      &support::add_language<cursiv::CoreServices>(
          world.shared, {"sharedrecord", {".srm"}, {}},
          tsr::generated::SharedRecord::createParser(),
          tsr::generated::SharedRecord::createAstReflection());
  const cursiv::Document* const document =
      world.built("file:///root.srm", "same;same");
  cursiv::NextFeature next;
  next.property = srm->astReflection->referenceProperty(
      &cursiv::kAstTypeTag<tsr::Use>, "target");
  next.entered = true;
  cursiv::AstNodePtr entered;
  const std::optional<cursiv::ReferenceInfo> info =
      cursiv::detail::reference_at_caret(*srm->astReflection, *document,
                                         nullptr, next, entered);
  CHECK(info.has_value() && info->container == entered.get() &&
        entered != nullptr && entered->parent == document->parseResult.value);
}

// ...and a reference to one of them is no reference to the other: `b`'s
// `same` names `a`'s `Outer`, not the `Inner` on its record.
void a_reference_to_one_node_of_a_record_is_not_the_others() {
  support::World<> world;
  const cursiv::CoreServices* const srm =
      &support::add_language<cursiv::CoreServices>(
          world.shared, {"sharedrecord", {".srm"}, {}},
          tsr::generated::SharedRecord::createParser(),
          tsr::generated::SharedRecord::createAstReflection(),
          [](cursiv::CoreServices& language) {
            language.scopeComputation = std::make_unique<ExportPair>(language);
          });
  const cursiv::Document* const a = world.built("file:///a.srm", "inner;inner");
  const cursiv::Document* const b = world.built("file:///b.srm", "other;same");
  const auto* const model = a->parseResult.valueAs<tsr::Model>();
  CHECK(model != nullptr && model->pair != nullptr &&
        model->pair->child != nullptr);
  if (model == nullptr || model->pair == nullptr ||
      model->pair->child == nullptr)
    return;
  const auto only = [](const std::vector<cursiv::ReferenceDescription>& rows,
                       const cursiv::Document& source) {
    return rows.size() == 1 && rows[0].sourceDocumentId == source.id &&
           rows[0].sourceBegin == 6;
  };
  const cursiv::AstNode* const inner[] = {model->pair->child};
  const cursiv::AstNode* const outer[] = {model->pair};
  CHECK(
      only(srm->references->findReferences(inner, {}, cursiv::kNoCancel), *a));
  CHECK(
      only(srm->references->findReferences(outer, {}, cursiv::kNoCancel), *b));
  CHECK(srm->references
            ->findReferences(outer, {.documentId = a->id}, cursiv::kNoCancel)
            .empty());
  CHECK(only(srm->references->findReferences(outer, {.documentId = b->id},
                                             cursiv::kNoCancel),
             *b));
}

// A window's visit is the whole table's, kept to the names that touch it, in
// the same order: from every offset, over resolved, failed, multi, qualified
// and repaired names. A caret is a window of no width.
void a_window_visits_what_touches_it(const cursiv::Document& document) {
  using Seen = std::vector<
      std::tuple<bool, cursiv::TextOffset, cursiv::TextOffset, const void*>>;
  const cursiv::DocumentReferences& table = *document.parseResult.references;
  const cursiv::Cst& cst = document.parseResult.cst();
  const auto size = static_cast<cursiv::TextOffset>(cst.text().size());
  std::size_t wrong = 0;
  std::size_t held = 0;
  for (const cursiv::TextOffset width : {0U, 4U, size})
    for (cursiv::TextOffset from = 0; from <= size; ++from) {
      const cursiv::TextOffset to = std::min(from + width, size);
      Seen whole;
      Seen in;
      const auto touches = [from, to](cursiv::TextOffset begin,
                                      cursiv::TextOffset end) {
        return begin <= to && end >= from;
      };
      table.visitResolved(table.handles, cursiv::kNoCancel,
                          [&](cursiv::TextOffset begin, cursiv::TextOffset end,
                              const cursiv::AstNode& target, bool) {
                            if (touches(begin, end))
                              whole.emplace_back(true, begin, end, &target);
                          });
      // A failure whose name is gone is drawn at 0..0 and touches no window.
      table.visitUnresolved(
          cursiv::kNoCancel,
          [&](cursiv::LinkingErrorKind, cursiv::TextOffset begin,
              cursiv::TextOffset end, const cursiv::ReferenceInfo& site) {
            if (end != 0 && touches(begin, end))
              whole.emplace_back(false, begin, end, site.container);
          });
      table.visitIn(
          from, to, cursiv::kNoCancel,
          [&](cursiv::TextOffset begin, cursiv::TextOffset end,
              const cursiv::AstNode& target,
              bool) { in.emplace_back(true, begin, end, &target); },
          [&](cursiv::LinkingErrorKind, cursiv::TextOffset begin,
              cursiv::TextOffset end, const cursiv::ReferenceInfo& site) {
            in.emplace_back(false, begin, end, site.container);
          });
      if (in != whole) ++wrong;
      if (!whole.empty()) ++held;
    }
  CHECK(wrong == 0);
  CHECK(held != 0);
}

void every_window_visits_what_touches_it() {
  const World world;
  // Two ranks on one name, as two members read from one word would be: both
  // are visited, in rank order.
  cursiv::Document* const twice = world.built("SELECT t FROM t, t");
  auto& handles = twice->parseResult.references->handles;
  handles.push_back(handles.front());
  a_window_visits_what_touches_it(*twice);

  // The index was built before the parser mapped the name back to its source.
  constexpr std::string_view source = "SELECT expanded FROM t, t";
  auto translation = std::make_unique<cursiv::SourceTranslation>(source);
  translation->replace(7, 15, "t");
  translation->finish();
  CHECK(translation->text() == twice->parseResult.cst().text());
  twice->parseResult.bindTranslation(source, std::move(translation));
  a_window_visits_what_touches_it(*twice);
  // The name is reported where the document spells it.
  std::vector<std::pair<cursiv::TextOffset, cursiv::TextOffset>> names;
  const auto note = [&](cursiv::TextOffset begin, cursiv::TextOffset end) {
    names.emplace_back(begin, end);
  };
  const cursiv::DocumentReferences& table = *twice->parseResult.references;
  table.visitResolved(table.handles, cursiv::kNoCancel,
                      [&](cursiv::TextOffset begin, cursiv::TextOffset end,
                          const cursiv::AstNode&, bool) { note(begin, end); });
  table.visitUnresolved(
      cursiv::kNoCancel,
      [&](cursiv::LinkingErrorKind, cursiv::TextOffset begin,
          cursiv::TextOffset end,
          const cursiv::ReferenceInfo&) { note(begin, end); });
  CHECK(!names.empty() && std::ranges::all_of(names, [](const auto& name) {
    return name == std::pair<cursiv::TextOffset, cursiv::TextOffset>{7, 15};
  }));
  a_window_visits_what_touches_it(
      *support::built(world.shared, "file:///x.mref", "SELECT x FROM t, u"));

  for (const char* const text :
       {"package p { datatype T entity B { } }\n"
        "entity E extends p . B { f : p . T g : Missing h : T }",
        "entity E { f : T g : } datatype T entity F extends { h : T }"}) {
    const linker::World workspace;
    const auto document = workspace.scoped(text);
    workspace.ws->linker->link(*document, cursiv::kNoCancel);
    a_window_visits_what_touches_it(*document);
  }

  support::World<> shared;
  (void)support::add_language<cursiv::CoreServices>(
      shared.shared, {"sharedrecord", {".srm"}, {}},
      tsr::generated::SharedRecord::createParser(),
      tsr::generated::SharedRecord::createAstReflection(),
      [](cursiv::CoreServices& language) {
        language.scopeComputation = std::make_unique<ExportPair>(language);
      });
  a_window_visits_what_touches_it(
      *shared.built("file:///same.srm", "same;same"));
  a_window_visits_what_touches_it(
      *shared.built("file:///absent.srm", "same;absent"));
}

}  // namespace

void run() {
  cancelled_visits_stop_even_without_a_target();
  unlinking_during_a_visit_drops_the_remaining_targets();
  an_unresolved_reference_names_every_type_it_accepts();
  reading_a_multi_reference_before_scopes_keeps_it_pending();
  a_single_child_accepts_no_index();
  navigation_uses_the_documents_language_id();
  a_group_is_its_own_sites_targets();
  a_failed_name_inside_a_resolved_one_keeps_the_caret();
  navigation_resolves_a_reference_at_computed_scopes();
  a_declaration_stands_for_its_group();
  the_group_does_not_leak_into_plain_references();
  two_documents_built_together_keep_their_own_group();
  a_shared_site_keeps_the_first_target_s_row();
  a_wide_group_draws_each_declaration_once();
  a_group_over_identical_documents_is_drawn_fast();
  many_targets_answer_as_each_target_alone();
  a_multi_reference_tracks_new_global_candidates(false);
  a_multi_reference_tracks_new_global_candidates(true);
  a_throwing_provider_stays_on_its_multi_reference(false);
  a_throwing_provider_stays_on_its_multi_reference(true);
  two_nodes_on_one_record_are_two_targets();
  a_reference_to_one_node_of_a_record_is_not_the_others();
  a_reference_before_any_node_reads_from_the_root();
  every_window_visits_what_touches_it();
}

}  // namespace references

// The two symbol tables one document derives from its own tree: what it
// shows the world, and what is visible from inside it.
namespace scope_computation {

namespace {

struct World : support::CoreWorkspace {
  // Stored, because a description names its document by id and the store
  // gives the id: an unmanaged document describes nothing resolvable.
  std::shared_ptr<cursiv::Document> parse(std::string text) const {
    auto document = shared.documentFactory->fromString(
        std::move(text), "file:///w/a.ws", cursiv::kNoCancel);
    shared.documents->addDocument(document);
    return document;
  }
};

bool has(const std::vector<cursiv::AstNodeDescription>& all,
         std::string_view name) {
  for (const cursiv::AstNodeDescription& d : all)
    if (d.name == name) return true;
  return false;
}

// A document exports its types, not the features nested inside them.
void exported_symbols_are_the_top_level_ones() {
  const World world;
  const auto document =
      world.parse("datatype String\nentity Person { age : String }\n");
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
    CHECK(d.valid());
  }
}

// Inside, every named node is visible from its own container.
void local_symbols_are_bound_to_their_container() {
  const World world;
  const auto document = world.parse(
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
  CHECK(symbols.forContainer(document.get()).empty());
}

// A document with nothing named derives nothing, and does not fail.
void an_empty_document_derives_nothing() {
  const World world;
  const auto document = world.parse("");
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
  const auto document = world.parse(std::move(text));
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
  const auto document =
      world.parse("datatype String\nentity Person { age : String }\n");
  cursiv::CancellationTokenSource source;
  source.request_stop();

  bool threw = false;
  try {
    (void)world.ws->scopeComputation->collectLocalSymbols(*document,
                                                          source.get_token());
  } catch (const cursiv::OperationCancelled&) {
    threw = true;
  }
  CHECK(threw);
}

}  // namespace

void run() {
  exported_symbols_are_the_top_level_ones();
  local_symbols_are_bound_to_their_container();
  an_empty_document_derives_nothing();
  a_split_collection_keeps_node_order();
  a_cancelled_walk_stops();
}

}  // namespace scope_computation

// What one reference site can see. The site and the name looked up in it
// are separate: a completion asks the same site for many prefixes.
namespace scope_provider {

namespace {

struct World : support::CoreWorkspace {
  // A document taken to `ComputedScopes`, which is what a scope provider needs.
  std::shared_ptr<cursiv::Document> scoped(std::string text) const {
    auto document = shared.documentFactory->fromString(
        std::move(text), "file:///w/a.ws", cursiv::kNoCancel);
    shared.documents->addDocument(document);
    document->localSymbols =
        ws->scopeComputation->collectLocalSymbols(*document, cursiv::kNoCancel);
    document->state = cursiv::DocumentState::ComputedScopes;
    return document;
  }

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

cursiv::ReferenceInfo site(const cursiv::Document& document,
                           std::size_t which = 0) {
  return ws::generated::Workspace::kAst.meta->referenceInfo(
      document.parseResult.references->handles[which]);
}

void a_site_describes_itself_without_a_name() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity Person { age : String }\n");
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
      world.scoped("datatype String\nentity Person { age : String }\n");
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
      world.scoped("datatype String\nentity Person { age : String }\n");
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
      world.scoped("datatype String\nentity Person { age : String }\n");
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
  const auto document = world.scoped(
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
      world.scoped("datatype String\nentity E { String : String }\n");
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
      world.scoped("datatype String\nentity E { String : String }\n");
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
      world.scoped("datatype String\nentity Person { age : String }\n");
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
      world.scoped("datatype String\nentity Person { age : StrinG }\n");
  const cursiv::ReferenceInfo context = site(*document);
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "StrinG") == nullptr);
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "String") != nullptr);
}

void an_insensitive_provider_matches_across_case() {
  const World world;
  const auto document =
      world.scoped("datatype String\nentity Person { age : StrinG }\n");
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
  const auto document = world.scoped(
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
  const auto document = world.scoped(
      "datatype string\ndatatype String\nentity E { f : String }\n");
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
  const auto document = world.scoped(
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
  const auto local = world.scoped("datatype T entity E { f : T }");
  const auto hidden = world.shared.documents->createDocument(
      "file:///a.ws", "datatype T", cursiv::kNoCancel);
  const auto shown = world.shared.documents->createDocument(
      "file:///b.ws", "datatype T", cursiv::kNoCancel);
  world.shared.indexManager->updateContent(*hidden, cursiv::kNoCancel);
  world.shared.indexManager->updateContent(*shown, cursiv::kNoCancel);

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
  const auto local = world.scoped("datatype T entity E { f : T }");
  const auto global = world.shared.documents->createDocument(
      "file:///b.ws", "datatype Target", cursiv::kNoCancel);
  world.shared.indexManager->updateContent(*global, cursiv::kNoCancel);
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

  const auto use = world.shared.documents->createDocument(
      "file:///use.ws", "entity Other { f : T }", cursiv::kNoCancel);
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
  const auto document = world.scoped(
      "datatype String\ndatatype Number\nentity Person { age : String }\n");
  world.shared.indexManager->updateContent(*document, cursiv::kNoCancel);

  cursiv::ReferenceInfo context = site(*document);
  context.referenceText = "String";
  const std::vector<std::string> names = world.visible(context);
  // Once from the local walk, once from the global index: a spelled site
  // must not shrink the global arm to its own text.
  CHECK(std::ranges::count(names, std::string("Number")) == 2);
  CHECK(std::ranges::count(names, std::string("String")) == 2);
}

}  // namespace

void run() {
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
}

}  // namespace scope_provider

int main() {
  cursiv::test::countExpectations();
  linker::run();
  name_provider::run();
  references::run();
  scope_computation::run();
  scope_provider::run();
  return cursiv::test::report("references");
}
