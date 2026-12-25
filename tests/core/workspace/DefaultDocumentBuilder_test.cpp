// The build's states: four phases, each spread over the pool and reported once
// drained, and what a change takes back down first.

#include "cursiv/workspace/DefaultDocumentBuilder.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/AstAssertions.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/references/DefaultLinker.hpp"
#include "cursiv/references/DefaultNameProvider.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/references/Linker.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/DocumentCache.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/DefaultIndexManager.hpp"
#include "cursiv/workspace/DefaultReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/LocalSymbols.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "support/Builds.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/core/references/WorkspaceScopeProvider.hpp"
#if !defined(NDEBUG) && !defined(__wasi__) && !defined(_WIN32)
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#endif

namespace ct = cursiv::test;

namespace {

using support::add_slow_check;
using support::install;
using support::Meeting;
using support::reaches;
using support::referenced_type;
using support::RefusingFiles;
using support::stopped_token;
using support::target_document;

// The states documents reach while it lives, in the order the workers carry
// them there: hence the lock.
class PhaseLog final {
 public:
  using Step = std::pair<cursiv::DocumentId, cursiv::DocumentState>;
  std::vector<Step> steps;

  explicit PhaseLog(cursiv::DocumentBuilder& builder)
      : _listening(builder,
                   {.documentPhase = [this](auto& document, auto reached) {
                     const std::scoped_lock lock(_mutex);
                     steps.emplace_back(document.id, reached);
                   }}) {}

  [[nodiscard]] std::vector<cursiv::DocumentState> of(
      cursiv::DocumentId id) const {
    std::vector<cursiv::DocumentState> states;
    for (const auto& [document, reached] : steps)
      if (document == id) states.push_back(reached);
    return states;
  }
  [[nodiscard]] std::ptrdiff_t count(cursiv::DocumentId id,
                                     cursiv::DocumentState reached) const {
    return std::ranges::count(steps, Step(id, reached));
  }

 private:
  std::mutex _mutex;
  support::Listening _listening;
};

// What a listener throws here, and nothing else does.
struct ListenerFailure final : std::exception {};

using World = support::CoreWorkspace;

void a_default_workspace_build_uses_its_workers() {
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  auto& builder = *world.shared.documentBuilder;
  cursiv::Document* documents[] = {world.add("file:///a.ws", "datatype A\n"),
                                   world.add("file:///b.ws", "datatype B\n")};
  for (auto* document : documents)
    builder.resetToState(*document, cursiv::DocumentState::Changed);
  Meeting meeting;
  const support::Listening listening(
      builder, {.documentPhase = [&](auto&, auto reached) {
        if (reached == cursiv::DocumentState::Parsed) meeting.join();
      }});
  builder.build(documents, cursiv::kNoCancel);
  CHECK(meeting.calls == 2);
  CHECK(meeting.overlapped);
  for (const auto* document : documents)
    CHECK(document->state.load() == cursiv::DocumentState::Validated);
}

void exported_symbols_are_collected_in_parallel() {
  struct Together final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    mutable Meeting meeting;
    std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      meeting.join();
      return DefaultScopeComputation::collectExportedSymbols(document, token);
    }
  };
  const Together* observed = nullptr;
  World world([&](cursiv::CoreServices& language) {
    observed = &install<Together>(language.scopeComputation, language);
  });
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  world.built({{"file:///b.ws", "datatype B"}, {"file:///a.ws", "datatype A"}});
  CHECK(observed->meeting.calls == 2);
  CHECK(observed->meeting.overlapped);
}

void exports_keep_uri_order(bool interrupt) {
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  auto& builder = *world.shared.documentBuilder;
  cursiv::Document* second = world.add("file:///second.ws", "datatype Same");
  cursiv::Document* first = world.add("file:///first.ws", "datatype Same");
  cursiv::Document* use =
      world.add("file:///use.ws", "entity Uses { f : Same }");
  cursiv::Document* documents[] = {second, first, use};
  cursiv::CancellationTokenSource cancellation;
  PhaseLog log(builder);
  const support::Listening listening(
      builder, {.documentPhase = [&](auto& document, auto state) {
        if (interrupt && &document == first &&
            state == cursiv::DocumentState::IndexedContent)
          cancellation.request_stop();
      }});
  const bool cancelled = support::throws<cursiv::OperationCancelled>(
      [&] { builder.build(documents, cancellation.get_token()); });
  CHECK(cancelled == interrupt);
  if (cancelled) builder.build(documents, cursiv::kNoCancel);
  for (const auto* document : documents)
    CHECK(log.count(document->id, cursiv::DocumentState::IndexedContent) == 1);
  const auto* winner = world.shared.indexManager->findByName({"Same", true});
  CHECK(winner != nullptr && winner->documentId == first->id);
  CHECK(!use->hasLinkingErrors());
  CHECK(use->diagnostics.empty());
  CHECK(target_document(*use) == first);
}

// A use left at `ComputedScopes` reads its name, which no index row then
// protects. A later build of a document that exports the name ahead of the
// first one gives the name its new target.
void a_build_drops_a_resolution_no_index_protects() {
  const World world;
  const auto* second = world.built("file:///second.ws", "datatype Same");
  auto* use = world.built("file:///use.ws", "entity Uses { f : Same }");
  world.shared.documentBuilder->resetToState(
      *use, cursiv::DocumentState::ComputedScopes);
  CHECK(target_document(*use) == second);
  const auto* first = world.built("file:///first.ws", "datatype Same");
  CHECK(target_document(*use) == first);
}

struct Affected final : cursiv::DefaultIndexManager {
  using DefaultIndexManager::DefaultIndexManager;
  mutable unsigned calls = 0;
  cursiv::DocumentId forced = cursiv::kNoDocument;
  std::unordered_set<cursiv::DocumentId> affectedDocuments(
      const std::unordered_set<cursiv::DocumentId>& changed) const override {
    ++calls;
    auto result = DefaultIndexManager::affectedDocuments(changed);
    if (forced != cursiv::kNoDocument) result.insert(forced);
    return result;
  }
};

void an_update_honors_an_overridden_affected_check() {
  World world;
  auto& index = install<Affected>(world.shared.indexManager, world.shared);
  const auto* target = world.built("file:///target.ws", "datatype Type");
  const auto* dependent =
      world.built("file:///dependent.ws", "entity E { f : Type }");
  const auto* unrelated = world.built("file:///unrelated.ws", "datatype Other");
  index.forced = unrelated->id;
  index.calls = 0;
  PhaseLog log(*world.shared.documentBuilder);
  const std::string_view changed[] = {target->uri};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(index.calls >= 1);
  CHECK(log.count(unrelated->id, cursiv::DocumentState::Linked) == 1);
  CHECK(!dependent->hasLinkingErrors());
  const auto affected = index.affectedDocuments({dependent->id, target->id});
  CHECK(affected.contains(dependent->id));
  CHECK(affected.contains(unrelated->id));
}

// The index can replace the default retries without losing dependants.
void an_update_honors_an_overridden_relink_check() {
  struct Relinking final : cursiv::DefaultIndexManager {
    using DefaultIndexManager::DefaultIndexManager;
    cursiv::DocumentId forced = cursiv::kNoDocument;
    void collectUnresolved(
        const std::unordered_set<cursiv::DocumentId>& changed,
        std::unordered_set<cursiv::DocumentId>& retries) const override {
      if (!changed.empty()) retries = {forced};
    }
  };
  World world;
  auto& index = install<Relinking>(world.shared.indexManager, world.shared);
  const auto* target = world.built("file:///target.ws", "datatype Type");
  const auto* broken =
      world.built("file:///broken.ws", "entity B { f : Missing }");
  const auto* forced = world.built("file:///forced.ws", "datatype Other");
  const auto* dependent =
      world.built("file:///dependent.ws", "entity E { f : Type }");
  CHECK(broken->hasLinkingErrors());
  index.forced = forced->id;

  PhaseLog log(*world.shared.documentBuilder);
  const std::string_view changed[] = {target->uri};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(log.count(dependent->id, cursiv::DocumentState::Linked) == 1);
  CHECK(log.count(forced->id, cursiv::DocumentState::Linked) == 1);
  CHECK(log.count(broken->id, cursiv::DocumentState::Linked) == 0);
}

// Names a scope computation copies live as long as the parse, so a document
// relinked on the same parse keeps the scopes it has: computing them again
// would grow its memory with each edit of what it depends on.
void a_relinked_document_keeps_its_scopes() {
  World world;
  auto& index = install<Affected>(world.shared.indexManager, world.shared);
  const auto* target = world.built("file:///target.ws", "datatype Type");
  const auto* dependent =
      world.built("file:///dependent.ws", "entity D { f : Type }");
  const auto* broken =
      world.built("file:///broken.ws", "entity B { f : Missing }");
  const auto* forced = world.built("file:///forced.ws", "datatype Other");
  CHECK(!dependent->hasLinkingErrors());
  CHECK(broken->hasLinkingErrors());
  index.forced = forced->id;

  PhaseLog log(*world.shared.documentBuilder);
  const std::string_view changed[] = {target->uri};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);

  for (const cursiv::Document* const kept : {dependent, broken, forced}) {
    CHECK(!kept->localSymbols.empty());
    CHECK(log.count(kept->id, cursiv::DocumentState::ComputedScopes) == 0);
    CHECK(log.count(kept->id, cursiv::DocumentState::Linked) == 1);
  }
  CHECK(log.count(target->id, cursiv::DocumentState::ComputedScopes) == 1);
  CHECK(!dependent->hasLinkingErrors());
  CHECK(broken->hasLinkingErrors());
}

// What a document keeps is its own: written from its parts, in one piece.
void a_document_keeps_text_from_its_parts() {
  const World world;
  const cursiv::Document* const document =
      world.add("file:///kept.ws", "datatype T\n");
  const std::string outer = "pkg";
  const std::string_view kept =
      document->keepText(outer, ".", std::string_view("Type"));
  CHECK(kept == "pkg.Type");
  CHECK(kept.data() != outer.data());
  const std::string_view empty = document->keepText(std::string_view{});
  CHECK(empty.empty() && empty.data() != nullptr);
}

using support::CountingParser;

void factory_then_build_parses_once() {
  CountingParser* counter = nullptr;
  const World world([&](cursiv::CoreServices& language) {
    counter =
        &install<CountingParser>(language.parser, std::move(language.parser));
  });
  cursiv::Document* const document = world.add("file:///a.ws", "datatype A\n");
  CHECK(counter->calls.load() == 1);
  CHECK(document->state.load() == cursiv::DocumentState::Parsed);
  const cursiv::AstNode* const root = document->parseResult.value;
  cursiv::Document* const set[] = {document};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  CHECK(counter->calls.load() == 1);
  CHECK(document->parseResult.value == root);
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
}

// A legal provider can follow a candidate's own reference, as an inherited
// or qualified scope does. Every document's scopes must be ready before the
// first link.
struct FollowingScope final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  std::latch* entered = nullptr;
  std::latch* release = nullptr;
  const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    if (name == "C" && entered != nullptr) {
      entered->count_down();
      release->wait();
    }
    if (name == "B" && entered != nullptr) entered->wait();
    const auto* found = DefaultScopeProvider::getScopeEntry(context, name);
    if (found == nullptr) return nullptr;
    const auto* entity = cursiv::ast_cast<ws::ast::Entity>(found->node);
    if (entity != nullptr && !entity->superType.refText.empty() &&
        entity->superType.get() == nullptr)
      return nullptr;
    return found;
  }
};

void concurrent_linking_waits_for_a_candidates_own_reference() {
  std::latch entered(1), release(1);
  World world([&](cursiv::CoreServices& language) {
    auto& scope = install<FollowingScope>(language.scopeProvider, language);
    scope.entered = &entered;
    scope.release = &release;
  });
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  auto* a = world.add("file:///a.ws", "entity A extends B { }");
  auto* b = world.add("file:///b.ws", "entity B extends C { } entity C { }");
  auto* aa = ct::findNode<ws::ast::Entity>(*a);
  auto* bb = ct::findNode<ws::ast::Entity>(*b);
  cursiv::Document* documents[] = {a, b};
  auto build = std::async(std::launch::async, [&] {
    world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  });
  entered.wait();
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  const std::atomic_ref<cursiv::RefState> state(
      cursiv::detail::RefAccess::of(bb->superType).state);
  while (state.load() != cursiv::detail::kRefObserved &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  CHECK(state.load() == cursiv::detail::kRefObserved);
  release.count_down();
  build.get();
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(b->state.load() == cursiv::DocumentState::Validated);
  CHECK(a->diagnostics.empty() && b->diagnostics.empty());
  CHECK(aa->superType.get() == bb && bb->superType.get() != nullptr);
}

void references_to_a_later_document_can_resolve_lazily() {
  World world([](cursiv::CoreServices& language) {
    language.scopeProvider = std::make_unique<FollowingScope>(language);
  });
  // No race is needed: the first document depends on the second, which has
  // not reached its own link() call when the first one follows B's reference.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  auto* a = world.add("file:///a.ws", "entity A extends B { }");
  auto* b = world.add("file:///b.ws", "entity B extends C { } entity C { }");
  cursiv::Document* documents[] = {a, b};
  const auto check = [&] {
    CHECK(a->state.load() == cursiv::DocumentState::Validated);
    CHECK(b->state.load() == cursiv::DocumentState::Validated);
    CHECK(a->diagnostics.empty() && b->diagnostics.empty());
    const auto* aa = ct::findNode<ws::ast::Entity>(*a);
    const auto* bb = ct::findNode<ws::ast::Entity>(*b);
    CHECK(aa->superType.get() == bb);
    CHECK(bb->superType.get() != nullptr);
  };
  auto& builder = *world.shared.documentBuilder;
  const ws::ast::Entity* parent = nullptr;
  {
    const support::Listening reader(
        builder, {.documentPhase = [&](auto& document, auto state) {
          if (&document == a && state == cursiv::DocumentState::ComputedScopes)
            parent = ct::findNode<ws::ast::Entity>(document)->superType.get();
        }});
    builder.build(documents, cursiv::kNoCancel);
  }
  CHECK(parent != nullptr);
  check();
  for (auto* d : documents)
    builder.resetToState(*d, cursiv::DocumentState::ComputedScopes);
  builder.build(documents, cursiv::kNoCancel);
  check();

  // A keeps its scopes while B has to compute them again.
  builder.resetToState(*a, cursiv::DocumentState::ComputedScopes);
  builder.resetToState(*b, cursiv::DocumentState::IndexedContent);
  const auto* entity = ct::findNode<ws::ast::Entity>(*a);
  CHECK(entity->superType.resolve() == cursiv::RefState::Unresolved);
  CHECK(!a->hasLinkingErrors());
  builder.build(documents, cursiv::kNoCancel);
  check();
}

// Follows each entity's parent and reads the parent's own reference while the
// pool scopes the parent's document: a read made before that document's
// scopes, which must not be kept.
struct HuntingScopes final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;
  [[nodiscard]] cursiv::LocalSymbols collectLocalSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    for (const auto* element :
         document.parseResult.valueAs<ws::ast::Workspace>()->elements)
      if (const auto* entity = cursiv::ast_cast<ws::ast::Entity>(element))
        if (const auto* found = services.shared().indexManager->findByName(
                {entity->superType.refText, true}))
          if (const auto* parent =
                  cursiv::ast_cast<ws::ast::Entity>(found->node))
            for (int k = 0; k < 8; ++k) {
              (void)parent->superType.resolve();
              std::this_thread::yield();
            }
    return DefaultScopeComputation::collectLocalSymbols(document, token);
  }
};

// Each of those early reads is a warning.
struct Unheard final : cursiv::ObservabilitySink {
  void publish(const cursiv::Observation& /*said*/) noexcept override {}
};

void a_reference_read_while_scoping_is_read_again() {
  constexpr int kChain = 8;
#ifdef __wasi__
  constexpr int kRounds = 10;  // a wasm thread is a worker started per pool
#else
  constexpr int kRounds = 200;
#endif
  for (int round = 0; round < kRounds; ++round) {
    World world([](cursiv::CoreServices& language) {
      language.scopeComputation = std::make_unique<HuntingScopes>(language);
    });
    world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(4);
    world.shared.observabilitySink = std::make_unique<Unheard>();
    std::vector<cursiv::Document*> chain;
    for (int i = 0; i < kChain; ++i)
      chain.push_back(world.add(
          "file:///e" + std::to_string(i) + ".ws",
          "entity E" + std::to_string(i) +
              (i + 1 < kChain ? " extends E" + std::to_string(i + 1) : "") +
              " { }\n"));
    world.shared.documentBuilder->build(chain, cursiv::kNoCancel);
    int kept = 0;
    for (int i = 0; i + 1 < kChain; ++i)
      if (ct::findNode<ws::ast::Entity>(*chain[i])->superType.resolve() !=
          cursiv::RefState::Resolved)
        ++kept;
    CHECK(kept == 0);
    if (kept != 0) return;
  }
}

void a_build_runs_every_phase() {
  const World world;
  const auto* document =
      world.built("file:///a.ws", "datatype String\nentity E { f : String }\n");
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
  CHECK(!document->localSymbols.empty());

  // The reference resolved, and the index knows the edge.
  std::size_t edges = 0;
  (void)world.shared.indexManager->visitElements(
      nullptr, {}, [&](const cursiv::AstNodeDescription& d) {
        (void)world.shared.indexManager->visitReferences(
            {d.documentId, d.symbolId}, cursiv::kNoCancel,
            [&](const cursiv::ReferenceDescription&) {
              ++edges;
              return true;
            });
        return true;
      });
  CHECK(edges == 1);
  // Nothing to complain about, so nothing was published.
  CHECK(document->diagnostics.empty());
}

// Exports follow parsing, then scopes, linking, reference indexing and checks.
// Each phase reports its states once drained, never one document at a time: a
// phase may read what another published below it.
void the_states_are_reported_in_order() {
  using enum cursiv::DocumentState;
  using Reported = std::vector<std::pair<cursiv::DocumentState, std::size_t>>;
  const World world;
  Reported reported;
  const support::Listening listening(*world.shared.documentBuilder,
                                     {.buildPhase = [&](auto state, auto set) {
                                       reported.emplace_back(state, set.size());
                                     }});
  world.built({{"file:///a.ws", "datatype String\n"},
               {"file:///b.ws", "datatype Other\n"}});
  // A state is reported with every document that reached it: `Parsed` names
  // both, though the factory already parsed them.
  CHECK((reported == Reported{{Parsed, 2},
                              {IndexedContent, 2},
                              {ComputedScopes, 2},
                              {Linked, 2},
                              {IndexedReferences, 2},
                              {Validated, 2}}));
}

// A broken reference is a diagnostic, and the repair carries its quick fixes.
void what_does_not_resolve_is_said() {
  const World world;
  const auto* document =
      world.built("file:///a.ws", "datatype String\nentity E { f : Absent }\n");

  CHECK(document->diagnostics.size() == 1);
  const cursiv::Diagnostic& d = document->diagnostics.front();
  CHECK(d.severity == cursiv::DiagnosticSeverity::Error);
  // The type the member wanted is in the sentence, which is the half a reader
  // needs to satisfy the member.
  CHECK(d.message == "Could not resolve reference to Type named 'Absent'.");
  // Anchored on the name: the word the editor underlines is the one read.
  CHECK(document->textDocument().getText().substr(
            d.range.begin, d.range.end - d.range.begin) == "Absent");
  // The machine's half: the code names the failure class, `data` carries the
  // written text so a quick fix needs no English parsed back out.
  CHECK(!d.code.has_value());
  CHECK(cursiv::dataCode(d) == cursiv::kLinkingError);
  const auto* text = d.dataField(cursiv::kLinkingRefText);
  CHECK(text && text->isString() && text->string() == "Absent");
}

// Going back down takes what was derived with it.
void a_reset_forgets_what_was_derived() {
  const World world;
  auto* a =
      world.built("file:///a.ws", "datatype String\nentity E { f : String }\n");
  CHECK(!a->localSymbols.empty());

  world.shared.documentBuilder->resetToState(*a,
                                             cursiv::DocumentState::Changed);
  CHECK(a->state.load() == cursiv::DocumentState::Changed);
  CHECK(a->localSymbols.empty());
  std::size_t exported = 0;
  (void)world.shared.indexManager->visitElements(
      nullptr, {}, [&exported](const cursiv::AstNodeDescription&) {
        ++exported;
        return true;
      });
  CHECK(exported == 0);
}

// Builds `documents`, stopped once the workspace has reached `state`.
void build_stopped_after(cursiv::DocumentState state,
                         cursiv::DocumentBuilder& builder,
                         std::span<cursiv::Document* const> documents,
                         const cursiv::BuildOptions& options = {}) {
  cursiv::CancellationTokenSource cut;
  const support::Listening listening(builder,
                                     {.buildPhase = [&](auto reached, auto) {
                                       if (reached == state) cut.request_stop();
                                     }});
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build(documents, cut.get_token(), options); }));
}

void a_targeted_resume_scopes_the_exports_it_can_read() {
  const World world([](cursiv::CoreServices& language) {
    language.scopeProvider = std::make_unique<FollowingScope>(language);
  });
  auto& builder = *world.shared.documentBuilder;
  auto* a = world.add("file:///a.ws", "entity A extends B {}");
  auto* b = world.add("file:///b.ws", "entity B extends C {} entity C {}");
  cursiv::Document* documents[] = {a, b};
  build_stopped_after(cursiv::DocumentState::IndexedContent, builder,
                      documents);
  CHECK(b->state == cursiv::DocumentState::IndexedContent);
  builder.build({&a, 1}, cursiv::kNoCancel);
  CHECK(a->state == cursiv::DocumentState::Validated);
  CHECK(!a->hasLinkingErrors() && a->diagnostics.empty());
  CHECK(ct::findNode<ws::ast::Entity>(*a)->superType.get() != nullptr);
}

void a_stale_reset_preserves_the_new_document() {
  World world;
  auto& shared = world.shared;
  auto& builder = *shared.documentBuilder;
  const std::string_view uri[] = {"file:///x.ws"};
  auto old = shared.documents->createDocument(uri[0], "datatype Old",
                                              cursiv::kNoCancel);
  builder.update({}, uri, cursiv::kNoCancel);
  auto* current = world.built(uri[0], "datatype New");
  CHECK(old->id == current->id);
  builder.resetToState(*old, cursiv::DocumentState::Changed);
  CHECK(current->state == cursiv::DocumentState::Validated);
  CHECK(shared.indexManager->findByName({"New", true}) != nullptr);
  CHECK(shared.indexManager->indexedDocumentCount() == 1);
}

void a_folder_update_stays_within_its_authority() {
  World world;
  world.built({{"mem:/a.ws", "datatype A"}, {"mem://host/b.ws", "datatype B"}});
  const std::string_view root[] = {"mem:/"};
  auto& store = *world.shared.documents;
  CHECK(store.getDocuments(root[0]).size() == 1);
  world.shared.documentBuilder->update({}, root, cursiv::kNoCancel);
  CHECK(!store.hasDocument("mem:/a.ws"));
  CHECK(store.hasDocument("mem://host/b.ws"));
  CHECK(world.shared.indexManager->findByName({"B", true}) != nullptr);
}

// The URI of a virtual document may also start those of others.
void a_deleted_document_takes_none_under_it() {
  World world;
  world.built({{"mem:/a.ws", "datatype A"}, {"mem:/a.ws/b.ws", "datatype B"}});
  const std::string_view deleted[] = {"mem:/a.ws"};
  world.shared.documentBuilder->update({}, deleted, cursiv::kNoCancel);
  CHECK(!world.shared.documents->hasDocument("mem:/a.ws"));
  CHECK(world.shared.documents->hasDocument("mem:/a.ws/b.ws"));
  CHECK(world.shared.indexManager->findByName({"B", true}) != nullptr);
}

void building_an_edited_target_reindexes_its_users() {
  World world;
  const auto docs = world.built(
      {{"file:///a.ws", "datatype T"}, {"file:///b.ws", "entity E { f : T }"}});
  const auto revision = docs[1]->buildRevision;
  auto& target = *docs[0];
  target.isOpen = true;
  cursiv::Document* const changed[] = {&target};
  auto& builder = *world.shared.documentBuilder;
  const auto edit = [&](std::string text, int version) {
    const cursiv::TextDocumentContentChangeEvent edits[] = {
        {std::nullopt, std::move(text)}};
    CHECK(world.shared.documentFactory->updateTextDocument(target, edits,
                                                           version));
  };
  edit("datatype T\n", 2);
  builder.build(changed, cursiv::kNoCancel, {false, {}});
  CHECK(target.state == cursiv::DocumentState::IndexedReferences);
  CHECK(docs[1]->state == cursiv::DocumentState::Validated);
  CHECK(docs[1]->diagnostics.empty());
  const auto* model = target.parseResult.valueAs<ws::ast::Workspace>();
  std::size_t uses = 0;
  (void)world.shared.indexManager->visitReferences(
      {target.id, model->elements[0]->cstNodeId}, cursiv::kNoCancel,
      [&](const auto&) {
        ++uses;
        return true;
      });
  CHECK(uses == 1);

  edit("datatype Z", 3);
  build_stopped_after(cursiv::DocumentState::IndexedContent, builder, changed);
  CHECK(target.state == cursiv::DocumentState::IndexedContent);
  builder.build(changed, cursiv::kNoCancel);
  CHECK(docs[1]->buildRevision == revision);
  CHECK(docs[1]->state == cursiv::DocumentState::Validated);
  CHECK(docs[1]->hasLinkingErrors());
  CHECK(docs[1]->diagnostics.size() == 1);
}

void a_targeted_build_waits_for_an_unindexed_target() {
  using enum cursiv::DocumentState;
  World world;
  const auto docs = world.built({{"file:///a.ws", "datatype T"},
                                 {"file:///b.ws", "entity E { f : T }"},
                                 {"file:///c.ws", "datatype C"}});
  auto& builder = *world.shared.documentBuilder;
  const std::string_view changed[] = {docs[0]->uri};
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.update(changed, {}, stopped_token()); }));
  CHECK(docs[0]->state == Changed);
  CHECK(docs[1]->state == ComputedScopes);

  const auto buildOther = [&](cursiv::DocumentState targetState) {
    builder.build({&docs[2], 1}, cursiv::kNoCancel);
    CHECK(docs[0]->state == targetState);
    CHECK(docs[1]->state == ComputedScopes);
    CHECK(docs[1]->diagnostics.empty());
  };
  buildOther(Changed);
  world.shared.documentFactory->update(*docs[0], cursiv::kNoCancel);
  buildOther(Parsed);

  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(docs[0]->state == Validated);
  CHECK(docs[1]->state == Validated);
  CHECK(docs[1]->diagnostics.empty());

  auto* failed = world.add("file:///failed.ws", "datatype Broken");
  failed->reportBuildFailure("exports");
  builder.resetToState(*docs[1], ComputedScopes);
  builder.build({&docs[2], 1}, cursiv::kNoCancel);
  CHECK(failed->state == Parsed && failed->buildFailed);
  CHECK(docs[1]->state == Validated);
  CHECK(docs[1]->diagnostics.empty());

  // A failed document hides no unindexed one behind it.
  world.add("file:///late.ws", "datatype Late");
  builder.resetToState(*docs[1], ComputedScopes);
  buildOther(Validated);
}

// A change rebuilds what aimed at it, and leaves the rest alone.
void an_update_rebuilds_what_aimed_at_the_change() {
  const World world;
  const auto* a = world.built("file:///a.ws", "datatype String\n");
  const auto* b = world.built("file:///b.ws", "datatype Other\n");

  std::vector<std::size_t> counts;
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.buildPhase = [&](auto, auto set) { counts.push_back(set.size()); }});
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);

  // Only `a` went back down: `b` names nothing of it.
  CHECK(!counts.empty() && counts.front() == 1);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(b->state.load() == cursiv::DocumentState::Validated);
}

// A document made again at a URI another one held, through the store alone,
// is validated as itself: nothing the builder kept of the first one counts.
void a_document_made_again_is_validated_again() {
  const World world;
  const auto* first = world.built("file:///again.ws", "datatype A\n");
  CHECK(first->state.load() == cursiv::DocumentState::Validated &&
        first->diagnostics.empty());
  (void)world.shared.indexManager->remove(first->id);
  (void)world.shared.documents->deleteDocument(first->id);
  const auto* again = world.built("file:///again.ws", "datatype\n");
  CHECK(again->state.load() == cursiv::DocumentState::Validated);
  CHECK(!again->diagnostics.empty());
}

// `deleteDocument` requires the index purged first: the incoming edge at the
// deleted document's symbol is gone before the row is dropped.
void an_update_clears_the_incoming_edge_before_deleting_its_target() {
  const World world;
  world.built("file:///a.ws", "datatype Shared\n");
  const auto* b = world.built("file:///b.ws", "entity E { f : Shared }\n");
  CHECK(!b->hasLinkingErrors());

  const auto* shared = world.shared.indexManager->findByName({"Shared", true});
  CHECK(shared != nullptr);
  if (shared == nullptr) return;
  const auto unreferenced = [&, aId = shared->documentId,
                             symbol = shared->symbolId] {
    return world.shared.indexManager->visitReferences(
        {aId, symbol}, cursiv::kNoCancel,
        [](const cursiv::ReferenceDescription&) { return false; });
  };
  CHECK(!unreferenced());

  const std::string_view deleted[] = {"file:///a.ws"};
  world.shared.documentBuilder->update({}, deleted, cursiv::kNoCancel);

  CHECK(world.shared.documents->getDocument("file:///a.ws") == nullptr);
  CHECK(unreferenced());
  CHECK(b->hasLinkingErrors());
}

// A reset takes the request with it: `a`, asked for no validating and
// carrying a broken reference, is relinked by someone else's update and
// rebuilt under the update's request -- its own went with the reset.
void a_relinked_document_takes_the_updates_request() {
  const World world;
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  world.shared.documentBuilder->build({&a, 1}, cursiv::kNoCancel, {false, {}});
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(a->diagnostics.empty());  // asked for none, published none

  const auto* b = world.built("file:///b.ws", "datatype Other\n");
  const std::string_view changed[] = {"file:///b.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);

  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(!a->diagnostics.empty());
  CHECK(b->state.load() == cursiv::DocumentState::Validated);
}

// Adds a document with a broken reference, whose first build asks for no
// validation and is stopped before it starts.
cursiv::Document* add_interrupted(const World& world) {
  auto* document = world.add("file:///a.ws", "entity E { f : Missing }\n");
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    world.shared.documentBuilder->build({&document, 1}, stopped_token(),
                                        {false, {}});
  }));
  return document;
}

// An interrupted request does not outlive the text it was made for: the text
// moves, the reset takes the request, and the rebuild carries the update's.
void a_reset_forgets_an_interrupted_request() {
  const World world;
  const auto* a = add_interrupted(world);
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(!a->diagnostics.empty());
}

// A listener's reset keeps the build's request on the build's own documents:
// `b`, asked for no validating, is not validated. `c`, sent down from outside
// the build, is rebuilt with what an update asks.
void a_document_sent_down_by_a_listener_keeps_the_builds_request() {
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const c =
      world.built("file:///c.ws", "entity F { f : Gone }\n");
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const b =
      world.add("file:///b.ws", "entity E { f : Missing }\n");
  const support::Listening listening(
      builder, {.update = [&](auto, auto) {
        for (auto* sent : {b, c})
          builder.resetToState(*sent, cursiv::DocumentState::IndexedReferences);
      }});
  cursiv::Document* const both[] = {a, b};
  builder.build(both, cursiv::kNoCancel, {false, {}});
  CHECK(b->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(b->diagnostics.empty());
  CHECK(c->state.load() == cursiv::DocumentState::Validated);
  CHECK(!c->diagnostics.empty());
}

// Counts the visits of the whole store.
struct CountingStore final : cursiv::DefaultDocuments {
  using DefaultDocuments::DefaultDocuments;
  mutable unsigned visits = 0;
  void visit(Visitor visitor) const override {
    ++visits;
    DefaultDocuments::visit(visitor);
  }
};

// An update builds what is not done, whoever left it so: a document added
// before it or by its listener, or taken back down. A build visits no other.
void an_update_builds_every_document_not_done() {
  World world;
  auto& store = install<CountingStore>(world.shared.documents, world.shared);
  auto& builder = *world.shared.documentBuilder;
  auto* first = world.built("file:///a.ws", "datatype A");
  const auto revision = first->buildRevision;
  auto* second = world.built("file:///b.ws", "datatype B");
  builder.build({&first, 1}, cursiv::kNoCancel);
  CHECK(store.visits == 0);
  CHECK(store.size() == 2);
  CHECK(first->buildRevision == revision);
  CHECK(second->state == cursiv::DocumentState::Validated);
  builder.update({}, {}, cursiv::kNoCancel);
  builder.update({}, {}, cursiv::kNoCancel);
  first->isOpen = true;
  world.shared.documentFactory->attachTextDocument(
      *first, cursiv::TextDocument::create(first->uri, {}, 1, "datatype A2"));
  const std::string_view changed[] = {first->uri};
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(first->state == cursiv::DocumentState::Validated);
  CHECK(first->buildRevision != revision);
  CHECK(second->state == cursiv::DocumentState::Validated);
  builder.resetToState(*second, cursiv::DocumentState::IndexedReferences);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(second->state == cursiv::DocumentState::Validated);

  auto* pending = world.add("file:///pending.ws", "datatype Pending");
  builder.build({}, cursiv::kNoCancel);
  CHECK(pending->state == cursiv::DocumentState::Parsed);
  const support::Listening listening(builder, {.update = [&](auto, auto) {
                                       store.createDocument(
                                           "file:///listener.ws",
                                           "datatype Added", cursiv::kNoCancel);
                                     }});
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(pending->state == cursiv::DocumentState::Validated);
  const auto added = store.getDocument("file:///listener.ws");
  CHECK(added && added->state == cursiv::DocumentState::Validated);
}

// Taking a target back down and building its replacement relink what reads it
// without a visit of the store.
void a_replaced_target_relinks_without_a_visit_of_the_store() {
  World world;
  auto& store = install<CountingStore>(world.shared.documents, world.shared);
  auto& builder = *world.shared.documentBuilder;
  auto* target = world.built("file:///b.ws", "datatype B");
  auto* use = world.built("file:///use.ws", "entity Use { f : B }");
  CHECK(!use->hasLinkingErrors());
  builder.resetToState(*target, cursiv::DocumentState::Changed);
  CHECK(use->state == cursiv::DocumentState::ComputedScopes);
  CHECK(store.visits == 0);
  const std::string_view deleted[] = {"file:///b.ws"};
  builder.update({}, deleted, cursiv::kNoCancel);
  CHECK(store.size() == 1);
  CHECK(use->hasLinkingErrors());
  std::unordered_set<cursiv::DocumentId> unresolved;
  world.shared.indexManager->collectUnresolved({}, unresolved);
  CHECK(unresolved.size() == 1 && unresolved.contains(use->id));

  store.visits = 0;  // the first update may visit the store
  world.built("file:///replacement.ws", "datatype B");
  CHECK(!use->hasLinkingErrors());
  unresolved.clear();
  world.shared.indexManager->collectUnresolved({}, unresolved);
  CHECK(unresolved.empty());
  CHECK(store.visits == 0);
}

// A missing name is looked up again when a document changes, not when an event
// names a file the workspace does not hold.
void an_update_without_a_document_retries_nothing() {
  World world;
  auto& disk = install<cursiv::MemoryFileSystemProvider>(
      world.shared.fileSystemProvider);
  disk.addFile("file:///out.log", "text");
  disk.addFile("file:///late.ws", "datatype Missing");
  disk.addFile("file:///use.ws", "entity E { f : Missing }");
  auto& builder = *world.shared.documentBuilder;
  const std::string_view uses[] = {"file:///use.ws"};
  builder.update(uses, {}, cursiv::kNoCancel);
  const auto use = world.shared.documents->getDocument(uses[0]);
  std::atomic<int> validated = 0;
  const support::Listening listening(
      builder, {.documentPhase = [&](auto&, auto state) {
        if (state == cursiv::DocumentState::Validated) ++validated;
      }});
  const std::string_view log[] = {"file:///out.log"};
  builder.update(log, {}, cursiv::kNoCancel);
  builder.update({}, log, cursiv::kNoCancel);
  CHECK(validated == 0);
  CHECK(use->hasLinkingErrors());

  const std::string_view late[] = {"file:///late.ws"};
  builder.update(late, {}, cursiv::kNoCancel);
  CHECK(validated == 2);
  CHECK(!use->hasLinkingErrors());
}

// A new document may declare a missing name, even for a document that only
// reaches it through another. An empty update retries it, whether that document
// is still to be built or an earlier build published it.
void an_update_retries_names_for_a_new_document(bool built) {
  const World world([](cursiv::CoreServices& language) {
    language.scopeProvider = std::make_unique<FollowingScope>(language);
  });
  const auto* a = world.built("file:///a.ws", "entity A extends B { }");
  const auto* b = world.built("file:///b.ws", "entity B extends C { }");
  CHECK(a->hasLinkingErrors() && b->hasLinkingErrors());
  if (built)
    world.built("file:///c.ws", "entity C { }");
  else
    world.add("file:///c.ws", "entity C { }");
  CHECK(a->hasLinkingErrors());
  world.shared.documentBuilder->update({}, {}, cursiv::kNoCancel);
  CHECK(!a->hasLinkingErrors() && !b->hasLinkingErrors());
}

void retrying_a_missing_name_keeps_unfinished_validation() {
  int slow = 0;
  const World world([&](cursiv::CoreServices& language) {
    language.validationRegistry->registerAfterDocument(
        [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
            const cursiv::CancellationToken&) { ++slow; },
        &cursiv::kSlow);
  });
  auto& builder = *world.shared.documentBuilder;
  auto* use = world.add("file:///use.ws", "entity E { f : Missing }");
  build_stopped_after(cursiv::DocumentState::IndexedReferences, builder,
                      {&use, 1});
  CHECK(use->state == cursiv::DocumentState::IndexedReferences);
  CHECK(use->hasLinkingErrors());
  CHECK(slow == 0);
  const auto revision = use->buildRevision;
  world.add("file:///late.ws", "datatype Missing");
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(!use->hasLinkingErrors());
  CHECK(use->buildRevision == revision);
  CHECK(use->state == cursiv::DocumentState::Validated);
  CHECK(slow == 1);
}

// A request cut after its last state is finished by the next update, however
// empty: left unfinished, it would hold off every later request for ever.
void an_update_finishes_an_interrupted_request() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype D\n");
  auto& builder = *world.shared.documentBuilder;
  build_stopped_after(cursiv::DocumentState::IndexedReferences, builder,
                      {&a, 1}, {false, {}});
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);

  builder.update({}, {}, cursiv::kNoCancel);
  // Finished, so the next ask takes.
  builder.build({&a, 1}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
}

void a_new_homonym_retargets_without_reparsing(bool fromDisk,
                                               bool caseInsensitive) {
  World world([&](cursiv::CoreServices& language) {
    if (caseInsensitive)
      language.scopeProvider =
          std::make_unique<ws::WorkspaceScopeProvider>(language);
  });
  auto& disk = install<cursiv::MemoryFileSystemProvider>(
      world.shared.fileSystemProvider);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  const auto* b = world.built(
      "file:///b.ws", caseInsensitive ? "datatype Σοφία" : "datatype Same");
  const auto* c =
      world.built("file:///c.ws", caseInsensitive ? "entity C { f : ςΟΦΊΑ }"
                                                  : "entity C { f : Same }");
  CHECK(target_document(*c) == b);
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;

  PhaseLog log(builder);
  const auto add = [&](const std::string& uri, const std::string& text) {
    if (fromDisk) disk.addFile(uri, text);
    lock.write([&](const cursiv::CancellationToken& token) {
      if (fromDisk) {
        const std::string_view changed[] = {uri};
        builder.update(changed, {}, token);
      } else {
        cursiv::Document* added[] = {world.add(uri, text)};
        builder.build(added, token);
      }
    });
    return world.shared.documents->getDocument(uri);
  };
  const auto checkTarget = [&](const cursiv::Document* expected) {
    CHECK(c->parseResult.value == root);
    CHECK(c->buildRevision == revision);
    CHECK(c->state.load() == cursiv::DocumentState::Validated);
    CHECK(c->diagnostics.empty());
    CHECK(target_document(*c) == expected);
  };
  const std::string declaration =
      caseInsensitive ? "datatype ΣΟΦΊΑ" : "datatype Same";
  const auto a = add("file:///a.ws", declaration);
  CHECK(a != nullptr && b->id < a->id);
  checkTarget(a.get());
  CHECK(log.count(c->id, cursiv::DocumentState::Linked) == 1);
  CHECK(log.count(c->id, cursiv::DocumentState::Validated) == 1);

  const auto states = log.of(c->id);
  const auto* unchangedTarget = referenced_type(*c);
  (void)add("file:///aa.ws", "datatype Other");
  checkTarget(a.get());
  CHECK(referenced_type(*c) == unchangedTarget);
  CHECK(log.of(c->id) == states);

  lock.write([&](const cursiv::CancellationToken& token) {
    const std::string_view deleted[] = {"file:///a.ws"};
    builder.update({}, deleted, token);
  });
  CHECK(world.shared.documents->getDocument("file:///a.ws") == nullptr);
  checkTarget(b);
  CHECK(log.count(c->id, cursiv::DocumentState::Linked) == 2);

  const auto recreated = add("file:///a.ws", declaration);
  CHECK(recreated != nullptr && recreated != a);
  checkTarget(recreated.get());
  CHECK(log.count(c->id, cursiv::DocumentState::Linked) == 3);
  CHECK(log.count(c->id, cursiv::DocumentState::Validated) == 3);
}

void cancelling_after_an_export_does_not_leave_stale_links(bool fromDisk) {
  World world;
  struct CancelAfterExport final : cursiv::DefaultIndexManager {
    using DefaultIndexManager::DefaultIndexManager;
    cursiv::CancellationTokenSource cancellation;
    std::atomic<bool> fired{false};
    void updateContent(const cursiv::Document& document,
                       const cursiv::CancellationToken& token) override {
      DefaultIndexManager::updateContent(document, token);
      if (document.uri == "file:///a.ws" && !fired.exchange(true))
        cancellation.request_stop();
    }
  };
  auto& index =
      install<CancelAfterExport>(world.shared.indexManager, world.shared);
  install<cursiv::MemoryFileSystemProvider>(world.shared.fileSystemProvider)
      .addFile("file:///a.ws", "datatype Same");
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  const auto* b = world.built("file:///b.ws", "datatype Same");
  const auto* c = world.built("file:///c.ws", "entity C { f : Same }");
  CHECK(target_document(*c) == b);
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;
  lock.write([&](const cursiv::CancellationToken&) {
    const auto token = index.cancellation.get_token();
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      if (fromDisk) {
        const std::string_view changed[] = {"file:///a.ws"};
        builder.update(changed, {}, token);
      } else {
        cursiv::Document* added[] = {
            world.add("file:///a.ws", "datatype Same")};
        builder.build(added, token);
      }
    }));
  });
  CHECK(index.fired);
  const auto a = world.shared.documents->getDocument("file:///a.ws");
  CHECK(a != nullptr);
  const auto* exported = index.findByName({"Same", true});
  CHECK(exported != nullptr && a != nullptr && exported->documentId == a->id);
  CHECK(c->parseResult.value == root && c->buildRevision == revision);
  CHECK(c->state.load() != cursiv::DocumentState::Validated ||
        target_document(*c) == a.get());

  lock.write([&](const cursiv::CancellationToken& token) {
    builder.update({}, {}, token);
  });
  CHECK(c->parseResult.value == root && c->buildRevision == revision);
  CHECK(c->state.load() == cursiv::DocumentState::Validated);
  CHECK(!c->hasLinkingErrors() && c->diagnostics.empty());
  CHECK(target_document(*c) == a.get());
}

// A listener that throws at `at` fails the write, and the exports already known
// still send back the documents that read them. The next update goes on from
// there and tells no state again.
void a_listener_failing_in_the_content_phase_is_repaired_by_the_next_update(
    cursiv::DocumentState at) {
  using enum cursiv::DocumentState;
  World world;
  auto& disk = install<cursiv::MemoryFileSystemProvider>(
      world.shared.fileSystemProvider);
  disk.addFile("file:///a.ws", "datatype Same");
  disk.addFile("file:///d.ws", "datatype Other");
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  world.built("file:///b.ws", "datatype Same");
  const auto* c = world.built("file:///c.ws", "entity C { f : Same }");
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;
  PhaseLog log(builder);
  std::atomic<bool> thrown{false};
  const support::Listening listening(
      builder, {.documentPhase = [&](auto& document, auto state) {
        if (document.uri == "file:///a.ws" && state == at &&
            !thrown.exchange(true))
          throw ListenerFailure();
      }});
  CHECK(support::throws<ListenerFailure>([&] {
    lock.write([&](const cursiv::CancellationToken& token) {
      const std::string_view changed[] = {"file:///a.ws", "file:///d.ws"};
      builder.update(changed, {}, token);
    });
  }));
  const bool exported = at == IndexedContent;
  const auto a = world.shared.documents->getDocument("file:///a.ws");
  CHECK(a != nullptr && a->state.load() == at);
  if (a == nullptr) return;
  CHECK(log.count(a->id, Parsed) == 1);
  CHECK(log.count(a->id, IndexedContent) == (exported ? 1 : 0));
  CHECK((c->state.load() < Linked) == exported);

  lock.write([&](const cursiv::CancellationToken& token) {
    builder.update({}, {}, token);
  });
  CHECK(log.count(a->id, Parsed) == 1);
  CHECK(log.count(a->id, IndexedContent) == 1);
  CHECK(world.shared.documents->getDocument("file:///d.ws")->state.load() ==
        Validated);
  CHECK(c->parseResult.value == root && c->buildRevision == revision);
  CHECK(c->state.load() == Validated);
  CHECK(c->diagnostics.empty());
  CHECK(target_document(*c) == a.get());
}

// A listener that always throws for one document fails only the build that
// tells it: later builds of another document succeed.
void a_listener_that_always_throws_fails_only_its_build() {
  const World world;
  auto* target = world.built("file:///t.ws", "datatype T\n");
  auto* user = world.built("file:///u.ws", "entity E { f : T }\n");
  cursiv::Document* const both[] = {target, user};
  auto& builder = *world.shared.documentBuilder;
  const support::Listening listening(
      builder, {.documentPhase = [&](auto& document, auto reached) {
        if (&document == user &&
            reached == cursiv::DocumentState::IndexedReferences)
          throw ListenerFailure();
      }});
  builder.resetToState(*user, cursiv::DocumentState::ComputedScopes);
  CHECK(support::throws<ListenerFailure>(
      [&] { builder.build(both, cursiv::kNoCancel); }));

  auto* other = world.add("file:///o.ws", "datatype O\n");
  for (int i = 0; i < 3; ++i)
    CHECK(!support::throws<ListenerFailure>(
        [&] { builder.build({&other, 1}, cursiv::kNoCancel); }));
  CHECK(other->state.load() == cursiv::DocumentState::Validated);
}

// A listener is told until the last copy of its subscription goes, which may
// outlive the builder.
void a_subscription_ends_with_its_last_copy() {
  int told = 0;
  cursiv::Subscription kept;
  {
    World world;
    auto& builder = *world.shared.documentBuilder;
    kept = builder.onUpdate([&told](auto, auto) { ++told; });
    auto copy = kept;
    kept.reset();
    builder.update({}, {}, cursiv::kNoCancel);
    CHECK(told == 1);
    copy.reset();
    builder.update({}, {}, cursiv::kNoCancel);
    CHECK(told == 1);
    kept = builder.onUpdate([&told](auto, auto) { ++told; });
    builder.update({}, {}, cursiv::kNoCancel);
    CHECK(told == 2);
  }
  kept.reset();
  CHECK(told == 2);
}

// The states of one document reach a listener in order, once each, even when
// another listener throws at one of them.
void a_listener_receives_a_document_s_states_in_order() {
  using enum cursiv::DocumentState;
  World world;
  install<cursiv::MemoryFileSystemProvider>(world.shared.fileSystemProvider)
      .addFile("file:///a.ws", "datatype Same");
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  world.built("file:///b.ws", "datatype Same");
  world.built("file:///c.ws", "entity C { f : Same }");
  std::atomic<bool> thrown{false}, late{false};
  const support::Listening listening(
      builder, {.documentPhase = [&](auto& document, auto state) {
        if (document.uri != "file:///a.ws") return;
        if (document.state.load() != state) late = true;
        if (state == IndexedContent && !thrown.exchange(true))
          throw ListenerFailure();
      }});
  PhaseLog log(builder);
  CHECK(support::throws<ListenerFailure>([&] {
    lock.write([&](const cursiv::CancellationToken& token) {
      const std::string_view changed[] = {"file:///a.ws"};
      builder.update(changed, {}, token);
    });
  }));
  const auto a = world.shared.documents->getDocumentId("file:///a.ws");
  CHECK(log.of(a) == std::vector{Parsed, IndexedContent});
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.update({}, {}, token);
  });
  CHECK(log.of(a) == std::vector{Parsed, IndexedContent, ComputedScopes, Linked,
                                 IndexedReferences, Validated});
  CHECK(!late);
}

// When publishing the content phase fails, its states have been told and the
// next build finishes its documents.
void the_build_after_a_failed_publication_finishes_it() {
  using enum cursiv::DocumentState;
  struct Refusing final : cursiv::DefaultIndexManager {
    using DefaultIndexManager::DefaultIndexManager;
    bool armed = false;
    std::unordered_set<cursiv::DocumentId> affectedDocuments(
        const std::unordered_set<cursiv::DocumentId>& changed) const override {
      if (armed && !changed.empty()) throw std::runtime_error("index");
      return DefaultIndexManager::affectedDocuments(changed);
    }
  };
  World world;
  auto& index = install<Refusing>(world.shared.indexManager, world.shared);
  auto& builder = *world.shared.documentBuilder;
  world.built(
      {{"file:///b.ws", "datatype B"}, {"file:///c.ws", "entity C { f : B }"}});
  PhaseLog log(builder);
  auto* added = world.add("file:///a.ws", "datatype A");
  builder.resetToState(*added, Changed);
  index.armed = true;
  CHECK(support::throws<std::runtime_error>(
      [&] { builder.build({&added, 1}, cursiv::kNoCancel); }));
  index.armed = false;
  CHECK((log.of(added->id) == std::vector{Parsed, IndexedContent}));
  builder.build({&added, 1}, cursiv::kNoCancel);
  CHECK(added->state.load() == Validated);
}

// Once the content phase is told, the workspace can be read: what a new homonym
// invalidates is already sent back down, its tree kept.
void a_build_phase_listener_reads_after_homonym_invalidation() {
  World world;
  install<cursiv::MemoryFileSystemProvider>(world.shared.fileSystemProvider)
      .addFile("file:///a.ws", "datatype Same");
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  world.built("file:///b.ws", "datatype Same");
  const auto* c = world.built("file:///c.ws", "entity C { f : Same }");
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;
  unsigned reads = 0;
  const support::Listening listening(
      builder, {.buildPhase = [&](auto reached, auto) {
        if (reached != cursiv::DocumentState::IndexedContent) return;
        ++reads;
        CHECK(lock.readsAllowed());
        CHECK(c->state.load() < cursiv::DocumentState::Linked);
        CHECK(c->parseResult.value == root && c->buildRevision == revision);
      }});
  lock.write([&](const cursiv::CancellationToken& token) {
    const std::string_view changed[] = {"file:///a.ws"};
    builder.update(changed, {}, token);
  });
  CHECK(reads == 1);
  CHECK(c->state.load() == cursiv::DocumentState::Validated);
  const auto a = world.shared.documents->getDocument("file:///a.ws");
  CHECK(a != nullptr && target_document(*c) == a.get());
}

// Each document is reported the moment it arrives, without waiting for the
// others: that lets a server publish the diagnostics of one file.
void every_document_is_reported_on_its_own() {
  const World world;
  PhaseLog log(*world.shared.documentBuilder);
  const auto docs = world.built({{"file:///a.ws", "datatype String\n"},
                                 {"file:///b.ws", "datatype Other\n"}});
  const auto states = log.of(docs[0]->id);
  // Both went through the same states, each reported for itself.
  CHECK(!states.empty());
  CHECK(log.of(docs[1]->id) == states);
  CHECK(states.back() == cursiv::DocumentState::Validated);
  // ...and the top state is reported once, not once per document in the build.
  CHECK(std::ranges::count(states, cursiv::DocumentState::Validated) == 1);
}

// The barrier: every local scope is written before the first link, whatever
// the pool interleaves.
void the_scopes_are_barred_before_the_first_link() {
  const World world;
  std::vector<cursiv::Document*> set;
  // Enough documents for the pool to overlap them: on one, the order would
  // hold with no barrier at all.
  for (const std::string name : {"a", "b", "c", "d", "e", "f", "g", "h"})
    set.push_back(
        world.add("file:///" + name + ".ws",
                  "datatype T" + name + "\nentity E { f : T" + name + " }\n"));

  PhaseLog log(*world.shared.documentBuilder);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);

  const auto firstLink = std::ranges::find(
      log.steps, cursiv::DocumentState::Linked, &PhaseLog::Step::second);
  CHECK(firstLink != log.steps.end());
  // Every document scoped before that one, and none after it.
  std::unordered_set<cursiv::DocumentId> scoped;
  for (auto at = log.steps.begin(); at != firstLink; ++at)
    if (at->second == cursiv::DocumentState::ComputedScopes)
      scoped.insert(at->first);
  CHECK(scoped.size() == set.size());
  CHECK(std::none_of(firstLink, log.steps.end(), [](const auto& step) {
    return step.second == cursiv::DocumentState::ComputedScopes;
  }));
}

// A service refreshed when the exports are announced is up to date before any
// reference can be read.
void the_exports_are_announced_before_the_scopes() {
  const World world;
  bool exports = false;
  std::atomic<unsigned> scoped{0}, early{0};
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.documentPhase =
           [&](auto&, auto state) {
             if (state != cursiv::DocumentState::ComputedScopes) return;
             ++scoped;
             if (!exports) ++early;
           },
       .buildPhase =
           [&](auto state, auto) {
             if (state == cursiv::DocumentState::IndexedContent) exports = true;
           }});
  // The second build finds a workspace that already has scopes.
  for (const std::string name : {"a", "b"}) {
    exports = false;
    world.built("file:///" + name + ".ws", "datatype T" + name);
  }
  CHECK(scoped == 2 && early == 0);
}

// A tree with no disk under it: one folder holding two sources. Enough for
// `findChangedUris` to see a directory and for the walk to enumerate it.
struct FakeFiles : RefusingFiles {
  static constexpr std::string_view kFolder = "file:///dir";
  static constexpr std::string_view kA = "file:///dir/a.ws";
  static constexpr std::string_view kB = "file:///dir/b.ws";
  FakeFiles() {
    addFile(kA, "datatype String\n");
    addFile(kB, "datatype String\n");
  }
};

void a_new_file_and_a_recreated_file_are_parsed_once() {
  CountingParser* counter = nullptr;
  World world([&](cursiv::CoreServices& language) {
    counter =
        &install<CountingParser>(language.parser, std::move(language.parser));
  });
  world.shared.fileSystemProvider = std::make_unique<FakeFiles>();
  const std::string_view changed[] = {FakeFiles::kA};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  const auto first = world.shared.documents->getDocument(FakeFiles::kA);
  CHECK(first != nullptr);
  CHECK(counter->calls.load() == 1);
  if (first == nullptr) return;
  CHECK(first->state.load() == cursiv::DocumentState::Validated);

  world.shared.documentBuilder->update(changed, changed, cursiv::kNoCancel);
  const auto recreated = world.shared.documents->getDocument(FakeFiles::kA);
  CHECK(recreated != nullptr);
  CHECK(counter->calls.load() == 2);
  if (recreated == nullptr) return;
  CHECK(recreated != first);
  CHECK(recreated->id == first->id);
  CHECK(recreated->state.load() == cursiv::DocumentState::Validated);
}

// A wait on a document follows its id: one deleted and made again by the same
// update is awaited in its new form.
void a_wait_follows_a_document_made_again() {
  using namespace std::chrono_literals;
  World world;
  world.shared.fileSystemProvider = std::make_unique<FakeFiles>();
  world.add(FakeFiles::kA, "datatype A\n");
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::CancellationTokenSource stop;
  auto waiter = std::async(std::launch::async, [&] {
    return reaches(world.shared, FakeFiles::kA, cursiv::DocumentState::Linked,
                   stop.get_token());
  });
  CHECK(waiter.wait_for(20ms) == std::future_status::timeout);
  const std::string_view again[] = {FakeFiles::kA};
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        builder.update(again, again, token);
      });
  const bool answered = waiter.wait_for(5s) == std::future_status::ready;
  CHECK(answered);
  if (!answered) stop.request_stop();
  CHECK(waiter.get());
}

// A changed folder is every document under it. A checkout, a bulk copy, or a
// watcher that coalesced its events reports the directory -- and without the
// expansion nothing under it would be rebuilt.
void a_changed_folder_takes_its_documents_down() {
  World world;
  world.shared.fileSystemProvider = std::make_unique<FakeFiles>();
  const auto* a = world.built(FakeFiles::kA, "datatype String\n");
  const auto* b = world.built(FakeFiles::kB, "datatype Other\n");
  CHECK(a->state.load() == cursiv::DocumentState::Validated);

  const std::uint64_t beforeA = a->buildRevision;
  const std::uint64_t beforeB = b->buildRevision;
  const std::string_view changed[] = {FakeFiles::kFolder};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);

  // Both went back down and rose again; neither was left behind.
  CHECK(a->buildRevision != beforeA);
  CHECK(b->buildRevision != beforeB);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(b->state.load() == cursiv::DocumentState::Validated);

  // A stopped update still takes them down, for the next build to rebuild.
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    world.shared.documentBuilder->update(changed, {}, stopped_token());
  }));
  CHECK(a->state.load() == cursiv::DocumentState::Changed);
  CHECK(b->state.load() == cursiv::DocumentState::Changed);
}

// A build asks what it says: an earlier one, interrupted before the document
// was validated, leaves nothing that outlasts the next `build`.
void a_build_replaces_an_interrupted_request() {
  const World world;
  cursiv::Document* const a = add_interrupted(world);
  CHECK(a->state.load() < cursiv::DocumentState::Validated);

  world.shared.documentBuilder->build({&a, 1}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(!a->diagnostics.empty());
}

// A caller's duplicate is one document, not two parallel bodies writing one
// state.
void a_duplicate_in_the_set_builds_once() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a, a, a};

  std::vector<std::size_t> counts;
  const support::Listening listening(*world.shared.documentBuilder,
                                     {.buildPhase = [&](auto, auto built) {
                                       counts.push_back(built.size());
                                     }});
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);

  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(!counts.empty() && std::ranges::max(counts) <= 1);
}

// A language's options may read the builder: they are asked off its lock.
void a_language_option_hook_may_read_the_builder() {
  struct Reading final : cursiv::DefaultDocumentBuilder {
    using DefaultDocumentBuilder::DefaultDocumentBuilder;
    const cursiv::Document* built = nullptr;
    mutable bool asking = false;
    cursiv::BuildOptions updateBuildOptionsFor(
        const cursiv::CoreServices& language) const override {
      if (built != nullptr && !asking) {
        asking = true;
        (void)getBuildOptions(*built);
        asking = false;
      }
      return DefaultDocumentBuilder::updateBuildOptionsFor(language);
    }
    cursiv::BuildOptions optionsOf(const cursiv::Document& d) const {
      return getBuildOptions(d);
    }
  };
  World world;
  auto& reading = install<Reading>(world.shared.documentBuilder, world.shared);
  reading.built = world.built("file:///built.ws", "datatype A");
  const auto* fresh = world.add("file:///fresh.ws", "datatype B");
  CHECK(reading.optionsOf(*fresh).validation ==
        reading.updateBuildOptions().validation);
}

// What a read answers at once: its value, nothing for a document that is not
// there, an exception when cancelled.
void a_read_at_a_state_answers_all_its_outcomes() {
  using enum cursiv::DocumentState;
  const World world;
  const auto* a = world.built("file:///a.ws", "datatype A\n");
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;

  const auto state = [](const cursiv::Document& document) {
    return document.state.load();
  };
  CHECK(lock.readAt(a->uri, Linked, state, cursiv::kNoCancel) == Validated);
  CHECK(lock.readAt(a->uri, cursiv::wholeWorkspace(Linked), state,
                    cursiv::kNoCancel) == Validated);
  CHECK(reaches(world.shared, Validated));
  CHECK(!reaches(world.shared, "file:///none.ws", Validated));
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)reaches(world.shared, a->uri, Parsed, stopped_token()); }));
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)reaches(world.shared, Parsed, stopped_token()); }));
}

void a_wait_can_precede_the_first_build() {
  using namespace std::chrono_literals;
  const World world;
  auto* const document = world.add("file:///first.ws", "datatype A\n");
  auto& builder = *world.shared.documentBuilder;
  cursiv::CancellationTokenSource stop;
  auto workspace = std::async(std::launch::async, [&] {
    return reaches(world.shared, cursiv::DocumentState::Validated,
                   stop.get_token());
  });
  auto individual = std::async(std::launch::async, [&] {
    return reaches(world.shared, document->uri,
                   cursiv::DocumentState::Validated, stop.get_token());
  });
  CHECK(workspace.wait_for(20ms) == std::future_status::timeout);
  CHECK(individual.wait_for(20ms) == std::future_status::timeout);
  cursiv::Document* const documents[] = {document};
  builder.build(documents, cursiv::kNoCancel);
  const auto ready = std::future_status::ready;
  const bool completed =
      workspace.wait_for(5s) == ready && individual.wait_for(5s) == ready;
  CHECK(completed);
  if (!completed) stop.request_stop();
  CHECK(workspace.get());
  CHECK(individual.get());
}

// A build that fails -- a phase listener throwing is one -- answers its
// waiters with the failure, not with silence.
void a_failed_build_answers_its_waiters() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  auto& builder = *world.shared.documentBuilder;
  const support::Listening listening(
      builder, {.documentPhase = [](auto&, auto) { throw ListenerFailure(); }});
  CHECK(support::throws<ListenerFailure>(
      [&] { builder.build({&a, 1}, cursiv::kNoCancel); }));
  CHECK(!reaches(world.shared, a->uri, cursiv::DocumentState::Validated));
}

// A listener that throws leaves a document bound, its scopes not published. The
// next build unbinds it, then computes them again beside its readers.
void scopes_are_computed_while_no_reference_is_bound() {
  struct Scopes final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    mutable int computed = 0;
    mutable int bound = 0;
    cursiv::LocalSymbols collectLocalSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      ++computed;
      if (document.parseResult.references->document.load() != nullptr) ++bound;
      return DefaultScopeComputation::collectLocalSymbols(document, token);
    }
  };
  const Scopes* scopes = nullptr;
  World world([&](cursiv::CoreServices& language) {
    scopes = &install<Scopes>(language.scopeComputation, language);
  });
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  cursiv::Document* const set[] = {world.add("file:///a.ws", "datatype A\n"),
                                   world.add("file:///b.ws", "datatype B\n")};
  auto& builder = *world.shared.documentBuilder;
  bool refuse = true;
  const support::Listening listening(
      builder, {.documentPhase = [&](auto&, auto state) {
        if (state == cursiv::DocumentState::ComputedScopes &&
            std::exchange(refuse, false))
          throw ListenerFailure();
      }});
  CHECK(support::throws<ListenerFailure>(
      [&] { builder.build(set, cursiv::kNoCancel); }));
  builder.build(set, cursiv::kNoCancel);
  CHECK(scopes->computed == 3);
  CHECK(scopes->bound == 0);
  CHECK(set[1]->state.load() == cursiv::DocumentState::Validated);
}

// A record of what ran that cannot be kept publishes none of its diagnostics:
// the build that follows runs the categories again and says each finding once.
void a_refused_record_publishes_no_diagnostic() {
  struct RefusingBuilder final : cursiv::DefaultDocumentBuilder {
    using DefaultDocumentBuilder::DefaultDocumentBuilder;
    std::atomic<bool> refuse{true};
    void markAsCompleted(
        const cursiv::Document& document,
        std::span<const cursiv::ValidationCategory* const> ran) override {
      if (refuse.exchange(false)) throw std::bad_alloc();
      DefaultDocumentBuilder::markAsCompleted(document, ran);
    }
  };
  World world;
  world.shared.documentBuilder =
      std::make_unique<RefusingBuilder>(world.shared);
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  cursiv::Document* const set[] = {a};
  CHECK(support::throws<std::bad_alloc>(
      [&] { world.shared.documentBuilder->build(set, cursiv::kNoCancel); }));
  CHECK(a->diagnostics.empty());
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(a->diagnostics.size() == 1);
}

// A call cut short before its phases fails like one cut inside them. Waits
// begun before and after it both learn the state will not come; one cut for the
// next write is no failure.
void a_failed_update_listener_answers_the_waiters(bool update) {
  using namespace std::chrono_literals;
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  const std::string_view changed[] = {"file:///a.ws"};
  const auto run = [&] {
    lock.write([&](const cursiv::CancellationToken& token) {
      if (update)
        builder.update(changed, {}, token);
      else
        builder.build({&a, 1}, token);
    });
  };
  cursiv::CancellationTokenSource stop;
  std::vector<std::future<bool>> waits;
  const auto wait = [&] {
    waits.push_back(std::async(std::launch::async, [&] {
      return reaches(world.shared, cursiv::DocumentState::Validated,
                     stop.get_token());
    }));
    waits.push_back(std::async(std::launch::async, [&] {
      return reaches(world.shared, a->uri, cursiv::DocumentState::Validated,
                     stop.get_token());
    }));
  };
  const auto answers = [&](bool expected) {
    for (std::future<bool>& waiting : waits) {
      const bool answered = waiting.wait_for(5s) == std::future_status::ready;
      CHECK(answered);
      if (!answered) stop.request_stop();
      CHECK(waiting.get() == expected);
    }
    waits.clear();
  };

  wait();
  for (const std::future<bool>& waiting : waits)
    CHECK(waiting.wait_for(20ms) == std::future_status::timeout);
  {
    const support::Listening throwing(
        builder, {.update = [](auto, auto) { throw ListenerFailure(); }});
    CHECK(support::throws<ListenerFailure>(run));
  }
  wait();
  answers(false);

  {
    const support::Listening cancelling(
        builder, {.update = [&](auto, auto) { lock.cancelWrite(); }});
    run();
  }
  wait();
  for (const std::future<bool>& waiting : waits)
    CHECK(waiting.wait_for(20ms) == std::future_status::timeout);
  run();
  answers(true);
}

// A request reads the tree beside builds that never stop: none it is given is
// being dropped.
void a_request_reads_beside_a_running_build() {
  const World world;
  const std::string uri = "file:///live.ws";
  // One build first: the race is about a document that has a tree to lose.
  const auto* document =
      world.built(uri, "datatype String\nentity E { f : String }\n");
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;

  std::atomic<bool> stop{false};
  std::atomic<std::size_t> served{0};
  std::atomic<std::size_t> torn{0};

  std::jthread writer([&] {
    const std::string_view moved[] = {std::string_view(uri)};
    while (!stop.load())
      lock.write([&](const cursiv::CancellationToken& token) {
        builder.update(moved, {}, token);
      });
  });

  for (int round = 0; round < 400; ++round) {
    lock.readAt(
        uri, cursiv::DocumentState::Parsed,
        [&](const cursiv::Document& read) {
          const cursiv::Cst& cst = read.parseResult.cst();
          if (cst.size() == 0 || cst.text(cst.entryRoot()).empty()) ++torn;
          return ++served;
        },
        cursiv::kNoCancel);
  }
  stop = true;
  writer.join();

  CHECK(torn.load() == 0);
  CHECK(served.load() == 400);
}

// The other half of the race the CST test above does not reach: two linked
// documents, and a reader that goes through the index instead of one
// document's own tree.
void a_request_reads_the_index_beside_a_running_build() {
  const World world;
  world.built("file:///shared.ws", "datatype Shared\n");
  const auto* user =
      world.built("file:///user.ws", "entity E { f : Shared }\n");
  CHECK(user->state.load() == cursiv::DocumentState::Validated);
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::IndexManager& index = *world.shared.indexManager;

  std::atomic<bool> stop{false};
  std::atomic<std::size_t> served{0};
  std::atomic<std::size_t> torn{0};

  std::jthread writer([&] {
    const std::string_view changed[] = {"file:///shared.ws"};
    while (!stop.load())
      lock.write([&](const cursiv::CancellationToken& token) {
        builder.update(changed, {}, token);
      });
  });

  for (int round = 0; round < 400; ++round) {
    lock.readAt(
        cursiv::DocumentState::IndexedContent,
        [&] {
          (void)index.visitElements(nullptr, {},
                                    [&](const cursiv::AstNodeDescription& d) {
                                      if (d.name.empty()) ++torn;
                                      return true;
                                    });
          return ++served;
        },
        cursiv::kNoCancel);
  }
  stop = true;
  writer.join();

  CHECK(torn.load() == 0);
  CHECK(served.load() == 400);
}

// These two cut the build from inside one service call, once: the cancellation
// arrives where a body has done half its work.
struct CancelOnceReferences final
    : cursiv::DefaultReferenceDescriptionProvider {
  using DefaultReferenceDescriptionProvider::
      DefaultReferenceDescriptionProvider;
  mutable cursiv::CancellationTokenSource source;
  mutable std::atomic<bool> fired{false};
  cursiv::ReferenceDescriptions createDescriptions(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    if (!fired.exchange(true)) {
      source.request_stop();
      throw cursiv::OperationCancelled();
    }
    return DefaultReferenceDescriptionProvider::createDescriptions(document,
                                                                   token);
  }
};

struct CancelOnceScopes final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;
  mutable cursiv::CancellationTokenSource source;
  mutable std::atomic<bool> fired{false};
  std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    if (!fired.exchange(true)) {
      source.request_stop();
      throw cursiv::OperationCancelled();
    }
    return DefaultScopeComputation::collectExportedSymbols(document, token);
  }
};

// Linked, then cut before its references were indexed: a state the document
// cannot keep, or the next build would skip the link and index nothing.
void a_build_cut_after_linking_relinks_next_time() {
  cursiv::CancellationToken cut;
  const World world([&](cursiv::CoreServices& language) {
    cut = install<CancelOnceReferences>(language.referenceDescriptionProvider,
                                        language)
              .source.get_token();
  });
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  auto& builder = *world.shared.documentBuilder;
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build({&a, 1}, cut); }));
  CHECK(a->state.load() < cursiv::DocumentState::Linked);

  builder.build({&a, 1}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(a->hasLinkingErrors());
  CHECK(!a->diagnostics.empty());
}

void a_reference_index_failure_keeps_the_completed_link() {
  using enum cursiv::DocumentState;
  struct Provider final : cursiv::DefaultReferenceDescriptionProvider {
    using DefaultReferenceDescriptionProvider::
        DefaultReferenceDescriptionProvider;
    mutable std::atomic<bool> refuse{true};
    cursiv::ReferenceDescriptions createDescriptions(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      if (document.textDocument().getText().starts_with("entity Bug") &&
          refuse.exchange(false))
        throw 1;
      return DefaultReferenceDescriptionProvider::createDescriptions(document,
                                                                     token);
    }
  };
  World world([](cursiv::CoreServices& language) {
    language.referenceDescriptionProvider =
        std::make_unique<Provider>(language);
  });
  const auto docs = world.built({{"file:///target.ws", "datatype T"},
                                 {"file:///use.ws", "entity Bug { f : T }"}});
  auto& use = *docs[1];
  auto& builder = *world.shared.documentBuilder;
  CHECK(docs[0]->state == Validated && use.state == Linked);
  CHECK(referenced_type(use) != nullptr);
  CHECK(!reaches(world.shared, use.uri, IndexedReferences));
  CHECK(reaches(world.shared, Validated));
  CHECK(use.diagnostics.size() == 1 &&
        use.diagnostics[0].message ==
            "Collecting references failed: unknown exception");

  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(use.buildFailed);
  builder.build({&docs[1], 1}, cursiv::kNoCancel);
  CHECK(use.state == Validated && use.diagnostics.empty());
  CHECK(world.shared.indexManager->affectedDocuments({docs[0]->id})
            .contains(use.id));
}

void a_build_retries_a_service_that_failed_before_cancellation() {
  struct FailOnce final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    mutable bool fail = true;
    std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      if (std::exchange(fail, false)) throw std::runtime_error("exports");
      return DefaultScopeComputation::collectExportedSymbols(document, token);
    }
  };
  const World world([](cursiv::CoreServices& language) {
    language.scopeComputation = std::make_unique<FailOnce>(language);
  });
  auto& builder = *world.shared.documentBuilder;
  auto* a = world.add("file:///a.ws", "datatype A");
  build_stopped_after(cursiv::DocumentState::IndexedContent, builder, {&a, 1});
  CHECK(a->buildFailed && a->state == cursiv::DocumentState::Parsed);
  builder.build({&a, 1}, cursiv::kNoCancel);
  CHECK(!a->buildFailed && a->diagnostics.empty());
  CHECK(a->state == cursiv::DocumentState::Validated);
}

// `b` stopped before its links, and a read through it failed for want of the
// scopes of `c`: once those are there, a build asks the reference of `b` again.
void a_build_asks_again_what_missing_scopes_left_unanswered() {
  struct Chasing final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo& context,
        std::string_view name) const override {
      const auto* const found =
          DefaultScopeProvider::getScopeEntry(context, name);
      if (found == nullptr) return nullptr;
      const auto* const entity =
          cursiv::ast_cast<const ws::ast::Entity>(found->node);
      return entity == nullptr || entity->superType.refText.empty() ||
                     entity->superType.get() != nullptr
                 ? found
                 : nullptr;
    }
  };
  struct Faulty final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    bool fail = true;
    cursiv::LocalSymbols collectLocalSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      if (fail && document.uri == "file:///c.ws")
        throw std::runtime_error("no scopes");
      return DefaultScopeComputation::collectLocalSymbols(document, token);
    }
  };
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  world.ws->scopeProvider = std::make_unique<Chasing>(*world.ws);
  auto& faulty = install<Faulty>(world.ws->scopeComputation, *world.ws);
  auto& builder = *world.shared.documentBuilder;
  auto* first = world.add("file:///first.ws", "entity A extends B { }");
  auto* second = world.add("file:///second.ws", "entity A2 extends B { }");
  auto* b = world.add("file:///b.ws", "entity B extends C { }");
  auto* c = world.add("file:///c.ws", "entity C extends D { } entity D { }");
  cursiv::Document* const documents[] = {first, second, b, c};
  build_stopped_after(cursiv::DocumentState::ComputedScopes, builder,
                      documents);
  (void)world.add("file:///unbuilt.ws", "entity U { }");
  builder.build({&first, 1}, cursiv::kNoCancel);
  CHECK(first->hasLinkingErrors());

  faulty.fail = false;
  builder.build({&c, 1}, cursiv::kNoCancel);
  builder.build({&second, 1}, cursiv::kNoCancel);
  CHECK(!second->hasLinkingErrors() && second->diagnostics.empty());
}

void a_reset_to_computed_scopes_keeps_lazy_resolution() {
  const World world;
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  world.built("file:///target.ws", "datatype T");
  auto* consumer = world.built("file:///use.ws", "entity E { f : T }");
  const auto* original = referenced_type(*consumer);
  CHECK(original != nullptr);
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*consumer, cursiv::DocumentState::ComputedScopes);
  });
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  lock.read([&] { CHECK(referenced_type(*consumer) == original); },
            cursiv::kNoCancel);
}

// A tree that stays is unlinked; one that goes is not: its resolutions go with
// it.
void only_a_kept_tree_is_unlinked() {
  struct Counting final : cursiv::DefaultLinker {
    using DefaultLinker::DefaultLinker;
    mutable int unlinked = 0;
    bool fails = false;
    void unlink(cursiv::Document& document) const override {
      if (fails) throw std::runtime_error("unlink");
      ++unlinked;
      DefaultLinker::unlink(document);
    }
  };
  Counting* linker = nullptr;
  const World world([&](cursiv::CoreServices& language) {
    linker = &install<Counting>(language.linker, language);
  });
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* document = world.built("file:///a.ws", "entity E { f : E }");
  auto* other = world.built("file:///o.ws", "datatype O");
  // A tree just parsed holds no link.
  CHECK(linker->unlinked == 0);
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*document, cursiv::DocumentState::ComputedScopes);
  });
  CHECK(linker->unlinked == 1);
  // A tree whose reset failed still holds its links, for the next one to drop.
  linker->fails = true;
  lock.write([&](const cursiv::CancellationToken&) {
    CHECK(support::throws<std::runtime_error>([&] {
      builder.resetToState(*document, cursiv::DocumentState::Parsed);
    }));
  });
  linker->fails = false;
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*other, cursiv::DocumentState::Changed);
  });
  CHECK(linker->unlinked == 2);
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*document, cursiv::DocumentState::Changed);
  });
  CHECK(linker->unlinked == 2);

  // A new tree beside a changed file holds none either; listeners are told.
  const auto* added = world.add("file:///b.ws", "entity F { f : F }");
  int resets = 0;
  const support::Listening listening(
      builder, {.reset = [&](const cursiv::Document& reset, auto) {
        if (&reset == added) ++resets;
      }});
  const std::string_view changed[] = {"file:///a.ws"};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.update(changed, {}, token);
  });
  CHECK(linker->unlinked == 2);
  CHECK(resets > 0);
}

// A tree that goes takes with it what points into it, by every path: a document
// that read it holds no pointer past it, and reads again.
template <class Drop>
void a_dropped_tree_lets_go_of_what_read_it(Drop drop) {
  const World world;
  auto& lock = *world.shared.workspaceLock;
  auto* target = world.built("file:///target.ws", "datatype T");
  const auto* consumer = world.built("file:///use.ws", "entity E { f : T }");
  // Broken, and it read nothing here: this is not its build.
  const auto* other =
      world.built("file:///other.ws", "entity O { f : Missing }");
  CHECK(referenced_type(*consumer) != nullptr);
  lock.write([&](const cursiv::CancellationToken&) { drop(world, *target); });
  CHECK(other->state.load() == cursiv::DocumentState::Validated);
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  if (consumer->state.load() != cursiv::DocumentState::ComputedScopes) return;
  lock.read([&] { CHECK(referenced_type(*consumer) == nullptr); },
            cursiv::kNoCancel);
}

void every_way_to_drop_a_tree_lets_go_of_it() {
  a_dropped_tree_lets_go_of_what_read_it(
      [](const World& world, cursiv::Document& target) {
        world.shared.documentBuilder->resetToState(
            target, cursiv::DocumentState::Changed);
      });
  a_dropped_tree_lets_go_of_what_read_it(
      [](const World& world, cursiv::Document& target) {
        world.shared.documentFactory->attachTextDocument(
            target, cursiv::TextDocument::create(target.uri, "workspace", 2,
                                                 "datatype Other"));
      });
  a_dropped_tree_lets_go_of_what_read_it(
      [](const World& world, cursiv::Document& target) {
        world.shared.documentFactory->update(target, cursiv::kNoCancel);
      });
}

void a_build_from_linked_reindexes_its_resolutions(bool changedTarget) {
  const World world;
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  const auto* target = world.built("file:///target.ws", "datatype T");
  auto* consumer = world.built("file:///use.ws", "entity E { f : T }");
  const auto* original = referenced_type(*consumer);
  CHECK(original != nullptr);
  if (original == nullptr) return;
  const auto targetSymbol = original->cstNodeId;
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*consumer, cursiv::DocumentState::Linked);
  });
  CHECK(consumer->state.load() == cursiv::DocumentState::Linked);
  CHECK(referenced_type(*consumer) == original);
  if (changedTarget) {
    const std::string_view changed[] = {"file:///target.ws"};
    lock.write([&](const cursiv::CancellationToken&) {
      builder.update(changed, {}, stopped_token());
    });
    CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
    lock.write([&](const cursiv::CancellationToken& token) {
      builder.update({}, {}, token);
    });
  }
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build({&consumer, 1}, token);
  });
  std::size_t edges = 0;
  (void)world.shared.indexManager->visitReferences(
      {target->id, targetSymbol}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription&) {
        ++edges;
        return true;
      });
  CHECK(edges == 1);
  CHECK(consumer->state.load() == cursiv::DocumentState::Validated);
}

void an_update_drops_unindexed_resolutions(cursiv::DocumentState stopAfter,
                                           bool deleted) {
  World world;
  auto& disk = install<cursiv::MemoryFileSystemProvider>(
      world.shared.fileSystemProvider);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* target = world.built("file:///target.ws", "datatype T");
  auto* consumer = world.add("file:///use.ws", "entity E { f : T }");
  const auto* root = consumer->parseResult.value;
  const auto revision = consumer->buildRevision;
  cursiv::CancellationTokenSource cut;
  {
    const support::Listening listening(
        builder, {.documentPhase = [&](auto& document, auto state) {
          if (&document == consumer && state == stopAfter) cut.request_stop();
        }});
    lock.write([&](const cursiv::CancellationToken&) {
      CHECK(support::throws<cursiv::OperationCancelled>([&] {
        builder.build({&consumer, 1}, cut.get_token(), {false, {}});
      }));
    });
  }
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  const cursiv::AstNode* original = nullptr;
  lock.read([&] { original = referenced_type(*consumer); }, cursiv::kNoCancel);
  CHECK(original != nullptr && original->getDocument() == target);
  CHECK(!consumer->hasLinkingErrors());

  lock.write([&](const cursiv::CancellationToken&) {
    builder.update({}, {}, cut.get_token());
  });
  CHECK(referenced_type(*consumer) == original);

  disk.addFile("file:///target.ws", "datatype Other");
  {
    cursiv::CancellationTokenSource cutUpdate;
    bool cleared = false;
    const support::Listening listening(builder, {.update = [&](auto, auto) {
                                         cleared = referenced_type(*consumer) ==
                                                   nullptr;
                                         cutUpdate.request_stop();
                                       }});
    const std::string_view moved[] = {"file:///target.ws"};
    lock.write([&](const cursiv::CancellationToken&) {
      CHECK(support::throws<cursiv::OperationCancelled>([&] {
        if (deleted)
          builder.update({}, moved, cutUpdate.get_token());
        else
          builder.update(moved, {}, cutUpdate.get_token());
      }));
    });
    CHECK(cleared);
  }
  CHECK(consumer->parseResult.value == root);
  CHECK(consumer->buildRevision == revision);
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  lock.read([&] { CHECK(referenced_type(*consumer) == nullptr); },
            cursiv::kNoCancel);
  CHECK(world.shared.documents->hasDocument("file:///target.ws") != deleted);

  if (!deleted)
    lock.write([&](const cursiv::CancellationToken& token) {
      builder.build({&target, 1}, token);
    });
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build({&consumer, 1}, token, {false, {}});
  });
  CHECK(consumer->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(consumer->hasLinkingErrors());
  CHECK(consumer->diagnostics.empty());
}

// An update cut short is cut before anything moved or after everything did:
// a subscriber told of the change finds the store already saying it.
void a_cut_update_leaves_no_half_reset() {
  const World world;
  const auto& store = *world.shared.documents;
  auto& builder = *world.shared.documentBuilder;
  const auto* a = world.built("file:///a.ws", "datatype A\n");
  const auto* b = world.built("file:///b.ws", "entity E { f : A }\n");
  world.built("file:///c.ws", "datatype C\n");
  CHECK(!b->hasLinkingErrors());

  int calls = 0;
  const support::Listening listening(
      builder, {.update = [&](auto changed, auto deleted) {
        ++calls;
        CHECK(deleted.size() == 1 && !store.hasDocument(deleted[0]));
        CHECK(changed.size() == 1 && store.getDocument(changed[0]).get() == a);
        CHECK(a->state.load() == cursiv::DocumentState::Changed);
      }});
  const std::string_view changed[] = {"file:///a.ws"};
  const std::string_view deleted[] = {"file:///c.ws"};
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.update(changed, deleted, stopped_token()); }));
  CHECK(calls == 1);
  CHECK(a->state.load() == cursiv::DocumentState::Changed);
  CHECK(b->state.load() < cursiv::DocumentState::Validated);
  CHECK(!store.hasDocument("file:///c.ws"));
}

// An update cut before its build takes the workspace state down with its
// documents: a read of them is for the write that cut it, never left empty.
void a_cut_update_takes_the_workspace_state_down() {
  using namespace std::chrono_literals;
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.built("file:///a.ws", "datatype A\n");

  const std::string_view changed[] = {"file:///a.ws"};
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  lock.write([&](const cursiv::CancellationToken& token) {
    lock.cancelWrite();
    builder.update(changed, {}, token);
  });
  CHECK(a->state.load() == cursiv::DocumentState::Changed);
  CHECK(lock.publishedState() == cursiv::DocumentState::Changed);
  auto onA = std::async(std::launch::async, [&] {
    return reaches(world.shared, a->uri, cursiv::DocumentState::Linked);
  });
  auto onAll = std::async(std::launch::async, [&] {
    return reaches(world.shared, cursiv::DocumentState::Linked);
  });
  CHECK(onA.wait_for(20ms) == std::future_status::timeout);
  CHECK(onAll.wait_for(0ms) == std::future_status::timeout);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(onA.get());
  CHECK(onAll.get());

  // A build cut before its own phases does the same.
  const support::Listening listening(
      builder, {.update = [](auto, auto) { throw ListenerFailure(); }});
  CHECK(support::throws<ListenerFailure>(
      [&] { builder.build({&a, 1}, cursiv::kNoCancel); }));
  CHECK(lock.publishedState() == cursiv::DocumentState::Changed);
}

// A document parsed by one attempt and indexed by the next crossed `Parsed`
// once, and receives it once.
void a_state_reached_once_is_reported_once() {
  cursiv::CancellationToken cut;
  const World world([&](cursiv::CoreServices& language) {
    cut = install<CancelOnceScopes>(language.scopeComputation, language)
              .source.get_token();
  });
  auto& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  builder.resetToState(*a, cursiv::DocumentState::Changed);
  PhaseLog log(builder);
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build({&a, 1}, cut); }));
  CHECK(a->state.load() == cursiv::DocumentState::Parsed);
  builder.build({&a, 1}, cursiv::kNoCancel);
  CHECK(log.count(a->id, cursiv::DocumentState::Parsed) == 1);
  CHECK(log.of(a->id).back() == cursiv::DocumentState::Validated);
}

// The same URI takes the same id back: an unfinished request of the dead
// document must not be what the reborn one is built with.
void a_deleted_documents_request_dies_with_it() {
  const World world;
  // Read before the delete: the store frees the document.
  const auto wasId = add_interrupted(world)->id;
  const std::string_view gone[] = {"file:///a.ws"};
  world.shared.documentBuilder->update({}, gone, cursiv::kNoCancel);
  CHECK(!world.shared.documents->hasDocument(gone[0]));

  const auto* again = world.built(gone[0], "entity E { f : Missing }\n");
  CHECK(again->id == wasId);
  CHECK(!again->diagnostics.empty());
}

// Back to `Parsed` is back below the content index.
void a_reset_to_parsed_takes_the_exports_down() {
  const World world;
  auto* a = world.built("file:///a.ws", "datatype A\n");
  const auto exported = [&] {
    std::size_t count = 0;
    const cursiv::DocumentId only[] = {a->id};
    (void)world.shared.indexManager->visitElements(
        nullptr, only, [&](const cursiv::AstNodeDescription&) {
          ++count;
          return true;
        });
    return count;
  };
  CHECK(exported() > 0);
  world.shared.documentBuilder->resetToState(*a, cursiv::DocumentState::Parsed);
  CHECK(a->state.load() == cursiv::DocumentState::Parsed);
  CHECK(exported() == 0);
}

// A walk over some documents sees their exports alone, each document once,
// in URI order whatever order they are asked in.
void a_walk_over_some_documents_sees_those_alone() {
  const World world;
  const auto* b = world.built("file:///b.ws", "datatype B\n");
  const auto* a = world.built("file:///a.ws", "datatype A\n");
  const auto* c = world.built("file:///c.ws", "datatype C\n");
  const auto names = [&](std::span<const cursiv::DocumentId> asked) {
    std::vector<std::string_view> found;
    (void)world.shared.indexManager->visitElements(
        nullptr, asked, [&](const cursiv::AstNodeDescription& d) {
          found.push_back(d.name);
          return true;
        });
    return found;
  };
  const cursiv::DocumentId twice[] = {c->id, a->id, c->id};
  CHECK(names(twice) == (std::vector<std::string_view>{"A", "C"}));
  const cursiv::DocumentId one[] = {b->id};
  CHECK(names(one) == (std::vector<std::string_view>{"B"}));
}

void scopes_describe_only_names_supplied_by_the_language() {
  struct Names final : cursiv::DefaultNameProvider {
    using DefaultNameProvider::DefaultNameProvider;
    std::optional<std::string_view> getName(
        const cursiv::AstNode& node) const override {
      if (cursiv::ast_cast<ws::ast::Workspace>(&node)) return "Synthetic";
      if (cursiv::ast_cast<ws::ast::Entity>(&node)) return "";
      return std::nullopt;
    }
  };
  World world([](cursiv::CoreServices& ws) {
    ws.nameProvider = std::make_unique<Names>(ws);
    ws.scopeComputation = std::make_unique<cursiv::DefaultScopeComputation>(ws);
  });
  const auto* d = world.built("file:///names.ws", "datatype T entity E {}");
  CHECK(d->localSymbols.empty());
  const auto exports =
      world.ws->scopeComputation->collectExportedSymbols(*d, cursiv::kNoCancel);
  CHECK(exports.size() == 1);
  CHECK(exports.front().name == "Synthetic");
  auto& root = *d->parseResult.value;
  CHECK(exports.front().node == &root);
}

// A scope computation that collects its whole table itself.
struct PlainScopes final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;
  [[nodiscard]] cursiv::LocalSymbols collectLocalSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken&) const override {
    cursiv::LocalSymbols::Builder symbols;
    for (cursiv::AstNode* const node : document.parseResult.nodes())
      if (node->parent != nullptr)
        if (const auto name = services.nameProvider->getName(*node);
            name && !name->empty())
          symbols.add(node->parent,
                      cursiv::describe(*node, *name, document.id));
    return symbols.build();
  }
};

// Linking reads the table a language built itself.
void a_scope_table_is_readable_as_its_author_filled_it() {
  World world([](cursiv::CoreServices& ws) {
    ws.scopeComputation = std::make_unique<PlainScopes>(ws);
  });
  const cursiv::Document* const d = world.built(
      "file:///p.ws", "package p {\n datatype T\n entity E { f : T }\n}\n");
  const auto* const type = ct::findNode<ws::ast::DataType>(*d);
  CHECK(type != nullptr && referenced_type(*d) == type);
}

// Unlinking forgets what was resolved, not how to resolve: a reference read
// afterwards is resolved again.
void an_unlinked_reference_resolves_again() {
  const World world;
  const cursiv::Document* const d =
      world.built("file:///u.ws", "datatype T\nentity E { f : T }\n");
  const auto* const type = ct::findNode<ws::ast::DataType>(*d);
  CHECK(type != nullptr && referenced_type(*d) == type);
  world.ws->linker->unlink(
      *world.shared.documents->getDocument("file:///u.ws"));
  CHECK(referenced_type(*d) == type);
}

// A document the store does not hold has no identity to index under.
void a_document_outside_the_store_is_refused() {
  const World world;
  const std::shared_ptr<cursiv::Document> loose =
      world.shared.documentFactory->fromString("datatype A\n", "file:///l.ws",
                                               cursiv::kNoCancel);
  cursiv::Document* const set[] = {loose.get()};
  CHECK(support::throws<cursiv::DocumentStoreError>(
      [&] { world.shared.documentBuilder->build(set, cursiv::kNoCancel); }));
}

// A listener is told the name each document is known by, whatever spelling
// the caller used.
void an_update_names_documents_as_the_store_does() {
  const World world;
  (void)world.built("file:///n/a.ws", "datatype A\n");
  auto& builder = *world.shared.documentBuilder;
  std::vector<std::string> told;
  const support::Listening listening(
      builder, {.update = [&](auto changed, auto) {
        told.assign(changed.begin(), changed.end());
      }});
  const std::string_view twice[] = {"FILE:///n/a.ws", "file:///n/./a.ws"};
  builder.update(twice, {}, cursiv::kNoCancel);
  CHECK(told == std::vector<std::string>{"file:///n/a.ws"});
}

// A read asked between a write's reset and its build is for that build, never
// left empty: the workspace state goes down only as the build starts.
void a_read_met_by_a_reset_is_for_the_next_build() {
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const d = world.built("file:///d.ws", "datatype A\n");
  bool reached = false;
  std::thread reader;
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        builder.resetToState(*d, cursiv::DocumentState::Changed);
        reader = std::thread([&] {
          reached =
              reaches(world.shared, d->uri, cursiv::DocumentState::Linked);
        });
        // Time to ask before the build.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const std::string_view changed[] = {d->uri};
        builder.update(changed, {}, token);
      });
  reader.join();
  CHECK(reached);
}

// A read that sleeps keeps no document alive: a deletion frees it at once.
void a_waiting_read_keeps_no_document_alive() {
  const World world;
  constexpr std::string_view kGone = "file:///gone.ws";
  world.add(kGone, "datatype A\n");
  const std::weak_ptr<const cursiv::Document> kept =
      world.shared.documents->getDocument(kGone);
  bool reached = true;
  std::jthread reader([&] {
    reached = reaches(world.shared, kGone, cursiv::DocumentState::Linked);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        (void)world.shared.documents->deleteDocument(kGone);
        CHECK(kept.expired());
        world.shared.documentBuilder->update({}, {}, token);
      });
  reader.join();
  CHECK(!reached);
}

// A read cancelled as its document gets there does not run, whether it waited
// for it, found it ready or was asked inside a write.
void a_read_cancelled_as_its_document_is_ready_does_not_run() {
  // Stops the reader's token as that thread finds its document linked.
  struct Stopping final : cursiv::DefaultDocuments {
    using DefaultDocuments::DefaultDocuments;
    using DefaultDocuments::getDocument;
    std::atomic<std::thread::id> reader;
    mutable cursiv::CancellationTokenSource source;
    [[nodiscard]] std::shared_ptr<cursiv::Document> getDocument(
        cursiv::DocumentId id) const override {
      auto document = DefaultDocuments::getDocument(id);
      if (std::this_thread::get_id() == reader.load() && document != nullptr &&
          document->state.load() >= cursiv::DocumentState::Linked)
        source.request_stop();
      return document;
    }
  };
  enum class Read { Waits, Ready, InWrite };
  for (const auto how : {Read::Waits, Read::Ready, Read::InWrite}) {
    World world;
    auto& documents = install<Stopping>(world.shared.documents, world.shared);
    cursiv::Document* const d = world.add("file:///d.ws", "datatype A\n");
    const auto build = [&] {
      world.shared.documentBuilder->build({&d, 1}, cursiv::kNoCancel);
    };
    if (how != Read::Waits) build();
    bool ran = false;
    bool cancelled = false;
    const auto read = [&] {
      documents.reader = std::this_thread::get_id();
      cancelled = support::throws<cursiv::OperationCancelled>([&] {
        world.shared.workspaceLock->readAt(
            d->uri, cursiv::DocumentState::Linked,
            [&](const cursiv::Document&) { return ran = true; },
            documents.source.get_token());
      });
    };
    std::jthread reader([&] {
      if (how != Read::InWrite) return read();
      world.shared.workspaceLock->write(
          [&](const cursiv::CancellationToken&) { read(); });
    });
    if (how == Read::Waits) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      build();
    }
    reader.join();
    CHECK(cancelled && !ran);
  }
}

// An isolated build stays inside its write: no state is published, no read runs
// beside it, a failure answers no waiter, and the write may undo it.
void an_isolated_build_is_undone_by_its_write() {
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  cursiv::Document* const a = world.built("file:///a.ws", "datatype A\n");
  cursiv::Document* const e =
      world.built("file:///e.ws", "entity E { f : A }\n");
  int told = 0;
  int published = 0;
  bool fails = false;
  const support::Listening listening(builder,
                                     {.buildPhase = [&](auto reached, auto) {
                                       ++told;
                                       if (lock.publishedState() >= reached)
                                         ++published;
                                       if (fails) throw ListenerFailure();
                                     }});

  bool reached = false;
  std::thread waiter;
  lock.write([&](const cursiv::CancellationToken&) {
    const auto type = [&](std::string text) {
      world.shared.documentFactory->attachTextDocument(
          *a, cursiv::TextDocument::create(a->uri, {}, 1, std::move(text)));
      a->isOpen = true;
    };
    for (const bool failing : {false, true}) {
      type("datatype B\n");
      told = 0;
      fails = failing;
      const auto build = [&] {
        builder.build({&a, 1}, cursiv::kNoCancel, {.isolated = true});
      };
      if (failing) {
        CHECK(support::throws<ListenerFailure>(build));
      } else {
        build();
        CHECK(told > 1 && a->state == cursiv::DocumentState::Validated);
        CHECK(e->hasLinkingErrors());
      }
      CHECK(published == 0);
      CHECK(lock.publishedState() == cursiv::DocumentState::Changed);
      CHECK(!lock.readsAllowed());
      if (!waiter.joinable()) {
        waiter = std::thread([&] {
          reached = reaches(world.shared, cursiv::DocumentState::Validated);
        });
        // Time to wait before the build that fails.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    }
    fails = false;
    type("datatype A\n");
    const std::string_view changed[] = {a->uri};
    builder.update(changed, {}, cursiv::kNoCancel);
    CHECK(lock.readsAllowed());
  });
  waiter.join();
  CHECK(reached);
  CHECK(!e->hasLinkingErrors());
}

// Once its build has let reads in, a write resets nothing.
void a_reset_after_the_build_of_its_write_is_refused() {
  const World world;
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  cursiv::Document* const a = world.built("file:///a.ws", "datatype A\n");
  const auto resetRefused = [&] {
    return support::throws<std::logic_error>(
        [&] { builder.resetToState(*a, cursiv::DocumentState::Changed); });
  };
  lock.write([&](const cursiv::CancellationToken&) {
    const std::string_view changed[] = {a->uri};
    builder.update(changed, {}, cursiv::kNoCancel);
    CHECK(resetRefused());
  });

  // The refusal comes first: a document read beside the write keeps its links.
  cursiv::Document* const d =
      world.built("file:///d.ws", "entity E { f : A }\n");
  (void)world.add("file:///b.ws", "datatype B\n");
  int resets = 0;
  const support::Listening listening(
      builder, {.reset = [&](const cursiv::Document& document, auto) {
        if (&document == d) ++resets;
      }});
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*d, cursiv::DocumentState::ComputedScopes);
    builder.build({&a, 1}, cursiv::kNoCancel);
    CHECK(referenced_type(*d) != nullptr);
    resets = 0;
    CHECK(resetRefused());
    CHECK(resets == 0);
  });
}

// A write runs one build: a read the first one let in may hold any document.
void a_second_build_in_a_write_is_refused() {
  const World world(add_slow_check);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  cursiv::Document* a = world.add("file:///a.ws", "datatype A\n");
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build({&a, 1}, token, builder.updateBuildOptions());
    CHECK(support::throws<std::logic_error>(
        [&] { builder.build({&a, 1}, token); }));
    CHECK(support::throws<std::logic_error>(
        [&] { builder.update({}, {}, token); }));
    CHECK(a->diagnostics.empty());
    CHECK(lock.publishedState() == cursiv::DocumentState::Validated);
  });
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build({&a, 1}, token);
  });
  CHECK(a->diagnostics.size() == 1);
}

// A listener that gives up does not silence the one after it.
void every_listener_receives_each_state() {
  const World world;
  auto& builder = *world.shared.documentBuilder;
  const support::Listening givingUp(builder, {.documentPhase = [](auto&, auto) {
                                      throw cursiv::OperationCancelled();
                                    }});
  PhaseLog log(builder);
  const auto* a = world.built("file:///a.ws", "datatype A\n");
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(log.of(a->id).size() == cursiv::kDocumentStateCount - 2);
}

// A listener that throws silences none after it, so the cache still drops
// what the last links computed. The state is not told again.
void a_throwing_listener_silences_none_after_it() {
  using enum cursiv::DocumentState;
  World world;
  auto* target = world.built("file:///t.ws", "datatype T\n");
  auto* user = world.built("file:///u.ws", "entity E { f : T }\n");
  cursiv::Document* const both[] = {target, user};
  auto& builder = *world.shared.documentBuilder;
  bool fail = true;
  std::vector<cursiv::DocumentState> received;
  // Registered first, so the cache receives after it.
  const support::Listening failing(
      builder, {.documentPhase = [&](auto& document, auto reached) {
        if (&document != user) return;
        received.push_back(reached);
        if (reached == IndexedReferences && std::exchange(fail, false))
          throw ListenerFailure();
      }});
  const cursiv::DocumentCache<int> cache(world.shared, IndexedReferences);
  CHECK(cache.get(user->id, [] { return 1; }) == 1);
  builder.resetToState(*user, ComputedScopes);
  CHECK(support::throws<ListenerFailure>(
      [&] { builder.build(both, cursiv::kNoCancel); }));
  CHECK(!cache.get(user->id).has_value());
  CHECK((received == std::vector{Linked, IndexedReferences}));
  CHECK(user->state.load() == IndexedReferences);
  CHECK(reaches(world.shared, user->uri, IndexedReferences));

  received.clear();
  builder.build(both, cursiv::kNoCancel);
  CHECK((received == std::vector{Validated}));
  CHECK(user->state.load() == Validated);
}

// An update listener that throws silences none after it: the cache still
// drops the changed document's entries.
void an_update_listener_that_throws_silences_none_after_it() {
  World world;
  auto& disk = install<cursiv::MemoryFileSystemProvider>(
      world.shared.fileSystemProvider);
  disk.addFile("file:///a.ws", "datatype A\n");
  auto& builder = *world.shared.documentBuilder;
  const std::string_view changed[] = {"file:///a.ws"};
  builder.update(changed, {}, cursiv::kNoCancel);
  const auto a = world.shared.documents->getDocumentId("file:///a.ws");
  CHECK(a != cursiv::kNoDocument);
  const support::Listening throwing(
      builder, {.update = [](auto, auto) { throw ListenerFailure(); }});
  const cursiv::DocumentCache<int> cache(world.shared);
  CHECK(cache.get(a, [] { return 1; }) == 1);
  disk.addFile("file:///a.ws", "datatype B\n");
  CHECK(support::throws<ListenerFailure>(
      [&] { builder.update(changed, {}, cursiv::kNoCancel); }));
  CHECK(!cache.get(a).has_value());
}

void a_deleted_document_is_reported_even_if_a_reset_throws() {
  struct Index final : cursiv::DefaultIndexManager {
    using DefaultIndexManager::DefaultIndexManager;
    std::vector<cursiv::DocumentId> removed;
    bool remove(cursiv::DocumentId id) override {
      removed.push_back(id);
      return DefaultIndexManager::remove(id);
    }
  };
  World world;
  const auto& index = install<Index>(world.shared.indexManager, world.shared);
  const auto id = world.built("file:///old.ws", "datatype T")->id;
  auto& builder = *world.shared.documentBuilder;
  std::size_t removals = 0;
  const support::Listening listening(
      builder,
      {.update = [&](auto, auto deleted) { removals += deleted.size(); },
       .reset =
           [](const auto&, auto state) {
             if (state == cursiv::DocumentState::Changed)
               throw ListenerFailure();
           }});
  const std::string_view removed[] = {"file:///old.ws"};
  CHECK(support::throws<ListenerFailure>(
      [&] { builder.update({}, removed, cursiv::kNoCancel); }));
  CHECK(!world.shared.documents->hasDocument(removed[0]));
  CHECK(removals == 1);
  builder.update({}, removed, cursiv::kNoCancel);
  CHECK(removals == 1);
  CHECK(index.removed == std::vector{id});
}

void a_throwing_reset_finishes_the_whole_update() {
  using enum cursiv::DocumentState;
  struct Builder final : cursiv::DefaultDocumentBuilder {
    using DefaultDocumentBuilder::DefaultDocumentBuilder;
    void cleanUpDeleted(std::string_view uri) override {
      DefaultDocumentBuilder::cleanUpDeleted(uri);
      throw std::runtime_error("cleanup");
    }
  };
  World world;
  install<cursiv::MemoryFileSystemProvider>(world.shared.fileSystemProvider)
      .addFile("file:///new.ws", "datatype New");
  world.shared.documentBuilder = std::make_unique<Builder>(world.shared);
  const auto docs = world.built({{"file:///a.ws", "datatype T"},
                                 {"file:///b.ws", "entity B { f : T }"},
                                 {"file:///c.ws", "entity C { f : T }"},
                                 {"file:///d.ws", "entity D { f : T }"}});
  auto& builder = *world.shared.documentBuilder;
  const auto& store = *world.shared.documents;
  const auto* target = referenced_type(*docs[1]);
  CHECK(target != nullptr);
  if (target == nullptr) return;
  const auto symbol = target->cstNodeId;
  const std::string_view changed[] = {"file:///a.ws", "file:///b.ws",
                                      "file:///new.ws"};
  const std::string_view deleted[] = {"file:///c.ws", "file:///d.ws"};
  std::vector<std::string> seen, updated, removed;
  {
    const support::Listening throwing(
        builder,
        {.update =
             [&](auto changed, auto deleted) {
               updated.insert(updated.end(), changed.begin(), changed.end());
               removed.insert(removed.end(), deleted.begin(), deleted.end());
               throw std::runtime_error("update");
             },
         .reset =
             [&](const cursiv::Document& d, auto state) {
               if (state != Changed) return;
               for (const auto* other : docs)
                 CHECK(other->state == Changed && !other->hasAst());
               seen.push_back(d.uri);
               throw std::runtime_error(d.uri);
             }});
    try {
      builder.update(changed, deleted, cursiv::kNoCancel);
      CHECK(false);
    } catch (const std::runtime_error& error) {
      CHECK(error.what() == changed[0]);
    }
  }
  const std::vector<std::string> expected = {"file:///a.ws", "file:///b.ws",
                                             "file:///c.ws", "file:///d.ws"};
  CHECK(seen == expected);
  CHECK(std::ranges::equal(updated, changed));
  CHECK(std::ranges::equal(removed, deleted));
  CHECK(store.hasDocument("file:///new.ws"));
  CHECK(docs[0]->state == Changed && !docs[0]->hasAst());
  CHECK(docs[1]->state == Changed && !docs[1]->hasAst());
  for (const auto uri : deleted) CHECK(!store.hasDocument(uri));
  CHECK(world.shared.indexManager->visitReferences(
      {docs[0]->id, symbol}, cursiv::kNoCancel,
      [](const auto&) { return false; }));
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(docs[1]->state == Validated && referenced_type(*docs[1]) != nullptr);
}

// A listener that fails as a dependent is let go stops neither the other
// resets nor the deletion.
void a_throwing_reset_of_a_dependent_finishes_the_update() {
  using enum cursiv::DocumentState;
  const World world;
  const auto docs = world.built({{"file:///a.ws", "datatype T"},
                                 {"file:///b.ws", "entity B { f : T }"},
                                 {"file:///c.ws", "entity C { f : T }"}});
  auto& builder = *world.shared.documentBuilder;
  const std::string_view gone[] = {"file:///a.ws"};
  bool refuses = false;
  std::vector<std::string> removed;
  const support::Listening listening(
      builder, {.update =
                    [&](auto, auto deleted) {
                      removed.assign(deleted.begin(), deleted.end());
                    },
                .reset =
                    [&](const cursiv::Document& d, auto) {
                      if (refuses) throw std::runtime_error(d.uri);
                    }});
  const auto throws = [&](auto call) {
    refuses = true;
    CHECK(support::throws<std::runtime_error>(call));
    refuses = false;
  };
  const auto dependents = [&](auto state, bool broken) {
    for (const auto* d : {docs[1], docs[2]})
      CHECK(d->state == state && d->hasLinkingErrors() == broken);
  };

  throws([&] { builder.resetToState(*docs[0], Changed); });
  CHECK(docs[0]->state == Changed && !docs[0]->hasAst());
  dependents(ComputedScopes, false);
  builder.update({}, {}, cursiv::kNoCancel);
  dependents(Validated, false);

  throws([&] { builder.update({}, gone, cursiv::kNoCancel); });
  CHECK(std::ranges::equal(removed, gone));
  CHECK(!world.shared.documents->hasDocument(gone[0]));
  dependents(ComputedScopes, false);
  builder.update({}, {}, cursiv::kNoCancel);
  dependents(Validated, true);
}

// A build says what it touches, the way an update does.
void a_build_reports_what_it_builds() {
  const World world;
  std::vector<std::string> told;
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.update = [&](auto changed, auto deleted) {
        told.assign(changed.begin(), changed.end());
        CHECK(deleted.empty());
      }});
  world.built("file:///a.ws", "datatype A\n");
  CHECK(told == std::vector<std::string>{"file:///a.ws"});
}

// Built without validation is done until an update, which asks its own
// request of every document not yet validated.
void an_update_validates_what_was_built_without_validation() {
  const World world;
  auto& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  PhaseLog log(builder);
  builder.build({&a, 1}, cursiv::kNoCancel, {false, {}});
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(log.of(a->id).back() == cursiv::DocumentState::IndexedReferences);
  CHECK(!reaches(world.shared, a->uri, cursiv::DocumentState::Validated));
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
}

// Updates validate the built-in and fast categories by default; callers can
// override the update options.
void an_update_builds_with_the_update_options() {
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  CHECK(builder.updateBuildOptions().validation);
  CHECK((builder.updateBuildOptions().validationCategories ==
         std::vector<const cursiv::ValidationCategory*>{&cursiv::kBuiltIn,
                                                        &cursiv::kFast}));
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  const std::string_view changed[] = {"file:///a.ws"};
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(!a->diagnostics.empty());
  builder.updateBuildOptions() = cursiv::BuildOptions{false, {}};
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(a->diagnostics.empty());
}

// An update compares each document with what it asks now: a category added
// to its options runs on a document validated before.
void an_update_runs_a_category_added_to_its_options() {
  const World world(add_slow_check);
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  const cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  const std::string_view changed[] = {"file:///a.ws"};
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(a->diagnostics.empty());
  builder.updateBuildOptions().validationCategories.push_back(&cursiv::kSlow);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(a->diagnostics.size() == 1);
}

void an_update_rechecks_a_documents_policy_without_a_text_edit() {
  struct Project final : cursiv::DefaultDocumentBuilder {
    using DefaultDocumentBuilder::DefaultDocumentBuilder;
    const cursiv::Document* selected = nullptr;
    std::vector<const cursiv::ValidationCategory*>
    findMissingValidationCategories(
        const cursiv::Document& d, const cursiv::CoreServices& language,
        std::span<const cursiv::ValidationCategory* const> requested)
        const override {
      const cursiv::ValidationCategory* extra[] = {&cursiv::kSlow};
      if (&d == selected) requested = extra;
      return DefaultDocumentBuilder::findMissingValidationCategories(
          d, language, requested);
    }
  };
  World world;
  std::vector<cursiv::DocumentId> checked;
  world.ws->validationRegistry->registerAfterDocument(
      [&](const cursiv::Document& d, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken&) { checked.push_back(d.id); },
      &cursiv::kSlow);
  auto& project = install<Project>(world.shared.documentBuilder, world.shared);
  auto* a = world.add("file:///a.ws", "datatype A");
  world.add("file:///b.ws", "datatype B");
  project.update({}, {}, cursiv::kNoCancel);
  CHECK(checked.empty());
  project.selected = a;
  project.update({}, {}, cursiv::kNoCancel);
  project.update({}, {}, cursiv::kNoCancel);
  CHECK(checked == std::vector{a->id});
}

// A document held back from one phase waits there: no later phase takes it.
void a_deferred_phase_remains_pending() {
  using enum cursiv::DocumentState;
  struct Deferred final : cursiv::DefaultDocumentBuilder {
    using DefaultDocumentBuilder::DefaultDocumentBuilder;
    std::optional<cursiv::DocumentState> deferred;

    std::vector<cursiv::Document*> pending(
        std::span<cursiv::Document* const> all,
        cursiv::DocumentState end) const override {
      if (end == deferred) return {};
      return DefaultDocumentBuilder::pending(all, end);
    }
  };
  for (const auto [end, held] : {std::pair{ComputedScopes, Parsed},
                                 std::pair{IndexedReferences, ComputedScopes},
                                 std::pair{Validated, IndexedReferences}}) {
    World world;
    auto& b = install<Deferred>(world.shared.documentBuilder, world.shared);
    const auto* d = world.add("file:///a.ws", "entity E { f : Missing }");
    b.deferred = end;
    b.update({}, {}, cursiv::kNoCancel);
    CHECK(d->state == held && d->diagnostics.empty());
    b.deferred.reset();
    b.update({}, {}, cursiv::kNoCancel);
    CHECK(d->state == Validated && d->diagnostics.size() == 1);
  }
}

void updates_follow_the_registry_and_resume_narrow_requests() {
  World world;
  auto& builder = *world.shared.documentBuilder;
  builder.updateBuildOptions().validationCategories.clear();
  auto* first = world.add("file:///first.ws", "datatype A");
  builder.update({}, {}, cursiv::kNoCancel);
  int slow = 0;
  first->language->validationRegistry->registerAfterDocument(
      [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken&) { ++slow; },
      &cursiv::kSlow);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(slow == 1);
  auto* next = world.add("file:///next.ws", "datatype B");
  const cursiv::BuildOptions narrow{true, {&cursiv::kFast}};
  builder.build({&next, 1}, cursiv::kNoCancel, narrow);
  CHECK(slow == 1);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(slow == 2);
  builder.resetToState(*first, cursiv::DocumentState::IndexedReferences);
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build({&first, 1}, stopped_token(), narrow); }));
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(first->state == cursiv::DocumentState::Validated);
  CHECK(slow == 2);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(slow == 3);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(slow == 3);

  const std::string_view deleted[] = {"file:///first.ws", "file:///next.ws"};
  builder.update({}, deleted, cursiv::kNoCancel);
  world.shared.serviceRegistry.reset();
  cursiv::installDefaultSharedCoreServices(world.shared);
  builder.update({}, {}, cursiv::kNoCancel);
  world.ws = &support::add_workspace<cursiv::CoreServices>(world.shared);
  auto* replacement = world.add(deleted[0], "datatype Replacement");
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(replacement->state == cursiv::DocumentState::Validated);
}

// A build asks a validated document for what it asks now, whatever a build
// cut short left recorded: the category it lacks runs.
void a_build_runs_a_category_a_cut_build_did_not_ask() {
  World world(add_slow_check);
  // One thread, so `a` is validated before `b`, and the cut falls between.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const b = world.add("file:///b.ws", "datatype B\n");
  cursiv::CancellationTokenSource cut;
  const support::Listening listening(
      builder, {.documentPhase = [&](auto& document, auto state) {
        if (&document == a && state == cursiv::DocumentState::Validated)
          cut.request_stop();
      }});
  cursiv::Document* const both[] = {a, b};
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    builder.build(both, cut.get_token(), builder.updateBuildOptions());
  }));
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(a->diagnostics.empty());

  cursiv::BuildOptions wider = builder.updateBuildOptions();
  wider.validationCategories.push_back(&cursiv::kSlow);
  builder.build({&a, 1}, cursiv::kNoCancel, wider);
  CHECK(a->diagnostics.size() == 1);
}

// A cut build that asked for more leaves the checks it did not run to the next.
void a_relink_after_a_cut_wider_build_runs_every_check() {
  const World world(add_slow_check);
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : T g : Missing }\n");
  (void)world.add("file:///t.ws", "datatype T\n");
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(a->diagnostics.size() == 1);
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    builder.build({&a, 1}, support::stopped_token(),
                  {.validationCategories = {&cursiv::kSlow}});
  }));
  const std::string_view changed[] = {"file:///t.ws"};
  builder.update(changed, {}, cursiv::kNoCancel);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(a->diagnostics.size() == 2);
}

// The exports of `a.ws` cannot be computed.
struct FailingExports final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;
  std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    if (document.uri == "file:///a.ws") throw std::runtime_error("exports");
    return DefaultScopeComputation::collectExportedSymbols(document, token);
  }
};

void a_failed_document_is_told_once() {
  const World world([](cursiv::CoreServices& language) {
    support::install<FailingExports>(language.scopeComputation, language);
  });
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  (void)world.add("file:///b.ws", "datatype B\n");
  int told = 0;
  const cursiv::Subscription listening = builder.onDocumentBuildFailed(
      [&](const cursiv::Document& document) { told += &document == a; });
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(told == 1);
  const std::string_view changed[] = {"file:///b.ws"};
  builder.update(changed, {}, cursiv::kNoCancel);
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(told == 1);

  // Asking for its checks again does not take the failure back.
  builder.resetToState(*a, cursiv::DocumentState::IndexedReferences);
  CHECK(a->buildFailed && a->diagnostics.size() == 1);
}

void a_phase_listener_reads_at_the_state_it_hears() {
  const World world;
  (void)world.add("file:///a.ws", "datatype A\n");
  int heard = 0;
  int read = 0;
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.buildPhase = [&](cursiv::DocumentState reached, auto) {
        ++heard;
        read += world.shared.workspaceLock
                    ->readAt(
                        reached, [] { return 1; }, cursiv::kNoCancel)
                    .value_or(0);
      }});
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        world.shared.documentBuilder->update({}, {}, token);
      });
  CHECK(heard == 6 && read == 6);
}

// A category run later adds its diagnostics by start offset, after those
// already there at the same offset.
void a_later_category_adds_its_diagnostics_in_order() {
  using enum cursiv::DiagnosticSeverity;
  World world([](const cursiv::CoreServices& language) {
    language.validationRegistry->registerAfterDocument(
        [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
           const cursiv::CancellationToken&) {
          accept.diagnostic({0, 1}, Warning, "fast 0");
          accept.diagnostic({9, 10}, Warning, "fast 9");
        });
    language.validationRegistry->registerAfterDocument(
        [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
           const cursiv::CancellationToken&) {
          accept.diagnostic({9, 10}, Warning, "slow 9");
          accept.diagnostic({4, 5}, Warning, "slow 4");
          accept.diagnostic({0, 1}, Warning, "slow 0");
        },
        &cursiv::kSlow);
  });
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::BuildOptions options = builder.updateBuildOptions();
  builder.build({&a, 1}, cursiv::kNoCancel, options);
  CHECK(a->diagnostics.size() == 2);
  options.validationCategories.push_back(&cursiv::kSlow);
  builder.build({&a, 1}, cursiv::kNoCancel, options);

  std::vector<std::string> messages;
  for (const cursiv::Diagnostic& diagnostic : a->diagnostics)
    messages.push_back(diagnostic.message);
  CHECK(messages == std::vector<std::string>{"fast 0", "slow 0", "slow 4",
                                             "fast 9", "slow 9"});
}

// A file the store does not hold waits unparsed for the parse phase: the
// write that installs it parses nothing, so the parse runs in parallel and
// under the token. A cancelled update leaves it unparsed; the next parses it.
void a_new_file_waits_unparsed_for_the_parse_phase() {
  CountingParser* counter = nullptr;
  World world([&](cursiv::CoreServices& language) {
    counter =
        &install<CountingParser>(language.parser, std::move(language.parser));
  });
  world.shared.fileSystemProvider = std::make_unique<FakeFiles>();
  const std::string_view changed[] = {FakeFiles::kA};
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    world.shared.documentBuilder->update(changed, {}, stopped_token());
  }));
  const auto installed = world.shared.documents->getDocument(FakeFiles::kA);
  CHECK(installed != nullptr);
  CHECK(counter->calls.load() == 0);
  if (installed == nullptr) return;
  CHECK(installed->state.load() == cursiv::DocumentState::Changed);

  world.shared.documentBuilder->update({}, {}, cursiv::kNoCancel);
  CHECK(counter->calls.load() == 1);
  CHECK(installed->state.load() == cursiv::DocumentState::Validated);
  CHECK(installed->textDocument().getText() == "datatype String\n");
}

// A new text takes the index rows of the old one with it, by either path: they
// name the tree it replaces.
void a_new_text_leaves_no_row_of_the_old_tree() {
  const World world;
  const auto rows = [&] {
    std::size_t count = 0;
    (void)world.shared.indexManager->visitElements(
        nullptr, {}, [&](const cursiv::AstNodeDescription& row) {
          // Reads the bytes: under a sanitizer a row of a freed tree stops
          // here.
          count += row.name.empty() || row.name.front() != '\0' ? 1 : 0;
          return true;
        });
    return count;
  };
  auto* d = world.built("file:///rows.ws", "datatype Old\n");
  CHECK(rows() == 1);
  world.shared.documentFactory->attachTextDocument(
      *d, cursiv::TextDocument::create("file:///rows.ws", "workspace", 2,
                                       "datatype Fresh\n"));
  CHECK(rows() == 0);
  auto* e = world.built("file:///more.ws", "datatype More\n");
  CHECK(rows() == 1);
  world.shared.documentFactory->update(*e, cursiv::kNoCancel);
  CHECK(rows() == 0);
}

// A new file is read once, by the parse that needs it.
void a_new_file_is_read_once() {
  struct CountingFiles final : FakeFiles {
    mutable std::atomic<int> reads{0};
    std::string readFile(std::string_view uri) const override {
      ++reads;
      return FakeFiles::readFile(uri);
    }
  };
  World world;
  const auto& files = install<CountingFiles>(world.shared.fileSystemProvider);
  const std::string_view changed[] = {FakeFiles::kFolder};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(world.shared.documents->all().size() == 2);
  CHECK(files.reads.load() == 2);
}

// An update also tells the documents that joined the store by themselves, once:
// neither what is built nor what cannot be is told again.
void an_update_tells_the_documents_that_joined_the_store() {
  struct Failing final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      if (document.uri == "file:///b.ws") throw std::runtime_error("boom");
      return DefaultScopeComputation::collectExportedSymbols(document, token);
    }
  };
  World world([&](cursiv::CoreServices& language) {
    install<Failing>(language.scopeComputation, language);
  });
  auto& builder = *world.shared.documentBuilder;
  std::vector<std::string> told;
  const support::Listening listening(
      builder, {.update = [&](auto changed, auto) {
        told.insert(told.end(), changed.begin(), changed.end());
      }});
  world.add("file:///a.ws", "datatype A\n");
  world.add("file:///b.ws", "datatype B\n");
  builder.update({}, {}, cursiv::kNoCancel);
  std::ranges::sort(told);
  CHECK((told == std::vector<std::string>{"file:///a.ws", "file:///b.ws"}));
  told.clear();
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(told.empty());
}

// A new file that can no longer be read when the update reaches it stays empty
// and is reported, and the others are built.
void a_new_file_that_cannot_be_read_is_said_and_stays_empty() {
  World world;
  install<FakeFiles>(world.shared.fileSystemProvider).refused = FakeFiles::kB;
  const auto& log = support::capture_observations(world.shared);
  const std::string_view changed[] = {FakeFiles::kFolder};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);

  const auto a = world.shared.documents->getDocument(FakeFiles::kA);
  CHECK(a != nullptr && a->state.load() == cursiv::DocumentState::Validated);
  const auto b = world.shared.documents->getDocument(FakeFiles::kB);
  CHECK(b != nullptr && b->textDocument().getText().empty());
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code ==
            cursiv::ObservationCode::WorkspaceDocumentReadFailed &&
        log.seen[0].uri == FakeFiles::kB);
}

// A wait on one document is answered when that document reaches its state or
// fails, before its listeners and the rest of the phase: the open document,
// carried first, serves its requests while the workspace is still being built.
void a_document_wait_is_answered_at_its_own_state(bool failing) {
  using namespace std::chrono_literals;
  struct Failing final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      if (document.isOpen) throw std::runtime_error("boom");
      return DefaultScopeComputation::collectExportedSymbols(document, token);
    }
  };
  World world([&](cursiv::CoreServices& language) {
    if (failing) install<Failing>(language.scopeComputation, language);
  });
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  auto& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const b = world.add("file:///b.ws", "datatype B\n");
  a->isOpen = true;
  auto waiter = std::async(std::launch::async, [&] {
    return reaches(world.shared, a->uri, cursiv::DocumentState::IndexedContent);
  });
  CHECK(waiter.wait_for(20ms) == std::future_status::timeout);

  // Holds the phase until the wait on `a` is answered, five seconds at most: a
  // wait that sleeps to the phase's end is not answered here.
  bool answered = false;
  const support::Listening listening(
      builder, {.documentPhase = [&](auto& document, auto reached) {
        if (&document == (failing ? b : a) &&
            reached == cursiv::DocumentState::IndexedContent)
          answered = waiter.wait_for(5s) == std::future_status::ready;
      }});
  cursiv::Document* const set[] = {b, a};
  builder.build(set, cursiv::kNoCancel);
  CHECK(answered);
  CHECK(waiter.get() == !failing);
}

#if !defined(NDEBUG) && !defined(__wasi__) && !defined(_WIN32)
// Loads a file into the store from the linking phase: what the store's
// contract forbids.
struct LoadingScope final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  const cursiv::AstNodeDescription* getScopeEntry(
      const cursiv::ReferenceInfo& context,
      std::string_view name) const override {
    (void)services.shared().documents->getOrCreateDocument(
        "file:///lib/" + std::string(name) + ".ws", cursiv::kNoCancel);
    return DefaultScopeProvider::getScopeEntry(context, name);
  }
};

// The store is changed from a write, before its build; a phase that does it
// races every worker and reader beside it, and a
// debug build stops it. Run in a child, the abort being the verdict.
void the_store_refuses_a_load_from_a_build_phase() {
  const pid_t child = fork();
  if (child == 0) {
    // The abort is expected: no core for it.
    const rlimit none{0, 0};
    (void)setrlimit(RLIMIT_CORE, &none);
    (void)std::freopen("/dev/null", "w", stderr);
    const World world([](cursiv::CoreServices& language) {
      language.scopeProvider = std::make_unique<LoadingScope>(language);
    });
    cursiv::Document* const set[] = {
        world.add("file:///u.ws", "entity E { f : L }\n")};
    world.shared.workspaceLock->write([&](const cursiv::CancellationToken& t) {
      world.shared.documentBuilder->build(set, t);
    });
    std::_Exit(0);
  }
  int status = 0;
  (void)waitpid(child, &status, 0);
  CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
}
#endif

}  // namespace

int main() {
  a_default_workspace_build_uses_its_workers();
  exported_symbols_are_collected_in_parallel();
  a_build_phase_listener_reads_after_homonym_invalidation();
  concurrent_linking_waits_for_a_candidates_own_reference();
  a_wait_follows_a_document_made_again();
  a_document_wait_is_answered_at_its_own_state(false);
  a_document_wait_is_answered_at_its_own_state(true);
  a_wait_can_precede_the_first_build();
  a_failed_update_listener_answers_the_waiters(false);
  a_failed_update_listener_answers_the_waiters(true);
  a_request_reads_beside_a_running_build();
  a_request_reads_the_index_beside_a_running_build();
  a_cut_update_takes_the_workspace_state_down();
  exports_keep_uri_order(false);
  exports_keep_uri_order(true);
  a_build_drops_a_resolution_no_index_protects();
  an_update_honors_an_overridden_affected_check();
  an_update_honors_an_overridden_relink_check();
  a_relinked_document_keeps_its_scopes();
  a_document_keeps_text_from_its_parts();
  a_new_homonym_retargets_without_reparsing(false, false);
  a_new_homonym_retargets_without_reparsing(true, false);
  a_new_homonym_retargets_without_reparsing(false, true);
  a_new_homonym_retargets_without_reparsing(true, true);
  cancelling_after_an_export_does_not_leave_stale_links(false);
  cancelling_after_an_export_does_not_leave_stale_links(true);
  a_reset_to_computed_scopes_keeps_lazy_resolution();
  only_a_kept_tree_is_unlinked();
  every_way_to_drop_a_tree_lets_go_of_it();
  a_build_from_linked_reindexes_its_resolutions(false);
  a_build_from_linked_reindexes_its_resolutions(true);
  an_update_drops_unindexed_resolutions(cursiv::DocumentState::ComputedScopes,
                                        false);
  an_update_drops_unindexed_resolutions(cursiv::DocumentState::ComputedScopes,
                                        true);
  an_update_drops_unindexed_resolutions(cursiv::DocumentState::Linked, false);
  an_update_drops_unindexed_resolutions(cursiv::DocumentState::Linked, true);
  a_listener_failing_in_the_content_phase_is_repaired_by_the_next_update(
      cursiv::DocumentState::Parsed);
  a_listener_failing_in_the_content_phase_is_repaired_by_the_next_update(
      cursiv::DocumentState::IndexedContent);
  a_listener_that_always_throws_fails_only_its_build();
  a_subscription_ends_with_its_last_copy();
  a_listener_receives_a_document_s_states_in_order();
  the_build_after_a_failed_publication_finishes_it();
  references_to_a_later_document_can_resolve_lazily();
  a_reference_read_while_scoping_is_read_again();
  factory_then_build_parses_once();
  a_new_file_and_a_recreated_file_are_parsed_once();
  a_build_runs_every_phase();
  the_states_are_reported_in_order();
  what_does_not_resolve_is_said();
  a_reset_forgets_what_was_derived();
  building_an_edited_target_reindexes_its_users();
  a_targeted_build_waits_for_an_unindexed_target();
  a_targeted_resume_scopes_the_exports_it_can_read();
  a_stale_reset_preserves_the_new_document();
  a_folder_update_stays_within_its_authority();
  a_deleted_document_takes_none_under_it();
  an_update_rebuilds_what_aimed_at_the_change();
  an_update_clears_the_incoming_edge_before_deleting_its_target();
  a_document_made_again_is_validated_again();
  a_relinked_document_takes_the_updates_request();
  a_reset_forgets_an_interrupted_request();
  a_document_sent_down_by_a_listener_keeps_the_builds_request();
  an_update_without_a_document_retries_nothing();
  an_update_retries_names_for_a_new_document(false);
  an_update_retries_names_for_a_new_document(true);
  retrying_a_missing_name_keeps_unfinished_validation();
  an_update_finishes_an_interrupted_request();
  an_update_builds_every_document_not_done();
  a_replaced_target_relinks_without_a_visit_of_the_store();
  a_new_file_waits_unparsed_for_the_parse_phase();
  a_new_text_leaves_no_row_of_the_old_tree();
  a_new_file_is_read_once();
  an_update_tells_the_documents_that_joined_the_store();
  a_new_file_that_cannot_be_read_is_said_and_stays_empty();
#if !defined(NDEBUG) && !defined(__wasi__) && !defined(_WIN32)
  the_store_refuses_a_load_from_a_build_phase();
#endif
  every_document_is_reported_on_its_own();
  the_scopes_are_barred_before_the_first_link();
  the_exports_are_announced_before_the_scopes();
  a_changed_folder_takes_its_documents_down();
  a_build_replaces_an_interrupted_request();
  a_duplicate_in_the_set_builds_once();
  a_read_at_a_state_answers_all_its_outcomes();
  a_language_option_hook_may_read_the_builder();
  a_failed_build_answers_its_waiters();
  scopes_are_computed_while_no_reference_is_bound();
  a_refused_record_publishes_no_diagnostic();
  a_build_cut_after_linking_relinks_next_time();
  a_reference_index_failure_keeps_the_completed_link();
  a_build_retries_a_service_that_failed_before_cancellation();
  a_build_asks_again_what_missing_scopes_left_unanswered();
  a_cut_update_leaves_no_half_reset();
  a_state_reached_once_is_reported_once();
  a_deleted_documents_request_dies_with_it();
  a_reset_to_parsed_takes_the_exports_down();
  a_walk_over_some_documents_sees_those_alone();
  scopes_describe_only_names_supplied_by_the_language();
  a_scope_table_is_readable_as_its_author_filled_it();
  an_unlinked_reference_resolves_again();
  a_document_outside_the_store_is_refused();
  an_update_names_documents_as_the_store_does();
  a_read_met_by_a_reset_is_for_the_next_build();
  a_waiting_read_keeps_no_document_alive();
  a_read_cancelled_as_its_document_is_ready_does_not_run();
  an_isolated_build_is_undone_by_its_write();
  a_reset_after_the_build_of_its_write_is_refused();
  a_second_build_in_a_write_is_refused();
  every_listener_receives_each_state();
  a_throwing_listener_silences_none_after_it();
  an_update_listener_that_throws_silences_none_after_it();
  a_deleted_document_is_reported_even_if_a_reset_throws();
  a_throwing_reset_finishes_the_whole_update();
  a_throwing_reset_of_a_dependent_finishes_the_update();
  a_build_reports_what_it_builds();
  an_update_validates_what_was_built_without_validation();
  an_update_builds_with_the_update_options();
  an_update_runs_a_category_added_to_its_options();
  an_update_rechecks_a_documents_policy_without_a_text_edit();
  a_deferred_phase_remains_pending();
  updates_follow_the_registry_and_resume_narrow_requests();
  a_build_runs_a_category_a_cut_build_did_not_ask();
  a_relink_after_a_cut_wider_build_runs_every_check();
  a_failed_document_is_told_once();
  a_phase_listener_reads_at_the_state_it_hears();
  a_later_category_adds_its_diagnostics_in_order();
  return cursiv::test::report("DefaultDocumentBuilder_test");
}
