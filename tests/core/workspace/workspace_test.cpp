// The workspace: documents, their text and their factory, the file systems
// under them, the index and the local symbols, the build that carries a
// document through its states, and the scan that finds them.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <latch>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/DefaultLinker.hpp"
#include "cursiv/references/DefaultNameProvider.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/references/Linker.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/DefaultAstReflection.hpp"
#include "cursiv/syntax-tree/DefaultDocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/DocumentCache.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/utils/Utf8.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/AstNodeLocator.hpp"
#include "cursiv/workspace/DefaultAstNodeDescriptionProvider.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/DefaultIndexManager.hpp"
#include "cursiv/workspace/DefaultReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/EmptyFileSystemProvider.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/LocalFileSystemProvider.hpp"
#include "cursiv/workspace/LocalSymbols.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/core/references/WorkspaceScopeProvider.hpp"
#include "workspace/generated/Workspace/Module.hpp"

#if !defined(NDEBUG) && !defined(__wasi__) && !defined(_WIN32)
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#endif

// A path names the node it was taken from, and nothing else. The one trap is
// where a path starts: the AST root's container is the document, which holds it
// in no member of its own.
namespace ast_node_locator {

namespace {

struct World : support::CoreWorkspace {
  const cursiv::AstNodeLocator* locator = ws->astNodeLocator.get();

  [[nodiscard]] std::shared_ptr<cursiv::Document> build(
      std::string text) const {
    const std::shared_ptr<cursiv::Document> document =
        shared.documentFactory->fromString(std::move(text), "file:///l.ws",
                                           cursiv::kNoCancel);
    shared.documents->addDocument(document);
    cursiv::Document* const one[] = {document.get()};
    shared.documentBuilder->build(one, cursiv::kNoCancel);
    return document;
  }
};

// Every node of a real tree, written down and read back. Nesting matters: a
// path that reads back correctly at one level could still be wrong at the
// document-rooted step above it.
void a_path_reads_back_the_node_it_names() {
  const World world;
  const std::shared_ptr<cursiv::Document> document = world.build(
      "datatype String\npackage p {\n entity E { a: String\n b: String }\n}\n");

  int checked = 0;
  for (const cursiv::AstNode* const node : document->parseResult.nodes()) {
    const std::string path = world.locator->getAstNodePath(*node);
    if (path.empty()) continue;  // the root names itself by the empty path
    ++checked;
    CHECK(world.locator->getAstNode(*document->parseResult.value, path) ==
          node);
  }
  // A tree of five named nodes: the datatype, the package, the entity, and its
  // two features.
  CHECK(checked == 5);
}

// The root's path is empty, and that empty path reads back as the root.
void the_root_names_itself_by_nothing() {
  const World world;
  const std::shared_ptr<cursiv::Document> document =
      world.build("datatype String\n");
  cursiv::AstNode* const root = document->parseResult.value;

  CHECK(world.locator->getAstNodePath(*root).empty());
  CHECK(world.locator->getAstNode(*root, "") == root);
}

void a_detached_tree_keeps_its_paths() {
  const World world;
  const auto document = world.build("datatype String\n");
  auto* root = static_cast<ws::ast::Workspace*>(document->parseResult.value);
  root->parent = nullptr;
  CHECK(world.locator->getAstNodePath(*root).empty());
  CHECK(world.locator->getAstNodePath(*root->elements[0]) == "/elements@0");
  CHECK(world.locator->getAstNode(*root, "/elements@0") == root->elements[0]);
}

// A node its container does not hold has no path, and says so. Yielding an
// empty one would read back as the root: a wrong node, handed over in silence.
void an_unheld_node_refuses_to_have_a_path() {
  const World world;
  const std::shared_ptr<cursiv::Document> document =
      world.build("datatype String\n");

  ws::ast::DataType orphan;
  orphan.parent = document->parseResult.value;  // claims a container...
  // ...which holds it nowhere.
  CHECK(support::throws<std::invalid_argument>(
      [&] { (void)world.locator->getAstNodePath(orphan); }));
}

}  // namespace

void run() {
  a_path_reads_back_the_node_it_names();
  the_root_names_itself_by_nothing();
  a_detached_tree_keeps_its_paths();
  an_unheld_node_refuses_to_have_a_path();
}

}  // namespace ast_node_locator

// The build's states: four phases, each spread over the pool and reported once
// drained, and what a change takes back down first.
namespace document_builder {

namespace {

// Called on the calling thread, once per state the build publishes.
struct PhaseLog : cursiv::BuildPhaseListener {
  std::vector<cursiv::DocumentState> states;
  std::vector<std::size_t> counts;

  void onBuildPhase(cursiv::DocumentState reached,
                    std::span<cursiv::Document* const> built,
                    const cursiv::CancellationToken&) override {
    states.push_back(reached);
    counts.push_back(built.size());
  }
};

using World = support::CoreWorkspace;

void a_default_workspace_build_uses_its_workers() {
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  struct Together final : cursiv::DocumentPhaseListener {
    std::atomic<unsigned> entered{0};
    std::atomic<bool> overlapped{true};
    std::promise<void> both;
    std::shared_future<void> ready = both.get_future().share();

    void onDocumentPhase(cursiv::Document&, cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (reached != cursiv::DocumentState::Parsed) return;
      if (entered.fetch_add(1) == 1) both.set_value();
      // Two workers, two documents: they must make progress together. A
      // timeout reports an accidental serial build without hanging.
      if (ready.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        overlapped = false;
    }
  } together;
  cursiv::Document* documents[] = {world.add("file:///a.ws", "datatype A\n"),
                                   world.add("file:///b.ws", "datatype B\n")};
  for (auto* document : documents)
    world.shared.documentBuilder->resetToState(*document,
                                               cursiv::DocumentState::Changed);
  world.shared.documentBuilder->addDocumentPhaseListener(together);
  world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(together);
  CHECK(together.entered == 2);
  CHECK(together.overlapped);
  for (const auto* document : documents)
    CHECK(document->state.load() == cursiv::DocumentState::Validated);
}

void exported_symbols_are_collected_in_parallel() {
  struct Together final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    mutable std::latch entered{2};
    mutable std::atomic<unsigned> calls{0};
    mutable std::atomic<bool> overlapped{true};
    std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
        const cursiv::Document& document,
        const cursiv::CancellationToken& token) const override {
      if (calls.fetch_add(1) < 2) entered.count_down();
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!entered.try_wait() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
      if (!entered.try_wait()) overlapped = false;
      return DefaultScopeComputation::collectExportedSymbols(document, token);
    }
  };
  Together* observed = nullptr;
  World world([&](cursiv::CoreServices& language) {
    auto scopes = std::make_unique<Together>(language);
    observed = scopes.get();
    language.scopeComputation = std::move(scopes);
  });
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  cursiv::Document* documents[] = {world.add("file:///b.ws", "datatype B"),
                                   world.add("file:///a.ws", "datatype A")};
  world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  CHECK(observed->calls == 2);
  CHECK(observed->entered.try_wait());
  CHECK(observed->overlapped);
}

void exports_keep_uri_order(bool interrupt) {
  std::stop_source cancellation;
  World world;
  if (support::kHasThreads)
    world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  struct Indexed final : cursiv::DocumentPhaseListener {
    std::mutex mutex;
    std::vector<cursiv::DocumentId> order;
    std::stop_source* cancellation;
    explicit Indexed(std::stop_source* stop) : cancellation(stop) {}
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (state != cursiv::DocumentState::IndexedContent) return;
      const std::lock_guard lock(mutex);
      order.push_back(document.id);
      if (cancellation != nullptr && document.uri == "file:///first.ws")
        cancellation->request_stop();
    }
  } indexed(interrupt ? &cancellation : nullptr);
  cursiv::Document* second = world.add("file:///second.ws", "datatype Same");
  cursiv::Document* first = world.add("file:///first.ws", "datatype Same");
  cursiv::Document* use =
      world.add("file:///use.ws", "entity Uses { f : Same }");
  cursiv::Document* documents[] = {second, first, use};
  world.shared.documentBuilder->addDocumentPhaseListener(indexed);
  bool cancelled = false;
  try {
    world.shared.documentBuilder->build(documents, cancellation.get_token());
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled == interrupt);
  if (cancelled)
    world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(indexed);
  auto expected = std::vector{first->id, second->id, use->id};
  std::ranges::sort(expected);
  std::ranges::sort(indexed.order);
  CHECK(indexed.order == expected);
  const auto* winner = world.shared.indexManager->findByName({"Same", true});
  CHECK(winner != nullptr);
  CHECK(winner != nullptr && winner->documentId == first->id);
  CHECK(!use->hasLinkingErrors());
  CHECK(use->diagnostics.empty());
  const auto* entity = cursiv::ast_cast<ws::ast::Entity>(
      use->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
  const auto* target = entity->features[0]->type.get();
  CHECK(target != nullptr);
  CHECK(target != nullptr && target->getDocument() == first);
}

// A use left at `ComputedScopes` reads its name, which no index row then
// protects. A later build of a document that exports the name ahead of the
// first one gives the name its new target.
void a_build_drops_a_resolution_no_index_protects() {
  World world;
  cursiv::Document* second = world.add("file:///second.ws", "datatype Same");
  cursiv::Document* use =
      world.add("file:///use.ws", "entity Uses { f : Same }");
  cursiv::Document* both[] = {second, use};
  world.shared.documentBuilder->build(both, cursiv::kNoCancel);
  world.shared.documentBuilder->resetToState(
      *use, cursiv::DocumentState::ComputedScopes);
  const auto target_of = [&] {
    const auto* entity = cursiv::ast_cast<ws::ast::Entity>(
        use->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
    const auto* target = entity->features[0]->type.get();
    return target != nullptr ? target->getDocument() : nullptr;
  };
  CHECK(target_of() == second);
  cursiv::Document* first = world.add("file:///first.ws", "datatype Same");
  cursiv::Document* added[] = {first};
  world.shared.documentBuilder->build(added, cursiv::kNoCancel);
  CHECK(target_of() == first);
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
  auto index = std::make_unique<Affected>(world.shared);
  Affected* observed = index.get();
  world.shared.indexManager = std::move(index);
  cursiv::Document* target = world.add("file:///target.ws", "datatype Type");
  cursiv::Document* dependent =
      world.add("file:///dependent.ws", "entity E { f : Type }");
  cursiv::Document* unrelated =
      world.add("file:///unrelated.ws", "datatype Other");
  cursiv::Document* documents[] = {target, dependent, unrelated};
  world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  observed->forced = unrelated->id;
  observed->calls = 0;
  struct Relinked final : cursiv::DocumentPhaseListener {
    cursiv::DocumentId forced = cursiv::kNoDocument;
    std::atomic<unsigned> calls{0};
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (document.id == forced && state == cursiv::DocumentState::Linked)
        ++calls;
    }
  } relinked;
  relinked.forced = unrelated->id;
  world.shared.documentBuilder->addDocumentPhaseListener(relinked);
  const std::string_view changed[] = {target->uri};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(relinked);
  CHECK(observed->calls >= 1);
  CHECK(relinked.calls == 1);
  CHECK(!dependent->hasLinkingErrors());
  const std::unordered_set<cursiv::DocumentId> moved = {dependent->id,
                                                        target->id};
  const auto affected = world.shared.indexManager->affectedDocuments(moved);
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
  auto index = std::make_unique<Relinking>(world.shared);
  Relinking* const relinking = index.get();
  world.shared.indexManager = std::move(index);
  cursiv::Document* const target =
      world.add("file:///target.ws", "datatype Type");
  cursiv::Document* const broken =
      world.add("file:///broken.ws", "entity B { f : Missing }");
  cursiv::Document* const forced =
      world.add("file:///forced.ws", "datatype Other");
  auto* dependent = world.add("file:///dependent.ws", "entity E { f : Type }");
  cursiv::Document* documents[] = {target, broken, forced, dependent};
  world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  CHECK(broken->hasLinkingErrors());
  relinking->forced = forced->id;

  struct Linked final : cursiv::DocumentPhaseListener {
    std::mutex mutex;
    std::map<cursiv::DocumentId, int> count;
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      const std::scoped_lock lock(mutex);
      if (state == cursiv::DocumentState::Linked) ++count[document.id];
    }
  } linked;
  world.shared.documentBuilder->addDocumentPhaseListener(linked);
  const std::string_view changed[] = {target->uri};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(linked);
  CHECK(linked.count[dependent->id] == 1);
  CHECK(linked.count[forced->id] == 1);
  CHECK(linked.count[broken->id] == 0);
}

// Names a scope computation copies live as long as the parse, so a document
// relinked on the same parse keeps the scopes it has: computing them again
// would grow its memory with each edit of what it depends on.
void a_relinked_document_keeps_its_scopes() {
  World world;
  auto index = std::make_unique<Affected>(world.shared);
  Affected* const observed = index.get();
  world.shared.indexManager = std::move(index);
  cursiv::Document* const target =
      world.add("file:///target.ws", "datatype Type");
  cursiv::Document* const dependent =
      world.add("file:///dependent.ws", "entity D { f : Type }");
  cursiv::Document* const broken =
      world.add("file:///broken.ws", "entity B { f : Missing }");
  cursiv::Document* const forced =
      world.add("file:///forced.ws", "datatype Other");
  cursiv::Document* documents[] = {target, dependent, broken, forced};
  world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  CHECK(!dependent->hasLinkingErrors());
  CHECK(broken->hasLinkingErrors());
  observed->forced = forced->id;

  struct Phases final : cursiv::DocumentPhaseListener {
    std::mutex mutex;
    std::map<std::pair<cursiv::DocumentId, cursiv::DocumentState>, int> count;
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      const std::scoped_lock lock(mutex);
      ++count[{document.id, state}];
    }
  } phases;
  world.shared.documentBuilder->addDocumentPhaseListener(phases);
  const std::string_view changed[] = {target->uri};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(phases);

  for (const cursiv::Document* const kept : {dependent, broken, forced}) {
    CHECK(!kept->localSymbols.empty());
    CHECK(phases.count[{kept->id, cursiv::DocumentState::ComputedScopes}] == 0);
    CHECK(phases.count[{kept->id, cursiv::DocumentState::Linked}] == 1);
  }
  CHECK(phases.count[{target->id, cursiv::DocumentState::ComputedScopes}] == 1);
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
    auto parser = std::make_unique<CountingParser>(std::move(language.parser));
    counter = parser.get();
    language.parser = std::move(parser);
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
  using namespace std::chrono_literals;
  std::latch entered(1), release(1);
  World world([&](cursiv::CoreServices& language) {
    auto scope = std::make_unique<FollowingScope>(language);
    scope->entered = &entered;
    scope->release = &release;
    language.scopeProvider = std::move(scope);
  });
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  auto* a = world.add("file:///a.ws", "entity A extends B { }");
  auto* b = world.add("file:///b.ws", "entity B extends C { } entity C { }");
  auto* aa = cursiv::ast_cast<ws::ast::Entity>(
      a->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
  auto* bb = cursiv::ast_cast<ws::ast::Entity>(
      b->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
  cursiv::Document* documents[] = {a, b};
  auto build = std::async(std::launch::async, [&] {
    world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  });
  entered.wait();
  const auto deadline = std::chrono::steady_clock::now() + 2s;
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
    const auto* aa = cursiv::ast_cast<ws::ast::Entity>(
        a->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
    const auto* bb = cursiv::ast_cast<ws::ast::Entity>(
        b->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
    CHECK(aa->superType.get() == bb);
    CHECK(bb->superType.get() != nullptr);
  };
  world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
  check();
  // Also cover a resumed build: its retained scopes are not computed again.
  for (auto* d : documents)
    world.shared.documentBuilder->resetToState(
        *d, cursiv::DocumentState::ComputedScopes);
  world.shared.documentBuilder->build(documents, cursiv::kNoCancel);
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
    if (support::kHasThreads)
      world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(4);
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
      if (cursiv::ast_cast<ws::ast::Entity>(
              chain[i]->parseResult.valueAs<ws::ast::Workspace>()->elements[0])
              ->superType.resolve() != cursiv::RefState::Resolved)
        ++kept;
    CHECK(kept == 0);
    if (kept != 0) return;
  }
}

void a_build_runs_every_phase() {
  const World world;
  cursiv::Document* const document =
      world.add("file:///a.ws", "datatype String\nentity E { f : String }\n");
  cursiv::Document* const set[] = {document};

  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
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

// Four phases, each reporting its states once drained, never one document at a
// time: a phase may read what another published below it.
void the_states_are_reported_in_order() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype String\n");
  cursiv::Document* const b = world.add("file:///b.ws", "datatype Other\n");
  cursiv::Document* const set[] = {a, b};

  PhaseLog received;
  world.shared.documentBuilder->addBuildPhaseListener(received);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeBuildPhaseListener(received);

  // Exports follow parsing, then scopes, linking, reference indexing and
  // checks.
  CHECK(received.states.size() == 6);
  CHECK(received.states[0] == cursiv::DocumentState::Parsed);
  CHECK(received.states[1] == cursiv::DocumentState::IndexedContent);
  CHECK(received.states[2] == cursiv::DocumentState::ComputedScopes);
  CHECK(received.states[3] == cursiv::DocumentState::Linked);
  CHECK(received.states[4] == cursiv::DocumentState::IndexedReferences);
  CHECK(received.states[5] == cursiv::DocumentState::Validated);
  // The factory already parsed them, and the `Parsed` state still names both:
  // a state is reported with every document that reached it.
  for (const std::size_t count : received.counts) CHECK(count == 2);
}

// A broken reference is a diagnostic, and the repair carries its quick fixes.
void what_does_not_resolve_is_said() {
  const World world;
  cursiv::Document* const document =
      world.add("file:///a.ws", "datatype String\nentity E { f : Absent }\n");
  cursiv::Document* const set[] = {document};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);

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
  cursiv::Document* const a =
      world.add("file:///a.ws", "datatype String\nentity E { f : String }\n");
  cursiv::Document* const set[] = {a};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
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

struct CancelAfter final : cursiv::BuildPhaseListener {
  explicit CancelAfter(cursiv::DocumentState phase) : after(phase) {}
  cursiv::DocumentState after;
  cursiv::CancellationTokenSource source;
  void onBuildPhase(cursiv::DocumentState state,
                    std::span<cursiv::Document* const>,
                    const cursiv::CancellationToken&) override {
    if (state == after) source.request_stop();
  }
};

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
  CancelAfter cut(cursiv::DocumentState::IndexedContent);
  builder.addBuildPhaseListener(cut);
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build(changed, cut.source.get_token()); }));
  builder.removeBuildPhaseListener(cut);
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
  cursiv::CancellationTokenSource cut;
  cut.request_stop();
  const std::string_view changed[] = {docs[0]->uri};
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.update(changed, {}, cut.get_token()); }));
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
}

// A change rebuilds what aimed at it, and leaves the rest alone.
void an_update_rebuilds_what_aimed_at_the_change() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype String\n");
  cursiv::Document* const b = world.add("file:///b.ws", "datatype Other\n");
  cursiv::Document* const set[] = {a, b};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);

  PhaseLog received;
  world.shared.documentBuilder->addBuildPhaseListener(received);
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  world.shared.documentBuilder->removeBuildPhaseListener(received);

  // Only `a` went back down: `b` names nothing of it.
  CHECK(!received.counts.empty());
  CHECK(received.counts.front() == 1);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(b->state.load() == cursiv::DocumentState::Validated);
}

// A document made again at a URI another one held, through the store alone,
// is validated as itself: nothing the builder kept of the first one counts.
void a_document_made_again_is_validated_again() {
  const World world;
  cursiv::Documents& store = *world.shared.documents;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  {
    const std::shared_ptr<cursiv::Document> first = store.createDocument(
        "file:///again.ws", "datatype A\n", cursiv::kNoCancel);
    cursiv::Document* const set[] = {first.get()};
    builder.build(set, cursiv::kNoCancel);
    CHECK(first->state.load() == cursiv::DocumentState::Validated &&
          first->diagnostics.empty());
    (void)world.shared.indexManager->remove(first->id);
    (void)store.deleteDocument(first->id);
  }
  const std::shared_ptr<cursiv::Document> again =
      store.createDocument("file:///again.ws", "datatype\n", cursiv::kNoCancel);
  cursiv::Document* const set[] = {again.get()};
  builder.build(set, cursiv::kNoCancel);
  CHECK(again->state.load() == cursiv::DocumentState::Validated);
  CHECK(!again->diagnostics.empty());
}

// `deleteDocument` requires the index purged first: the incoming edge at the
// deleted document's symbol is gone before the row is dropped.
void an_update_clears_the_incoming_edge_before_deleting_its_target() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype Shared\n");
  cursiv::Document* const b =
      world.add("file:///b.ws", "entity E { f : Shared }\n");
  cursiv::Document* const set[] = {a, b};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  CHECK(!b->hasLinkingErrors());

  const cursiv::AstNodeDescription* shared = nullptr;
  (void)world.shared.indexManager->visitElements(
      nullptr, {}, [&shared](const cursiv::AstNodeDescription& d) {
        if (d.name == "Shared") shared = &d;
        return shared == nullptr;
      });
  CHECK(shared != nullptr);
  if (shared == nullptr) return;
  const cursiv::DocumentId aId = shared->documentId;
  const cursiv::NodeId sharedSymbol = shared->symbolId;
  const auto unreferenced = [&] {
    return world.shared.indexManager->visitReferences(
        {aId, sharedSymbol}, cursiv::kNoCancel,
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
  cursiv::Document* const setA[] = {a};
  world.shared.documentBuilder->build(setA, cursiv::kNoCancel,
                                      cursiv::BuildOptions{false, {}});

  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(a->diagnostics.empty());  // asked for none, published none

  cursiv::Document* const b = world.add("file:///b.ws", "datatype Other\n");
  cursiv::Document* const setB[] = {b};
  world.shared.documentBuilder->build(setB, cursiv::kNoCancel);
  const std::string_view changed[] = {"file:///b.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);

  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(!a->diagnostics.empty());
  CHECK(b->state.load() == cursiv::DocumentState::Validated);
}

// An interrupted request does not outlive the text it was made for: the text
// moves, the reset takes the request, and the rebuild carries the update's.
void a_reset_forgets_an_interrupted_request() {
  const World world;
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  cursiv::Document* const set[] = {a};
  cursiv::CancellationTokenSource source;
  source.request_stop();
  bool cancelled = false;
  try {
    world.shared.documentBuilder->build(set, source.get_token(),
                                        cursiv::BuildOptions{false, {}});
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled);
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
  struct SendingDown final : cursiv::DocumentUpdateListener {
    cursiv::DocumentBuilder* builder = nullptr;
    std::vector<cursiv::Document*> sent;
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      for (cursiv::Document* const d : sent)
        builder->resetToState(*d, cursiv::DocumentState::IndexedReferences);
    }
  } sendingDown;
  sendingDown.builder = &builder;
  sendingDown.sent = {b, c};
  builder.addDocumentUpdateListener(sendingDown);
  cursiv::Document* const both[] = {a, b};
  builder.build(both, cursiv::kNoCancel, cursiv::BuildOptions{false, {}});
  builder.removeDocumentUpdateListener(sendingDown);
  CHECK(b->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(b->diagnostics.empty());
  CHECK(c->state.load() == cursiv::DocumentState::Validated);
  CHECK(!c->diagnostics.empty());
}

void updates_visit_only_documents_that_can_need_work() {
  World world;
  struct Store final : cursiv::DefaultDocuments,
                       cursiv::DocumentUpdateListener {
    using DefaultDocuments::DefaultDocuments;
    mutable unsigned listings = 0;
    void visit(Visitor visitor) const override {
      ++listings;
      DefaultDocuments::visit(visitor);
    }
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      createDocument("file:///listener.ws", "datatype Added",
                     cursiv::kNoCancel);
      listings = 0;
    }
  };
  auto store = std::make_unique<Store>(world.shared);
  auto& listener = *store;
  world.shared.documents = std::move(store);
  auto& builder = *world.shared.documentBuilder;
  auto* first = world.built("file:///a.ws", "datatype A");
  const auto revision = first->buildRevision;
  auto* second = world.built("file:///b.ws", "datatype B");
  builder.build({&first, 1}, cursiv::kNoCancel);
  CHECK(listener.listings == 0);
  CHECK(listener.size() == 2);
  CHECK(first->buildRevision == revision);
  CHECK(second->state == cursiv::DocumentState::Validated);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(listener.listings == 1);
  listener.listings = 0;
  builder.update({}, {}, cursiv::kNoCancel);
  first->isOpen = true;
  world.shared.documentFactory->attachTextDocument(
      *first, cursiv::TextDocument::create(first->uri, {}, 1, "datatype A2"));
  const std::string_view changed[] = {first->uri};
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(listener.listings == 0);
  CHECK(first->state == cursiv::DocumentState::Validated);
  CHECK(first->buildRevision != revision);
  CHECK(second->state == cursiv::DocumentState::Validated);
  builder.resetToState(*second, cursiv::DocumentState::IndexedReferences);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(listener.listings == 0);
  CHECK(second->state == cursiv::DocumentState::Validated);

  auto* use = world.built("file:///use.ws", "entity Use { f : B }");
  CHECK(!use->hasLinkingErrors());
  builder.resetToState(*second, cursiv::DocumentState::Changed);
  CHECK(use->state == cursiv::DocumentState::ComputedScopes);
  CHECK(listener.listings == 0);
  const std::string_view deleted[] = {second->uri};
  builder.update({}, deleted, cursiv::kNoCancel);
  CHECK(listener.size() == 2);
  CHECK(use->hasLinkingErrors());
  std::unordered_set<cursiv::DocumentId> unresolved;
  world.shared.indexManager->collectUnresolved({}, unresolved);
  CHECK(unresolved.size() == 1 && unresolved.contains(use->id));
  listener.listings = 0;
  world.built("file:///replacement.ws", "datatype B");
  CHECK(!use->hasLinkingErrors());
  unresolved.clear();
  world.shared.indexManager->collectUnresolved({}, unresolved);
  CHECK(unresolved.empty());
  CHECK(listener.listings == 0);

  builder.update({}, {}, cursiv::kNoCancel);
  auto* pending = world.add("file:///pending.ws", "datatype Pending");
  builder.build({}, cursiv::kNoCancel);
  CHECK(pending->state == cursiv::DocumentState::Parsed);
  builder.addDocumentUpdateListener(listener);
  builder.update({}, {}, cursiv::kNoCancel);
  builder.removeDocumentUpdateListener(listener);
  CHECK(listener.listings == 1);
  CHECK(pending->state == cursiv::DocumentState::Validated);
  const auto added = listener.getDocument("file:///listener.ws");
  CHECK(added && added->state == cursiv::DocumentState::Validated);
}

void retrying_a_missing_name_keeps_unfinished_validation() {
  int slow = 0;
  World world([&](cursiv::CoreServices& language) {
    language.validationRegistry->registerAfterDocument(
        [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
            const cursiv::CancellationToken&) { ++slow; },
        &cursiv::kSlow);
  });
  auto& builder = *world.shared.documentBuilder;
  auto* use = world.add("file:///use.ws", "entity E { f : Missing }");
  cursiv::Document* const set[] = {use};
  CancelAfter cut(cursiv::DocumentState::IndexedReferences);
  builder.addBuildPhaseListener(cut);
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build(set, cut.source.get_token()); }));
  builder.removeBuildPhaseListener(cut);
  CHECK(use->state == cursiv::DocumentState::IndexedReferences);
  CHECK(use->hasLinkingErrors());
  CHECK(slow == 0);
  const auto revision = use->buildRevision;
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(use->buildRevision == revision);
  CHECK(use->state == cursiv::DocumentState::Validated);
  CHECK(slow == 1);
}

// A request cut after its last state is finished by the next update, however
// empty: left unfinished, it would hold off every later request for ever.
void an_update_finishes_an_interrupted_request() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype D\n");
  cursiv::Document* const set[] = {a};
  CancelAfter cut(cursiv::DocumentState::IndexedReferences);
  auto& builder = *world.shared.documentBuilder;
  builder.addBuildPhaseListener(cut);
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build(set, cut.source.get_token(), {false, {}}); }));
  builder.removeBuildPhaseListener(cut);
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);

  builder.update({}, {}, cursiv::kNoCancel);
  // Finished, so the next ask takes.
  builder.build(set, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
}

// Per document, not per phase: each is reported the moment it arrives, which
// is what lets a server publish one file's diagnostics without waiting for the
// workspace. Fired from the worker that carried it, hence the lock.
class PhaseLogPerDocument final : public cursiv::DocumentPhaseListener {
 public:
  void onDocumentPhase(cursiv::Document& document,
                       cursiv::DocumentState reached,
                       const cursiv::CancellationToken&) override {
    const std::scoped_lock lock(_mutex);
    _states[document.id].push_back(reached);
  }

  [[nodiscard]] std::vector<cursiv::DocumentState> of(
      cursiv::DocumentId id) const {
    const std::scoped_lock lock(_mutex);
    const auto at = _states.find(id);
    return at == _states.end() ? std::vector<cursiv::DocumentState>{}
                               : at->second;
  }

 private:
  mutable std::mutex _mutex;
  std::unordered_map<cursiv::DocumentId, std::vector<cursiv::DocumentState>>
      _states;
};

const cursiv::AstNode* referenced_type(const cursiv::Document& document) {
  const auto* root = document.parseResult.valueAs<ws::ast::Workspace>();
  if (root == nullptr || root->elements.empty()) return nullptr;
  const auto* entity = cursiv::ast_cast<ws::ast::Entity>(root->elements[0]);
  if (entity == nullptr || entity->features.empty()) return nullptr;
  return entity->features[0]->type.get();
}

void a_new_homonym_retargets_without_reparsing(bool fromDisk,
                                               bool caseInsensitive) {
  World world([&](cursiv::CoreServices& language) {
    if (caseInsensitive)
      language.scopeProvider =
          std::make_unique<ws::WorkspaceScopeProvider>(language);
  });
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  auto* disk = files.get();
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* b = world.add("file:///b.ws",
                      caseInsensitive ? "datatype Σοφία" : "datatype Same");
  auto* c =
      world.add("file:///c.ws", caseInsensitive ? "entity C { f : ςΟΦΊΑ }"
                                                : "entity C { f : Same }");
  cursiv::Document* initial[] = {b, c};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(initial, token);
  });
  CHECK(referenced_type(*c) != nullptr &&
        referenced_type(*c)->getDocument() == b);
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;

  PhaseLogPerDocument received;
  builder.addDocumentPhaseListener(received);
  const auto add = [&](const std::string& uri, const std::string& text) {
    if (fromDisk) disk->addFile(uri, text);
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
    const auto* target = referenced_type(*c);
    CHECK(target != nullptr && target->getDocument() == expected);
  };
  const std::string declaration =
      caseInsensitive ? "datatype ΣΟΦΊΑ" : "datatype Same";
  const auto a = add("file:///a.ws", declaration);
  CHECK(a != nullptr && b->id < a->id);
  checkTarget(a.get());
  CHECK(std::ranges::count(received.of(c->id), cursiv::DocumentState::Linked) ==
        1);
  CHECK(std::ranges::count(received.of(c->id),
                           cursiv::DocumentState::Validated) == 1);

  const auto states = received.of(c->id);
  const auto* unchangedTarget = referenced_type(*c);
  (void)add("file:///aa.ws", "datatype Other");
  checkTarget(a.get());
  CHECK(referenced_type(*c) == unchangedTarget);
  CHECK(received.of(c->id) == states);

  lock.write([&](const cursiv::CancellationToken& token) {
    const std::string_view deleted[] = {"file:///a.ws"};
    builder.update({}, deleted, token);
  });
  CHECK(world.shared.documents->getDocument("file:///a.ws") == nullptr);
  checkTarget(b);
  CHECK(std::ranges::count(received.of(c->id), cursiv::DocumentState::Linked) ==
        2);

  const auto recreated = add("file:///a.ws", declaration);
  CHECK(recreated != nullptr && recreated != a);
  checkTarget(recreated.get());
  CHECK(std::ranges::count(received.of(c->id), cursiv::DocumentState::Linked) ==
        3);
  CHECK(std::ranges::count(received.of(c->id),
                           cursiv::DocumentState::Validated) == 3);
  builder.removeDocumentPhaseListener(received);
}

void cancelling_after_an_export_does_not_leave_stale_links(bool fromDisk) {
  cursiv::CancellationTokenSource cancellation;
  World world;
  struct CancelAfterExport final : cursiv::DefaultIndexManager {
    using DefaultIndexManager::DefaultIndexManager;
    cursiv::CancellationTokenSource* cancellation = nullptr;
    std::atomic<bool> fired{false};
    void updateContent(const cursiv::Document& document,
                       const cursiv::CancellationToken& token) override {
      DefaultIndexManager::updateContent(document, token);
      if (document.uri == "file:///a.ws" && !fired.exchange(true))
        cancellation->request_stop();
    }
  };
  auto index = std::make_unique<CancelAfterExport>(world.shared);
  index->cancellation = &cancellation;
  const auto* observed = index.get();
  world.shared.indexManager = std::move(index);
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile("file:///a.ws", "datatype Same");
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* b = world.add("file:///b.ws", "datatype Same");
  auto* c = world.add("file:///c.ws", "entity C { f : Same }");
  cursiv::Document* initial[] = {b, c};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(initial, token);
  });
  CHECK(referenced_type(*c) != nullptr &&
        referenced_type(*c)->getDocument() == b);
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;
  bool cancelled = false;
  lock.write([&](const cursiv::CancellationToken&) {
    try {
      if (fromDisk) {
        const std::string_view changed[] = {"file:///a.ws"};
        builder.update(changed, {}, cancellation.get_token());
      } else {
        cursiv::Document* added[] = {
            world.add("file:///a.ws", "datatype Same")};
        builder.build(added, cancellation.get_token());
      }
    } catch (const cursiv::OperationCancelled&) {
      cancelled = true;
    }
  });
  CHECK(cancelled && observed->fired);
  const auto a = world.shared.documents->getDocument("file:///a.ws");
  CHECK(a != nullptr);
  const auto* exported = world.shared.indexManager->findByName({"Same", true});
  CHECK(exported != nullptr && a != nullptr && exported->documentId == a->id);
  CHECK(c->parseResult.value == root && c->buildRevision == revision);
  if (c->state.load() == cursiv::DocumentState::Validated) {
    const auto* target = referenced_type(*c);
    CHECK(target != nullptr && target->getDocument() == a.get());
  }

  lock.write([&](const cursiv::CancellationToken& token) {
    builder.update({}, {}, token);
  });
  CHECK(c->parseResult.value == root && c->buildRevision == revision);
  CHECK(c->state.load() == cursiv::DocumentState::Validated);
  CHECK(!c->hasLinkingErrors() && c->diagnostics.empty());
  CHECK(referenced_type(*c) != nullptr &&
        referenced_type(*c)->getDocument() == a.get());
}

// A listener that throws at a deferred state fails the write once the other
// documents of the phase are told; the failing document's later states are
// not told, and nothing is told again.
void deferred_callbacks_are_drained_before_failure() {
  World world;
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile("file:///a.ws", "datatype Same");
  files->addFile("file:///d.ws", "datatype Other");
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* b = world.add("file:///b.ws", "datatype Same");
  auto* c = world.add("file:///c.ws", "entity C { f : Same }");
  cursiv::Document* initial[] = {b, c};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(initial, token);
  });
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;
  struct ThrowOnParsed final : cursiv::DocumentPhaseListener {
    std::atomic<unsigned> parsed{0}, indexed{0}, other{0};
    std::atomic<bool> thrown{false};
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (document.uri == "file:///d.ws") ++other;
      if (document.uri != "file:///a.ws") return;
      if (state == cursiv::DocumentState::Parsed) {
        ++parsed;
        if (!thrown.exchange(true)) throw std::runtime_error("listener");
      } else if (state == cursiv::DocumentState::IndexedContent) {
        ++indexed;
      }
    }
  } listener;
  builder.addDocumentPhaseListener(listener);
  bool failed = false;
  try {
    lock.write([&](const cursiv::CancellationToken& token) {
      const std::string_view changed[] = {"file:///a.ws", "file:///d.ws"};
      builder.update(changed, {}, token);
    });
  } catch (const std::runtime_error& error) {
    failed = std::string_view(error.what()) == "listener";
  }
  CHECK(failed);
  CHECK(listener.parsed == 1 && listener.indexed == 0 && listener.other == 2);
  const auto a = world.shared.documents->getDocument("file:///a.ws");
  CHECK(a != nullptr &&
        a->state.load() == cursiv::DocumentState::IndexedContent);
  CHECK(c->parseResult.value == root && c->buildRevision == revision);
  CHECK(c->state.load() < cursiv::DocumentState::Linked);

  lock.write([&](const cursiv::CancellationToken& token) {
    builder.update({}, {}, token);
  });
  builder.removeDocumentPhaseListener(listener);
  CHECK(listener.parsed == 1 && listener.indexed == 0);
  CHECK(c->parseResult.value == root && c->buildRevision == revision);
  CHECK(c->state.load() == cursiv::DocumentState::Validated);
  CHECK(c->diagnostics.empty());
  CHECK(referenced_type(*c) != nullptr &&
        referenced_type(*c)->getDocument() == a.get());
}

// A listener that always throws for one document fails only the build that
// tells it: later builds of another document succeed.
void a_listener_that_always_throws_fails_only_its_build() {
  World world;
  cursiv::Document* const target = world.add("file:///t.ws", "datatype T\n");
  cursiv::Document* const user =
      world.add("file:///u.ws", "entity E { f : T }\n");
  cursiv::Document* const both[] = {target, user};
  auto& builder = *world.shared.documentBuilder;
  builder.build(both, cursiv::kNoCancel);
  struct Always final : cursiv::DocumentPhaseListener {
    cursiv::DocumentId watched = cursiv::kNoDocument;
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (document.id == watched &&
          reached == cursiv::DocumentState::IndexedReferences)
        throw std::runtime_error("listener");
    }
  } always;
  always.watched = user->id;
  builder.addDocumentPhaseListener(always);
  builder.resetToState(*user, cursiv::DocumentState::ComputedScopes);
  CHECK(support::throws<std::runtime_error>(
      [&] { builder.build(both, cursiv::kNoCancel); }));

  cursiv::Document* const other = world.add("file:///o.ws", "datatype O\n");
  cursiv::Document* const one[] = {other};
  for (int i = 0; i < 3; ++i)
    CHECK(!support::throws<std::runtime_error>(
        [&] { builder.build(one, cursiv::kNoCancel); }));
  CHECK(other->state.load() == cursiv::DocumentState::Validated);
  builder.removeDocumentPhaseListener(always);
}

// The states of one document reach a listener in order, once each, even when
// another listener throws at one of them.
void a_listener_receives_a_document_s_states_in_order() {
  World world;
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile("file:///a.ws", "datatype Same");
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  cursiv::Document* initial[] = {
      world.add("file:///b.ws", "datatype Same"),
      world.add("file:///c.ws", "entity C { f : Same }")};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(initial, token);
  });
  struct ThrowOnce final : cursiv::DocumentPhaseListener {
    std::atomic<bool> thrown{false};
    void onDocumentPhase(cursiv::Document& document, cursiv::DocumentState s,
                         const cursiv::CancellationToken&) override {
      if (document.uri == "file:///a.ws" &&
          s == cursiv::DocumentState::Parsed && !thrown.exchange(true))
        throw std::runtime_error("listener");
    }
  } thrower;
  struct Record final : cursiv::DocumentPhaseListener {
    std::mutex m;
    std::vector<cursiv::DocumentState> received;
    void onDocumentPhase(cursiv::Document& document, cursiv::DocumentState s,
                         const cursiv::CancellationToken&) override {
      if (document.uri != "file:///a.ws") return;
      const std::scoped_lock lock(m);
      received.push_back(s);
    }
  } record;
  builder.addDocumentPhaseListener(thrower);
  builder.addDocumentPhaseListener(record);
  CHECK(support::throws<std::runtime_error>([&] {
    lock.write([&](const cursiv::CancellationToken& token) {
      const std::string_view changed[] = {"file:///a.ws"};
      builder.update(changed, {}, token);
    });
  }));
  CHECK(!record.received.empty());
  CHECK(std::ranges::is_sorted(record.received));
  CHECK(std::ranges::adjacent_find(record.received) == record.received.end());
  builder.removeDocumentPhaseListener(record);
  builder.removeDocumentPhaseListener(thrower);
}

// When publishing the content phase fails, its states are still told to
// every listener before the failure is thrown.
void deferred_states_are_told_when_publishing_fails() {
  World world;
  struct Refusing final : cursiv::DefaultIndexManager {
    using DefaultIndexManager::DefaultIndexManager;
    bool armed = false;
    std::unordered_set<cursiv::DocumentId> affectedDocuments(
        const std::unordered_set<cursiv::DocumentId>& changed) const override {
      if (armed && !changed.empty()) throw std::runtime_error("index");
      return DefaultIndexManager::affectedDocuments(changed);
    }
  };
  auto index = std::make_unique<Refusing>(world.shared);
  Refusing* const refusing = index.get();
  world.shared.indexManager = std::move(index);
  auto& builder = *world.shared.documentBuilder;
  cursiv::Document* initial[] = {
      world.add("file:///b.ws", "datatype B"),
      world.add("file:///c.ws", "entity C { f : B }")};
  builder.build(initial, cursiv::kNoCancel);
  struct PhaseLog final : cursiv::DocumentPhaseListener {
    std::mutex m;
    std::vector<cursiv::DocumentState> states;
    void onDocumentPhase(cursiv::Document& document, cursiv::DocumentState s,
                         const cursiv::CancellationToken&) override {
      if (document.uri != "file:///a.ws") return;
      const std::scoped_lock lock(m);
      states.push_back(s);
    }
  } received;
  builder.addDocumentPhaseListener(received);
  cursiv::Document* added[] = {world.add("file:///a.ws", "datatype A")};
  builder.resetToState(*added[0], cursiv::DocumentState::Changed);
  refusing->armed = true;
  CHECK(support::throws<std::runtime_error>(
      [&] { builder.build(added, cursiv::kNoCancel); }));
  refusing->armed = false;
  using enum cursiv::DocumentState;
  CHECK((received.states == std::vector{Parsed, IndexedContent}));
  builder.build(added, cursiv::kNoCancel);
  CHECK(added[0]->state.load() == Validated);
  builder.removeDocumentPhaseListener(received);
}

// A listener that waits for the state it is told about, on its own document,
// is answered at once, also after another listener threw.
void a_listener_waiting_on_its_own_state_is_answered() {
  using namespace std::chrono_literals;
  World world;
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile("file:///a.ws", "datatype Same");
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  cursiv::Document* initial[] = {
      world.add("file:///b.ws", "datatype Same"),
      world.add("file:///c.ws", "entity C { f : Same }")};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(initial, token);
  });
  struct ThrowOnce final : cursiv::DocumentPhaseListener {
    std::atomic<bool> thrown{false};
    void onDocumentPhase(cursiv::Document& document, cursiv::DocumentState s,
                         const cursiv::CancellationToken&) override {
      if (document.uri == "file:///a.ws" &&
          s == cursiv::DocumentState::Parsed && !thrown.exchange(true))
        throw std::runtime_error("listener");
    }
  } thrower;
  cursiv::CancellationTokenSource watchdog;
  struct Waiter final : cursiv::DocumentPhaseListener {
    cursiv::DocumentBuilder* builder = nullptr;
    cursiv::CancellationToken token;
    std::mutex m;
    std::vector<cursiv::WaitOutcome> outcomes;
    void onDocumentPhase(cursiv::Document& document, cursiv::DocumentState s,
                         const cursiv::CancellationToken&) override {
      if (document.uri != "file:///a.ws") return;
      const cursiv::WaitOutcome outcome =
          builder->waitUntil(s, document.id, token);
      const std::scoped_lock lock(m);
      outcomes.push_back(outcome);
    }
  } waiter;
  waiter.builder = &builder;
  waiter.token = watchdog.get_token();
  builder.addDocumentPhaseListener(thrower);
  builder.addDocumentPhaseListener(waiter);
  std::jthread dog([&](std::stop_token stop) {
    for (int i = 0; i < 300 && !stop.stop_requested(); ++i)
      std::this_thread::sleep_for(10ms);
    watchdog.request_stop();
  });
  CHECK(support::throws<std::runtime_error>([&] {
    lock.write([&](const cursiv::CancellationToken& token) {
      const std::string_view changed[] = {"file:///a.ws"};
      builder.update(changed, {}, token);
    });
  }));
  dog.request_stop();
  CHECK(!waiter.outcomes.empty());
  for (const cursiv::WaitOutcome outcome : waiter.outcomes)
    CHECK(outcome == cursiv::WaitOutcome::Reached);
  builder.removeDocumentPhaseListener(waiter);
  builder.removeDocumentPhaseListener(thrower);
}

void phase_callbacks_read_after_homonym_invalidation() {
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile("file:///a.ws", "datatype Same");
  files->addFile("file:///other.ws", "datatype Other");
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* b = world.add("file:///b.ws", "datatype Same");
  auto* c = world.add("file:///c.ws", "entity C { f : Same }");
  cursiv::Document* initial[] = {b, c};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(initial, token);
  });
  const auto* root = c->parseResult.value;
  const auto revision = c->buildRevision;
  struct ReadFromPhase final : cursiv::DocumentPhaseListener {
    cursiv::WorkspaceLock* lock = nullptr;
    const cursiv::Document* dependent = nullptr;
    const cursiv::AstNode* root = nullptr;
    std::uint64_t revision = 0;
    std::atomic<unsigned> parsed{0}, indexed{0}, admitted{0}, invalidated{0};
    std::atomic<unsigned> wrong{0};
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (document.uri != "file:///a.ws") return;
      if (state == cursiv::DocumentState::Parsed)
        ++parsed;
      else if (state == cursiv::DocumentState::IndexedContent)
        ++indexed;
      else
        return;
      cursiv::CancellationTokenSource timeout;
      std::promise<void> completed;
      auto done = completed.get_future();
      std::jthread watchdog([&] {
        if (done.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
          timeout.request_stop();
      });
      const bool read = lock->read(
          [&] {
            ++admitted;
            if (dependent->state.load() < cursiv::DocumentState::Linked)
              ++invalidated;
            if (!lock->immediateReadsAllowed() ||
                dependent->parseResult.value != root ||
                dependent->buildRevision != revision)
              ++wrong;
          },
          timeout.get_token(), cursiv::WorkspaceLock::ReadPriority::Immediate);
      completed.set_value();
      if (!read) ++wrong;
    }
  } reader;
  reader.lock = &lock;
  reader.dependent = c;
  reader.root = root;
  reader.revision = revision;
  builder.addDocumentPhaseListener(reader);
  lock.write([&](const cursiv::CancellationToken& token) {
    const std::string_view changed[] = {"file:///a.ws", "file:///other.ws"};
    builder.update(changed, {}, token);
  });
  builder.removeDocumentPhaseListener(reader);
  CHECK(reader.parsed == 1 && reader.indexed == 1);
  CHECK(reader.admitted == 2 && reader.invalidated == 2 && reader.wrong == 0);
  CHECK(c->state.load() == cursiv::DocumentState::Validated);
  const auto a = world.shared.documents->getDocument("file:///a.ws");
  CHECK(a != nullptr && referenced_type(*c) != nullptr &&
        referenced_type(*c)->getDocument() == a.get());
}

void every_document_is_reported_on_its_own() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype String\n");
  cursiv::Document* const b = world.add("file:///b.ws", "datatype Other\n");
  cursiv::Document* const set[] = {a, b};

  PhaseLogPerDocument received;
  world.shared.documentBuilder->addDocumentPhaseListener(received);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(received);

  const std::vector<cursiv::DocumentState> forA = received.of(a->id);
  const std::vector<cursiv::DocumentState> forB = received.of(b->id);
  // Both went through the same states, each reported for itself.
  CHECK(!forA.empty());
  CHECK(forA == forB);
  CHECK(forA.back() == cursiv::DocumentState::Validated);
  // ...and the top state is reported once, not once per document in the build.
  CHECK(std::ranges::count(forA, cursiv::DocumentState::Validated) == 1);
}

// The states of the whole build in the order the workers reached them, the
// document that reached each alongside. Written from the pool, hence the lock.
class PhaseSequence final : public cursiv::DocumentPhaseListener {
 public:
  struct Step {
    cursiv::DocumentId id;
    cursiv::DocumentState reached;
  };

  void onDocumentPhase(cursiv::Document& document,
                       cursiv::DocumentState reached,
                       const cursiv::CancellationToken&) override {
    const std::scoped_lock lock(_mutex);
    _steps.push_back({document.id, reached});
  }

  [[nodiscard]] std::vector<Step> steps() const {
    const std::scoped_lock lock(_mutex);
    return _steps;
  }

 private:
  mutable std::mutex _mutex;
  std::vector<Step> _steps;
};

// The barrier: every local scope is written before the first link, whatever
// the pool interleaves.
void the_scopes_are_barred_before_the_first_link() {
  const World world;
  std::vector<cursiv::Document*> set;
  // Enough documents for the pool to overlap them: on one, the order would
  // hold with no barrier at all.
  for (const std::string_view name : {"a", "b", "c", "d", "e", "f", "g", "h"})
    set.push_back(world.add("file:///" + std::string(name) + ".ws",
                            "datatype T" + std::string(name) +
                                "\nentity E { f : T" + std::string(name) +
                                " }\n"));

  PhaseSequence received;
  world.shared.documentBuilder->addDocumentPhaseListener(received);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(received);

  const std::vector<PhaseSequence::Step> steps = received.steps();
  const auto firstLink = std::ranges::find(steps, cursiv::DocumentState::Linked,
                                           &PhaseSequence::Step::reached);
  CHECK(firstLink != steps.end());
  // Every document scoped before that one, and none after it.
  std::unordered_set<cursiv::DocumentId> scoped;
  for (auto at = steps.begin(); at != firstLink; ++at)
    if (at->reached == cursiv::DocumentState::ComputedScopes)
      scoped.insert(at->id);
  CHECK(scoped.size() == set.size());
  CHECK(
      std::none_of(firstLink, steps.end(), [](const PhaseSequence::Step& step) {
        return step.reached == cursiv::DocumentState::ComputedScopes;
      }));
}

// A tree with no disk under it: one folder holding two sources. Enough for
// `findChangedUris` to see a directory and for the walk to enumerate it.
class FakeFiles : public cursiv::FileSystemProvider {
 public:
  [[nodiscard]] cursiv::FileSystemNode stat(
      std::string_view uri) const override {
    if (uri == kFolder) return {false, true, std::string(uri)};
    if (uri == kA || uri == kB) return {true, false, std::string(uri)};
    throw cursiv::FileSystemError("nothing there");
  }
  [[nodiscard]] bool exists(std::string_view uri) const override {
    return uri == kFolder || uri == kA || uri == kB;
  }
  [[nodiscard]] std::vector<cursiv::FileSystemNode> readDirectory(
      std::string_view uri) const override {
    if (uri != kFolder) throw cursiv::FileSystemError("not a folder");
    return {{true, false, std::string(kA)}, {true, false, std::string(kB)}};
  }
  [[nodiscard]] std::string readFile(std::string_view) const override {
    return "datatype String\n";
  }
  [[nodiscard]] std::vector<std::uint8_t> readBinary(
      std::string_view) const override {
    return {};
  }

  static constexpr std::string_view kFolder = "file:///dir";
  static constexpr std::string_view kA = "file:///dir/a.ws";
  static constexpr std::string_view kB = "file:///dir/b.ws";
};

void a_new_file_and_a_recreated_file_are_parsed_once() {
  CountingParser* counter = nullptr;
  World world([&](cursiv::CoreServices& language) {
    auto parser = std::make_unique<CountingParser>(std::move(language.parser));
    counter = parser.get();
    language.parser = std::move(parser);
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
  const cursiv::DocumentId id =
      world.add(std::string(FakeFiles::kA), "datatype A\n")->id;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::CancellationTokenSource stop;
  auto waiter = std::async(std::launch::async, [&] {
    return builder.waitUntil(cursiv::DocumentState::Linked, id,
                             stop.get_token());
  });
  CHECK(waiter.wait_for(20ms) == std::future_status::timeout);
  const std::string_view again[] = {FakeFiles::kA};
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        builder.update(again, again, token);
      });
  const bool answered = waiter.wait_for(2s) == std::future_status::ready;
  CHECK(answered);
  if (!answered) stop.request_stop();
  CHECK(waiter.get() == cursiv::WaitOutcome::Reached);
}

// A changed folder is every document under it. A checkout, a bulk copy, or a
// watcher that coalesced its events reports the directory -- and without the
// expansion nothing under it would be rebuilt.
void a_changed_folder_takes_its_documents_down() {
  World world;
  world.shared.fileSystemProvider = std::make_unique<FakeFiles>();
  cursiv::Document* const a =
      world.add(std::string(FakeFiles::kA), "datatype String\n");
  cursiv::Document* const b =
      world.add(std::string(FakeFiles::kB), "datatype Other\n");
  cursiv::Document* const set[] = {a, b};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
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
  cursiv::CancellationTokenSource cut;
  cut.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    world.shared.documentBuilder->update(changed, {}, cut.get_token());
  }));
  CHECK(a->state.load() == cursiv::DocumentState::Changed);
  CHECK(b->state.load() == cursiv::DocumentState::Changed);
}

// A build asks what it says: an earlier one, interrupted before the document
// was validated, leaves nothing that outlasts the next `build`.
void a_build_replaces_an_interrupted_request() {
  const World world;
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  cursiv::Document* const set[] = {a};

  cursiv::CancellationTokenSource source;
  source.request_stop();
  bool cancelled = false;
  try {
    world.shared.documentBuilder->build(set, source.get_token(),
                                        cursiv::BuildOptions{false, {}});
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled);
  CHECK(a->state.load() < cursiv::DocumentState::Validated);

  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(!a->diagnostics.empty());
}

// A caller's duplicate is one document, not two parallel bodies writing one
// state.
void a_duplicate_in_the_set_builds_once() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a, a, a};

  PhaseLog received;
  world.shared.documentBuilder->addBuildPhaseListener(received);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeBuildPhaseListener(received);

  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(!received.counts.empty());
  for (const std::size_t count : received.counts) CHECK(count <= 1);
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
  auto builder = std::make_unique<Reading>(world.shared);
  Reading* const reading = builder.get();
  world.shared.documentBuilder = std::move(builder);
  cursiv::Document* const built = world.add("file:///built.ws", "datatype A");
  cursiv::Document* const set[] = {built};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  reading->built = built;
  const cursiv::Document* const fresh =
      world.add("file:///fresh.ws", "datatype B");
  CHECK(reading->optionsOf(*fresh).validation ==
        reading->updateBuildOptions().validation);
}

// The four answers of a wait: reached now, unreachable for a document that is
// not there, cancelled before anything.
void a_wait_answers_all_its_outcomes() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);

  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  CHECK(builder.waitUntil(cursiv::DocumentState::Validated,
                          cursiv::kNoCancel) == cursiv::WaitOutcome::Reached);
  CHECK(builder.waitUntil(cursiv::DocumentState::Validated, a->id,
                          cursiv::kNoCancel) == cursiv::WaitOutcome::Reached);
  CHECK(builder.waitUntil(cursiv::DocumentState::Validated,
                          static_cast<cursiv::DocumentId>(9999),
                          cursiv::kNoCancel) ==
        cursiv::WaitOutcome::Unreachable);
  cursiv::CancellationTokenSource source;
  source.request_stop();
  CHECK(builder.waitUntil(cursiv::DocumentState::Validated, a->id,
                          source.get_token()) ==
        cursiv::WaitOutcome::Cancelled);
}

void a_wait_can_precede_the_first_build() {
  using namespace std::chrono_literals;
  const World world;
  auto* const document = world.add("file:///first.ws", "datatype A\n");
  auto& builder = *world.shared.documentBuilder;
  cursiv::CancellationTokenSource stop;
  auto workspace = std::async(std::launch::async, [&] {
    return builder.waitUntil(cursiv::DocumentState::Validated,
                             stop.get_token());
  });
  auto individual = std::async(std::launch::async, [&] {
    return builder.waitUntil(cursiv::DocumentState::Validated, document->id,
                             stop.get_token());
  });
  CHECK(workspace.wait_for(20ms) == std::future_status::timeout);
  CHECK(individual.wait_for(20ms) == std::future_status::timeout);
  cursiv::Document* const documents[] = {document};
  builder.build(documents, cursiv::kNoCancel);
  const auto ready = std::future_status::ready;
  const bool completed =
      workspace.wait_for(2s) == ready && individual.wait_for(2s) == ready;
  CHECK(completed);
  if (!completed) stop.request_stop();
  CHECK(workspace.get() == cursiv::WaitOutcome::Reached);
  CHECK(individual.get() == cursiv::WaitOutcome::Reached);
}

// The flag a rebuild uses when a missing symbol turns up elsewhere.
void a_document_knows_its_links_are_broken() {
  const World world;
  cursiv::Document* const broken =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  cursiv::Document* const clean = world.add("file:///b.ws", "datatype B\n");
  cursiv::Document* const set[] = {broken, clean};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  CHECK(broken->hasLinkingErrors());
  CHECK(!clean->hasLinkingErrors());
}

// A build that fails -- a phase listener throwing is one -- answers its
// waiters with the failure, not with silence.
void a_failed_build_answers_its_waiters() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};

  struct Throwing : cursiv::DocumentPhaseListener {
    void onDocumentPhase(cursiv::Document&, cursiv::DocumentState,
                         const cursiv::CancellationToken&) override {
      throw std::runtime_error("phase listener failed");
    }
  } throwing;
  world.shared.documentBuilder->addDocumentPhaseListener(throwing);
  bool failed = false;
  try {
    world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  } catch (const std::runtime_error&) {
    failed = true;
  }
  world.shared.documentBuilder->removeDocumentPhaseListener(throwing);
  CHECK(failed);
  CHECK(world.shared.documentBuilder->waitUntil(
            cursiv::DocumentState::Validated, a->id, cursiv::kNoCancel) ==
        cursiv::WaitOutcome::BuildFailed);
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
// begun before and after it both learn the state will not come; a listener
// that cancels is no failure.
void a_failed_update_listener_answers_the_waiters(bool update) {
  using namespace std::chrono_literals;
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};
  const std::string_view changed[] = {"file:///a.ws"};
  const auto run = [&] {
    if (update)
      builder.update(changed, {}, cursiv::kNoCancel);
    else
      builder.build(set, cursiv::kNoCancel);
  };
  cursiv::CancellationTokenSource stop;
  std::vector<std::future<cursiv::WaitOutcome>> waits;
  const auto wait = [&] {
    waits.push_back(std::async(std::launch::async, [&] {
      return builder.waitUntil(cursiv::DocumentState::Validated,
                               stop.get_token());
    }));
    waits.push_back(std::async(std::launch::async, [&] {
      return builder.waitUntil(cursiv::DocumentState::Validated, a->id,
                               stop.get_token());
    }));
  };
  const auto answers = [&](cursiv::WaitOutcome expected) {
    for (std::future<cursiv::WaitOutcome>& waiting : waits) {
      const bool answered = waiting.wait_for(2s) == std::future_status::ready;
      CHECK(answered);
      if (!answered) stop.request_stop();
      CHECK(waiting.get() == expected);
    }
    waits.clear();
  };

  wait();
  for (const std::future<cursiv::WaitOutcome>& waiting : waits)
    CHECK(waiting.wait_for(20ms) == std::future_status::timeout);
  struct Throwing final : cursiv::DocumentUpdateListener {
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      throw std::logic_error("listener");
    }
  } throwing;
  builder.addDocumentUpdateListener(throwing);
  bool failed = false;
  try {
    run();
  } catch (const std::logic_error&) {
    failed = true;
  }
  builder.removeDocumentUpdateListener(throwing);
  CHECK(failed);
  wait();
  answers(cursiv::WaitOutcome::BuildFailed);

  struct Cancelling final : cursiv::DocumentUpdateListener {
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      throw cursiv::OperationCancelled();
    }
  } cancelling;
  builder.addDocumentUpdateListener(cancelling);
  bool cancelled = false;
  try {
    run();
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  builder.removeDocumentUpdateListener(cancelling);
  CHECK(cancelled);
  wait();
  for (const std::future<cursiv::WaitOutcome>& waiting : waits)
    CHECK(waiting.wait_for(20ms) == std::future_status::timeout);
  run();
  answers(cursiv::WaitOutcome::Reached);
}

// What `routeDocument` does against a build that never stops: wait for the
// state, be admitted beside the running write, ask again, then read the
// tree. Without the second ask, TSan reports a race and `torn` counts.
void a_request_reads_beside_a_running_build() {
  const World world;
  const std::string uri = "file:///live.ws";
  cursiv::Document* const document =
      world.add(uri, "datatype String\nentity E { f : String }\n");
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  const cursiv::DocumentId id = world.shared.documents->getDocumentId(uri);

  // One build first: the race is about a document that has a tree to lose.
  cursiv::Document* const set[] = {document};
  builder.build(set, cursiv::kNoCancel);
  CHECK(document->state.load() == cursiv::DocumentState::Validated);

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
    // A state not reached means the writer is mid-reset: ask again.
    if (builder.waitUntil(cursiv::DocumentState::Parsed, id,
                          cursiv::kNoCancel) != cursiv::WaitOutcome::Reached)
      continue;
    (void)lock.read(
        [&] {
          const std::shared_ptr<cursiv::Document> d =
              world.shared.documents->getDocument(uri);
          if (d == nullptr) return;
          // The second ask, which is the point: `waitUntil` answered before
          // this admission, and a write may have dropped the document since.
          if (d->state.load() < cursiv::DocumentState::Parsed) return;
          const cursiv::Cst& cst = d->parseResult.cst();
          // A tree that says `Parsed` and holds nothing is what a reader let
          // in before the write allows it would see.
          if (cst.size() == 0 || cst.text(cst.entryRoot()).empty()) ++torn;
          ++served;
        },
        cursiv::kNoCancel, cursiv::WorkspaceLock::ReadPriority::Immediate);
  }
  stop = true;
  writer.join();

  CHECK(torn.load() == 0);
  CHECK(served.load() > 0);
}

// The other half of the race the CST test above does not reach: two linked
// documents, and a reader that goes through the index instead of one
// document's own tree.
void a_request_reads_the_index_beside_a_running_build() {
  const World world;
  cursiv::Document* const a =
      world.add("file:///shared.ws", "datatype Shared\n");
  cursiv::Document* const b =
      world.add("file:///user.ws", "entity E { f : Shared }\n");
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::IndexManager& index = *world.shared.indexManager;

  cursiv::Document* const set[] = {a, b};
  builder.build(set, cursiv::kNoCancel);
  CHECK(b->state.load() == cursiv::DocumentState::Validated);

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
    (void)lock.read(
        [&] {
          (void)index.visitElements(nullptr, {},
                                    [&](const cursiv::AstNodeDescription& d) {
                                      if (d.name.empty()) ++torn;
                                      return true;
                                    });
          ++served;
        },
        cursiv::kNoCancel, cursiv::WorkspaceLock::ReadPriority::Immediate);
  }
  stop = true;
  writer.join();

  CHECK(torn.load() == 0);
  CHECK(served.load() > 0);
}

// Cuts the build from inside one service call, once: the cancellation arrives
// where a body has done half its work.
class CancelOnceReferences final : public cursiv::ReferenceDescriptionProvider {
 public:
  CancelOnceReferences(const cursiv::CoreServices& services,
                       cursiv::CancellationTokenSource* source)
      : _inner(services), _source(source) {}
  [[nodiscard]] cursiv::ReferenceDescriptions createDescriptions(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    if (!_fired.exchange(true)) {
      _source->request_stop();
      throw cursiv::OperationCancelled();
    }
    return _inner.createDescriptions(document, token);
  }

 private:
  cursiv::DefaultReferenceDescriptionProvider _inner;
  cursiv::CancellationTokenSource* _source;
  mutable std::atomic<bool> _fired{false};
};

class CancelOnceScopes final : public cursiv::ScopeComputation {
 public:
  CancelOnceScopes(const cursiv::CoreServices& services,
                   cursiv::CancellationTokenSource* source)
      : _inner(services), _source(source) {}
  [[nodiscard]] std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    if (!_fired.exchange(true)) {
      _source->request_stop();
      throw cursiv::OperationCancelled();
    }
    return _inner.collectExportedSymbols(document, token);
  }
  [[nodiscard]] cursiv::LocalSymbols collectLocalSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    return _inner.collectLocalSymbols(document, token);
  }

 private:
  cursiv::DefaultScopeComputation _inner;
  cursiv::CancellationTokenSource* _source;
  mutable std::atomic<bool> _fired{false};
};

// Linked, then cut before its references were indexed: a state the document
// cannot keep, or the next build would skip the link and index nothing.
void a_build_cut_after_linking_relinks_next_time() {
  cursiv::CancellationTokenSource source;
  const World world([&](cursiv::CoreServices& language) {
    language.referenceDescriptionProvider =
        std::make_unique<CancelOnceReferences>(language, &source);
  });
  cursiv::Document* const a =
      world.add("file:///a.ws", "entity E { f : Missing }\n");
  cursiv::Document* const set[] = {a};

  bool cancelled = false;
  try {
    world.shared.documentBuilder->build(set, source.get_token());
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled);
  CHECK(a->state.load() < cursiv::DocumentState::Linked);

  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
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
  CHECK(builder.waitUntil(IndexedReferences, use.id, cursiv::kNoCancel) ==
        cursiv::WaitOutcome::BuildFailed);
  CHECK(builder.waitUntil(Validated, cursiv::kNoCancel) ==
        cursiv::WaitOutcome::Reached);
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
  World world([](cursiv::CoreServices& language) {
    language.scopeComputation = std::make_unique<FailOnce>(language);
  });
  CancelAfter cut(cursiv::DocumentState::IndexedContent);
  auto& builder = *world.shared.documentBuilder;
  auto* a = world.add("file:///a.ws", "datatype A");
  cursiv::Document* const set[] = {a};
  builder.addBuildPhaseListener(cut);
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { builder.build(set, cut.source.get_token()); }));
  builder.removeBuildPhaseListener(cut);
  CHECK(a->buildFailed && a->state == cursiv::DocumentState::Parsed);
  builder.build(set, cursiv::kNoCancel);
  CHECK(!a->buildFailed && a->diagnostics.empty());
  CHECK(a->state == cursiv::DocumentState::Validated);
}

void a_reset_to_computed_scopes_keeps_lazy_resolution() {
  World world;
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* target = world.add("file:///target.ws", "datatype T");
  auto* consumer = world.add("file:///use.ws", "entity E { f : T }");
  cursiv::Document* documents[] = {target, consumer};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(documents, token);
  });
  const auto* original = referenced_type(*consumer);
  CHECK(original != nullptr);
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*consumer, cursiv::DocumentState::ComputedScopes);
  });
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  (void)lock.read([&] { CHECK(referenced_type(*consumer) == original); },
                  cursiv::kNoCancel);
}

// A tree that stays is unlinked; one that goes is not: its resolutions go with
// it.
void only_a_kept_tree_is_unlinked() {
  struct Counting final : cursiv::DefaultLinker {
    using DefaultLinker::DefaultLinker;
    mutable int unlinked = 0;
    void unlink(cursiv::Document& document) const override {
      ++unlinked;
      DefaultLinker::unlink(document);
    }
  };
  const Counting* linker = nullptr;
  World world([&](cursiv::CoreServices& language) {
    auto counting = std::make_unique<Counting>(language);
    linker = counting.get();
    language.linker = std::move(counting);
  });
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* document = world.add("file:///a.ws", "entity E { f : E }");
  cursiv::Document* documents[] = {document};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(documents, token);
  });
  const int built = linker->unlinked;
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*document, cursiv::DocumentState::ComputedScopes);
  });
  CHECK(linker->unlinked == built + 1);
  lock.write([&](const cursiv::CancellationToken&) {
    builder.resetToState(*document, cursiv::DocumentState::Changed);
  });
  CHECK(linker->unlinked == built + 1);
}

// A tree that goes takes with it what points into it, by every path: a document
// that read it holds no pointer past it, and reads again.
template <class Drop>
void a_dropped_tree_lets_go_of_what_read_it(Drop drop) {
  World world;
  auto& lock = *world.shared.workspaceLock;
  auto* target = world.add("file:///target.ws", "datatype T");
  auto* consumer = world.add("file:///use.ws", "entity E { f : T }");
  // Broken, and it read nothing here: this is not its build.
  auto* other = world.add("file:///other.ws", "entity O { f : Missing }");
  cursiv::Document* documents[] = {target, consumer, other};
  lock.write([&](const cursiv::CancellationToken& token) {
    world.shared.documentBuilder->build(documents, token);
  });
  CHECK(referenced_type(*consumer) != nullptr);
  lock.write([&](const cursiv::CancellationToken&) { drop(world, *target); });
  CHECK(other->state.load() == cursiv::DocumentState::Validated);
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  if (consumer->state.load() != cursiv::DocumentState::ComputedScopes) return;
  (void)lock.read([&] { CHECK(referenced_type(*consumer) == nullptr); },
                  cursiv::kNoCancel);
}

void every_way_to_drop_a_tree_lets_go_of_it() {
  a_dropped_tree_lets_go_of_what_read_it(
      [](const World& world, cursiv::Document& target) {
        world.shared.documentBuilder->resetToState(
            target, cursiv::DocumentState::Changed);
      });
  a_dropped_tree_lets_go_of_what_read_it(
      [](const World& world, const cursiv::Document& target) {
        (void)world.shared.documents->invalidateDocument(target.uri);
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
  World world;
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* target = world.add("file:///target.ws", "datatype T");
  auto* consumer = world.add("file:///use.ws", "entity E { f : T }");
  cursiv::Document* documents[] = {target, consumer};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(documents, token);
  });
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
    cursiv::CancellationTokenSource cancellation;
    cancellation.request_stop();
    const std::string_view changed[] = {"file:///target.ws"};
    lock.write([&](const cursiv::CancellationToken&) {
      builder.update(changed, {}, cancellation.get_token());
    });
    CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
    lock.write([&](const cursiv::CancellationToken& token) {
      builder.update({}, {}, token);
    });
  }
  cursiv::Document* consumers[] = {consumer};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(consumers, token);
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
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  auto* disk = files.get();
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  auto* target = world.add("file:///target.ws", "datatype T");
  cursiv::Document* const targets[] = {target};
  lock.write([&](const cursiv::CancellationToken& token) {
    builder.build(targets, token);
  });
  auto* consumer = world.add("file:///use.ws", "entity E { f : T }");
  cursiv::Document* const consumers[] = {consumer};
  const auto* root = consumer->parseResult.value;
  const auto revision = consumer->buildRevision;
  cursiv::CancellationTokenSource cancellation;
  struct Cut final : cursiv::DocumentPhaseListener {
    cursiv::DocumentId document;
    cursiv::DocumentState after;
    cursiv::CancellationTokenSource* source;
    void onDocumentPhase(cursiv::Document& reached, cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (reached.id == document && state == after) source->request_stop();
    }
  } cut;
  cut.document = consumer->id;
  cut.after = stopAfter;
  cut.source = &cancellation;
  builder.addDocumentPhaseListener(cut);
  bool cancelled = false;
  lock.write([&](const cursiv::CancellationToken&) {
    try {
      builder.build(consumers, cancellation.get_token(), {false, {}});
    } catch (const cursiv::OperationCancelled&) {
      cancelled = true;
    }
  });
  builder.removeDocumentPhaseListener(cut);
  CHECK(cancelled);
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  const cursiv::AstNode* original = nullptr;
  (void)lock.read([&] { original = referenced_type(*consumer); },
                  cursiv::kNoCancel);
  CHECK(original != nullptr && original->getDocument() == target);
  CHECK(!consumer->hasLinkingErrors());

  lock.write([&](const cursiv::CancellationToken&) {
    try {
      builder.update({}, {}, cancellation.get_token());
    } catch (const cursiv::OperationCancelled&) {
    }
  });
  CHECK(referenced_type(*consumer) == original);

  cursiv::CancellationTokenSource updateCancellation;
  struct Updated final : cursiv::DocumentUpdateListener {
    const cursiv::Document* consumer;
    cursiv::CancellationTokenSource* source;
    bool cleared = false;
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      cleared = referenced_type(*consumer) == nullptr;
      source->request_stop();
    }
  } updated;
  updated.consumer = consumer;
  updated.source = &updateCancellation;
  builder.addDocumentUpdateListener(updated);
  disk->addFile("file:///target.ws", "datatype Other");
  const std::string_view moved[] = {"file:///target.ws"};
  cancelled = false;
  lock.write([&](const cursiv::CancellationToken&) {
    try {
      if (deleted)
        builder.update({}, moved, updateCancellation.get_token());
      else
        builder.update(moved, {}, updateCancellation.get_token());
    } catch (const cursiv::OperationCancelled&) {
      cancelled = true;
    }
  });
  builder.removeDocumentUpdateListener(updated);
  CHECK(cancelled && updated.cleared);
  CHECK(consumer->parseResult.value == root);
  CHECK(consumer->buildRevision == revision);
  CHECK(consumer->state.load() == cursiv::DocumentState::ComputedScopes);
  (void)lock.read([&] { CHECK(referenced_type(*consumer) == nullptr); },
                  cursiv::kNoCancel);
  CHECK(world.shared.documents->hasDocument("file:///target.ws") != deleted);

  lock.write([&](const cursiv::CancellationToken& token) {
    if (!deleted) builder.build(targets, token);
    builder.build(consumers, token, {false, {}});
  });
  CHECK(consumer->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(consumer->hasLinkingErrors());
  CHECK(consumer->diagnostics.empty());
}

// An update cut short is cut before anything moved or after everything did:
// a subscriber told of the change finds the store already saying it.
void a_cut_update_leaves_no_half_reset() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const b = world.add("file:///b.ws", "entity E { f : A }\n");
  cursiv::Document* const c = world.add("file:///c.ws", "datatype C\n");
  cursiv::Document* const all[] = {a, b, c};
  world.shared.documentBuilder->build(all, cursiv::kNoCancel);
  CHECK(!b->hasLinkingErrors());

  struct Told final : cursiv::DocumentUpdateListener {
    const cursiv::Documents* store = nullptr;
    int calls = 0;
    bool deletedGone = false;
    bool changedDown = false;
    void onUpdate(std::span<const std::string_view> changed,
                  std::span<const std::string_view> deleted) override {
      ++calls;
      deletedGone = deleted.size() == 1 && !store->hasDocument(deleted[0]);
      const std::shared_ptr<cursiv::Document> d =
          changed.size() == 1 ? store->getDocument(changed[0]) : nullptr;
      changedDown =
          d != nullptr && d->state.load() == cursiv::DocumentState::Changed;
    }
  } told;
  told.store = world.shared.documents.get();
  world.shared.documentBuilder->addDocumentUpdateListener(told);

  cursiv::CancellationTokenSource source;
  source.request_stop();
  const std::string_view changed[] = {"file:///a.ws"};
  const std::string_view deleted[] = {"file:///c.ws"};
  bool cancelled = false;
  try {
    world.shared.documentBuilder->update(changed, deleted, source.get_token());
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  world.shared.documentBuilder->removeDocumentUpdateListener(told);
  CHECK(cancelled);
  CHECK(told.calls == 1);
  CHECK(told.deletedGone);
  CHECK(told.changedDown);
  CHECK(a->state.load() == cursiv::DocumentState::Changed);
  CHECK(b->state.load() < cursiv::DocumentState::Validated);
  CHECK(!world.shared.documents->hasDocument("file:///c.ws"));
}

// An update cut before its build takes the workspace state down with its
// documents: a wait on them is for the next build, not `Unreachable`.
void a_cut_update_takes_the_workspace_state_down() {
  using namespace std::chrono_literals;
  const World world;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};
  builder.build(set, cursiv::kNoCancel);

  cursiv::CancellationTokenSource superseded;
  superseded.request_stop();
  const std::string_view changed[] = {"file:///a.ws"};
  try {
    builder.update(changed, {}, superseded.get_token());
  } catch (const cursiv::OperationCancelled&) {
  }
  CHECK(a->state.load() == cursiv::DocumentState::Changed);
  CHECK(builder.currentState() == cursiv::DocumentState::Changed);
  auto onA = std::async(std::launch::async, [&] {
    return builder.waitUntil(cursiv::DocumentState::Linked, a->id,
                             cursiv::kNoCancel);
  });
  auto onAll = std::async(std::launch::async, [&] {
    return builder.waitUntil(cursiv::DocumentState::Linked, cursiv::kNoCancel);
  });
  CHECK(onA.wait_for(20ms) == std::future_status::timeout);
  CHECK(onAll.wait_for(0ms) == std::future_status::timeout);
  builder.update({}, {}, cursiv::kNoCancel);
  CHECK(onA.get() == cursiv::WaitOutcome::Reached);
  CHECK(onAll.get() == cursiv::WaitOutcome::Reached);

  // A build cut before its own phases does the same.
  struct Throwing final : cursiv::DocumentUpdateListener {
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      throw std::runtime_error("listener");
    }
  } throwing;
  builder.addDocumentUpdateListener(throwing);
  try {
    builder.build(set, cursiv::kNoCancel);
  } catch (const std::runtime_error&) {
  }
  builder.removeDocumentUpdateListener(throwing);
  CHECK(builder.currentState() == cursiv::DocumentState::Changed);
}

// A document parsed by one attempt and indexed by the next crossed `Parsed`
// once, and receives it once.
void a_state_reached_once_is_reported_once() {
  cursiv::CancellationTokenSource source;
  const World world([&](cursiv::CoreServices& language) {
    language.scopeComputation =
        std::make_unique<CancelOnceScopes>(language, &source);
  });
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  world.shared.documentBuilder->resetToState(*a,
                                             cursiv::DocumentState::Changed);
  cursiv::Document* const set[] = {a};
  PhaseLogPerDocument received;
  world.shared.documentBuilder->addDocumentPhaseListener(received);
  try {
    world.shared.documentBuilder->build(set, source.get_token());
  } catch (const cursiv::OperationCancelled&) {
  }
  CHECK(a->state.load() == cursiv::DocumentState::Parsed);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(received);
  const std::vector<cursiv::DocumentState> states = received.of(a->id);
  CHECK(std::ranges::count(states, cursiv::DocumentState::Parsed) == 1);
  CHECK(states.back() == cursiv::DocumentState::Validated);
}

// The same URI takes the same id back: an unfinished request of the dead
// document must not be what the reborn one is built with.
void a_deleted_documents_request_dies_with_it() {
  const World world;
  const std::string uri = "file:///a.ws";
  cursiv::Document* const a = world.add(uri, "entity E { f : Missing }\n");
  // Read before the delete: `a` is the store's, and the store frees it.
  const auto wasId = a->id;
  cursiv::Document* const set[] = {a};
  cursiv::CancellationTokenSource source;
  source.request_stop();
  try {
    world.shared.documentBuilder->build(set, source.get_token(),
                                        cursiv::BuildOptions{false, {}});
  } catch (const cursiv::OperationCancelled&) {
  }
  const std::string_view gone[] = {std::string_view(uri)};
  world.shared.documentBuilder->update({}, gone, cursiv::kNoCancel);
  CHECK(!world.shared.documents->hasDocument(uri));

  cursiv::Document* const again = world.add(uri, "entity E { f : Missing }\n");
  CHECK(again->id == wasId);
  cursiv::Document* const reborn[] = {again};
  world.shared.documentBuilder->build(reborn, cursiv::kNoCancel);
  CHECK(!again->diagnostics.empty());
}

// Back to `Parsed` is back below the content index.
void a_reset_to_parsed_takes_the_exports_down() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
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
  cursiv::Document* const b = world.add("file:///b.ws", "datatype B\n");
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const c = world.add("file:///c.ws", "datatype C\n");
  cursiv::Document* const set[] = {a, b, c};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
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
  const auto& provider = *world.ws->astNodeDescriptionProvider;
  const auto implicit = provider.createDescription(root);
  const auto empty = provider.createDescription(root, {}, d);
  const auto alias = provider.createDescription(root, "Alias", d);
  CHECK(implicit && implicit->name == "Synthetic");
  CHECK(empty && empty->name == "Synthetic");
  CHECK(alias && alias->name == "Alias");
}

// A scope computation that collects its whole table itself.
struct PlainScopes final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;
  [[nodiscard]] cursiv::LocalSymbols collectLocalSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken&) const override {
    cursiv::LocalSymbols::Builder symbols;
    for (cursiv::AstNode* const node : document.parseResult.nodes())
      if (node->parent != nullptr && cursiv::isNamed(*node))
        if (const auto described =
                services.astNodeDescriptionProvider->createDescription(
                    *node, {}, &document))
          symbols.add(node->parent, *described);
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
  const auto* const package = cursiv::ast_cast<ws::ast::PackageDeclaration>(
      d->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
  const auto* const entity =
      cursiv::ast_cast<ws::ast::Entity>(package->elements[1]);
  CHECK(entity->features[0]->type.get() == package->elements[0]);
}

// Unlinking forgets what was resolved, not how to resolve: a reference read
// afterwards is resolved again.
void an_unlinked_reference_resolves_again() {
  const World world;
  const cursiv::Document* const d =
      world.built("file:///u.ws", "datatype T\nentity E { f : T }\n");
  const auto* const model = d->parseResult.valueAs<ws::ast::Workspace>();
  const auto* const entity =
      cursiv::ast_cast<ws::ast::Entity>(model->elements[1]);
  CHECK(entity->features[0]->type.get() == model->elements[0]);
  world.ws->linker->unlink(
      *world.shared.documents->getDocument("file:///u.ws"));
  CHECK(entity->features[0]->type.get() == model->elements[0]);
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
  struct Told final : cursiv::DocumentUpdateListener {
    std::vector<std::string> changed;
    void onUpdate(std::span<const std::string_view> uris,
                  std::span<const std::string_view>) override {
      changed.assign(uris.begin(), uris.end());
    }
  } told;
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  builder.addDocumentUpdateListener(told);
  const std::string_view twice[] = {"FILE:///n/a.ws", "file:///n/./a.ws"};
  builder.update(twice, {}, cursiv::kNoCancel);
  builder.removeDocumentUpdateListener(told);
  CHECK(told.changed == std::vector<std::string>{"file:///n/a.ws"});
}

// Once its build has let immediate reads in, a write resets nothing.
void a_reset_after_the_build_of_its_write_is_refused() {
  const World world;
  cursiv::Document* const a = world.built("file:///a.ws", "datatype A\n");
  world.shared.workspaceLock->write([&](const cursiv::CancellationToken&) {
    const std::string_view changed[] = {a->uri};
    world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
    CHECK(support::throws<std::logic_error>([&] {
      world.shared.documentBuilder->resetToState(
          *a, cursiv::DocumentState::Changed);
    }));
  });

  // The refusal comes first: a document read beside the write keeps its links.
  cursiv::Document* const d =
      world.built("file:///d.ws", "entity E { f : A }\n");
  (void)world.add("file:///b.ws", "datatype B\n");
  struct Resets final : cursiv::DocumentUpdateListener {
    const cursiv::Document* watched = nullptr;
    int count = 0;
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {}
    void onReset(const cursiv::Document& document,
                 cursiv::DocumentState) override {
      if (&document == watched) ++count;
    }
  } resets;
  resets.watched = d;
  world.shared.documentBuilder->addDocumentUpdateListener(resets);
  world.shared.workspaceLock->write([&](const cursiv::CancellationToken&) {
    world.shared.documentBuilder->resetToState(
        *d, cursiv::DocumentState::ComputedScopes);
    cursiv::Document* const one[] = {a};
    world.shared.documentBuilder->build(one, cursiv::kNoCancel);
    const auto* const entity = cursiv::ast_cast<ws::ast::Entity>(
        d->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
    CHECK(entity->features[0]->type.get() != nullptr);
    resets.count = 0;
    CHECK(support::throws<std::logic_error>([&] {
      world.shared.documentBuilder->resetToState(
          *a, cursiv::DocumentState::Changed);
    }));
    CHECK(resets.count == 0);
  });
  world.shared.documentBuilder->removeDocumentUpdateListener(resets);
}

// A listener that gives up does not silence the one after it.
void every_listener_receives_each_state() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};
  struct GivingUp final : cursiv::DocumentPhaseListener {
    void onDocumentPhase(cursiv::Document&, cursiv::DocumentState,
                         const cursiv::CancellationToken&) override {
      throw cursiv::OperationCancelled();
    }
  } givingUp;
  PhaseLogPerDocument received;
  world.shared.documentBuilder->addDocumentPhaseListener(givingUp);
  world.shared.documentBuilder->addDocumentPhaseListener(received);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(received);
  world.shared.documentBuilder->removeDocumentPhaseListener(givingUp);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(received.of(a->id).size() == cursiv::kDocumentStateCount - 2);
}

// A listener that throws silences none after it, so the cache still drops
// what the last links computed. The state is not told again.
void a_throwing_listener_silences_none_after_it() {
  World world;
  cursiv::Document* const target = world.add("file:///t.ws", "datatype T\n");
  cursiv::Document* const user =
      world.add("file:///u.ws", "entity E { f : T }\n");
  cursiv::Document* const both[] = {target, user};
  auto& builder = *world.shared.documentBuilder;
  builder.build(both, cursiv::kNoCancel);
  // Registered first, so the cache below receives after it.
  struct Failing final : cursiv::DocumentPhaseListener {
    cursiv::DocumentId watched = cursiv::kNoDocument;
    bool fail = true;
    std::vector<cursiv::DocumentState> received;
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (document.id != watched) return;
      received.push_back(reached);
      if (reached == cursiv::DocumentState::IndexedReferences &&
          std::exchange(fail, false))
        throw std::runtime_error("listener");
    }
  } failing;
  failing.watched = user->id;
  builder.addDocumentPhaseListener(failing);
  {
    using enum cursiv::DocumentState;
    const cursiv::DocumentCache<int> cache(world.shared, IndexedReferences);
    CHECK(cache.get(user->id, [] { return 1; }) == 1);
    builder.resetToState(*user, ComputedScopes);
    CHECK(support::throws<std::runtime_error>(
        [&] { builder.build(both, cursiv::kNoCancel); }));
    CHECK(!cache.get(user->id).has_value());
    CHECK((failing.received == std::vector{Linked, IndexedReferences}));
    CHECK(user->state.load() == IndexedReferences);
    CHECK(builder.waitUntil(IndexedReferences, user->id, cursiv::kNoCancel) ==
          cursiv::WaitOutcome::Reached);

    failing.received.clear();
    builder.build(both, cursiv::kNoCancel);
    CHECK((failing.received == std::vector{Validated}));
  }
  builder.removeDocumentPhaseListener(failing);
  CHECK(user->state.load() == cursiv::DocumentState::Validated);
}

// An update listener that throws silences none after it: the cache still
// drops the changed document's entries.
void an_update_listener_that_throws_silences_none_after_it() {
  World world;
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile("file:///a.ws", "datatype A\n");
  auto* const disk = files.get();
  world.shared.fileSystemProvider = std::move(files);
  auto& builder = *world.shared.documentBuilder;
  const std::string_view changed[] = {"file:///a.ws"};
  builder.update(changed, {}, cursiv::kNoCancel);
  const auto a = world.shared.documents->getDocument("file:///a.ws");
  CHECK(a != nullptr);
  if (a == nullptr) return;
  struct Throwing final : cursiv::DocumentUpdateListener {
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      throw std::logic_error("listener");
    }
  } throwing;
  builder.addDocumentUpdateListener(throwing);
  {
    const cursiv::DocumentCache<int> cache(world.shared);
    CHECK(cache.get(a->id, [] { return 1; }) == 1);
    disk->addFile("file:///a.ws", "datatype B\n");
    bool failed = false;
    try {
      builder.update(changed, {}, cursiv::kNoCancel);
    } catch (const std::logic_error&) {
      failed = true;
    }
    CHECK(failed);
    CHECK(!cache.get(a->id).has_value());
  }
  builder.removeDocumentUpdateListener(throwing);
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
  auto index = std::make_unique<Index>(world.shared);
  const auto& deleted = index->removed;
  world.shared.indexManager = std::move(index);
  const auto id = world.built("file:///old.ws", "datatype T")->id;
  struct Throwing final : cursiv::DocumentUpdateListener {
    std::size_t removals = 0;
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view> deleted) override {
      removals += deleted.size();
    }
    void onReset(const cursiv::Document&,
                 cursiv::DocumentState state) override {
      if (state == cursiv::DocumentState::Changed)
        throw std::runtime_error("reset");
    }
  } listener;
  auto& builder = *world.shared.documentBuilder;
  builder.addDocumentUpdateListener(listener);
  const std::string_view removed[] = {"file:///old.ws"};
  CHECK(support::throws<std::runtime_error>(
      [&] { builder.update({}, removed, cursiv::kNoCancel); }));
  CHECK(!world.shared.documents->hasDocument(removed[0]));
  CHECK(listener.removals == 1);
  builder.update({}, removed, cursiv::kNoCancel);
  builder.removeDocumentUpdateListener(listener);
  CHECK(listener.removals == 1);
  CHECK(deleted.size() == 1 && deleted.front() == id);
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
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile("file:///new.ws", "datatype New");
  world.shared.fileSystemProvider = std::move(files);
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
  struct Throwing final : cursiv::DocumentUpdateListener {
    std::span<cursiv::Document* const> batch;
    std::vector<std::string> seen;
    std::vector<std::string> updated, removed;
    void onUpdate(std::span<const std::string_view> changed,
                  std::span<const std::string_view> deleted) override {
      updated.insert(updated.end(), changed.begin(), changed.end());
      removed.insert(removed.end(), deleted.begin(), deleted.end());
      throw std::runtime_error("update");
    }
    void onReset(const cursiv::Document& d,
                 cursiv::DocumentState state) override {
      if (state != cursiv::DocumentState::Changed) return;
      for (const auto* other : batch)
        CHECK(other->state == cursiv::DocumentState::Changed &&
              !other->hasAst());
      seen.push_back(d.uri);
      throw std::runtime_error(d.uri);
    }
  } throwing;
  throwing.batch = docs;
  builder.addDocumentUpdateListener(throwing);
  try {
    builder.update(changed, deleted, cursiv::kNoCancel);
    CHECK(false);
  } catch (const std::runtime_error& error) {
    CHECK(error.what() == changed[0]);
  }
  builder.removeDocumentUpdateListener(throwing);
  const std::vector<std::string> expected = {"file:///a.ws", "file:///b.ws",
                                             "file:///c.ws", "file:///d.ws"};
  CHECK(throwing.seen == expected);
  CHECK(std::ranges::equal(throwing.updated, changed));
  CHECK(std::ranges::equal(throwing.removed, deleted));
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

// A build says what it touches, the way an update does.
void a_build_reports_what_it_builds() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};
  struct Told final : cursiv::DocumentUpdateListener {
    std::vector<std::string> changed;
    std::size_t deleted = 0;
    void onUpdate(std::span<const std::string_view> c,
                  std::span<const std::string_view> d) override {
      changed.assign(c.begin(), c.end());
      deleted = d.size();
    }
  } told;
  world.shared.documentBuilder->addDocumentUpdateListener(told);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentUpdateListener(told);
  CHECK(told.changed == std::vector<std::string>{"file:///a.ws"});
  CHECK(told.deleted == 0);
}

// Built without validation is done until an update, which asks its own
// request of every document not yet validated.
void an_update_validates_what_was_built_without_validation() {
  const World world;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const set[] = {a};
  PhaseLogPerDocument phases;
  world.shared.documentBuilder->addDocumentPhaseListener(phases);
  world.shared.documentBuilder->build(set, cursiv::kNoCancel,
                                      cursiv::BuildOptions{false, {}});
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(phases.of(a->id).back() == cursiv::DocumentState::IndexedReferences);
  CHECK(world.shared.documentBuilder->waitUntil(
            cursiv::DocumentState::Validated, a->id, cursiv::kNoCancel) ==
        cursiv::WaitOutcome::Unreachable);
  world.shared.documentBuilder->removeDocumentPhaseListener(phases);
  world.shared.documentBuilder->update({}, {}, cursiv::kNoCancel);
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

void revalidation_reuses_cleared_diagnostic_storage() {
  const World world;
  auto& builder = *world.shared.documentBuilder;
  auto* document = world.add("file:///a.ws", "entity E { f : Missing }\n");
  cursiv::Document* const set[] = {document};
  builder.build(set, cursiv::kNoCancel);
  CHECK(document->diagnostics.size() == 1);
  const auto* previous = document->diagnostics.data();
  builder.resetToState(*document, cursiv::DocumentState::IndexedReferences);
  CHECK(document->diagnostics.empty());
  builder.build(set, cursiv::kNoCancel);
  CHECK(document->diagnostics.size() == 1);
  CHECK(document->diagnostics.data() == previous);
}

// An update compares each document with what it asks now: a category added
// to its options runs on a document validated before.
void an_update_runs_a_category_added_to_its_options() {
  const World world([](cursiv::CoreServices& language) {
    language.validationRegistry->registerAfterDocument(
        [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
           const cursiv::CancellationToken&) {
          accept.diagnostic(cursiv::TextRange{0, 0},
                            cursiv::DiagnosticSeverity::Warning,
                            "slow check ran");
        },
        &cursiv::kSlow);
  });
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
  auto builder = std::make_unique<Project>(world.shared);
  auto& project = *builder;
  world.shared.documentBuilder = std::move(builder);
  auto* a = world.add("file:///a.ws", "datatype A");
  world.add("file:///b.ws", "datatype B");
  project.update({}, {}, cursiv::kNoCancel);
  CHECK(checked.empty());
  project.selected = a;
  project.update({}, {}, cursiv::kNoCancel);
  project.update({}, {}, cursiv::kNoCancel);
  CHECK(checked == std::vector{a->id});
}

void a_deferred_validation_remains_pending() {
  struct Deferred final : cursiv::DefaultDocumentBuilder {
    using DefaultDocumentBuilder::DefaultDocumentBuilder;
    bool defer = false;

    std::vector<cursiv::Document*> pending(
        std::span<cursiv::Document* const> all,
        cursiv::DocumentState end) const override {
      if (defer && end == cursiv::DocumentState::Validated) return {};
      return DefaultDocumentBuilder::pending(all, end);
    }
  };
  World world;
  auto builder = std::make_unique<Deferred>(world.shared);
  auto& b = *builder;
  world.shared.documentBuilder = std::move(builder);
  auto* d = world.add("file:///a.ws", "datatype A");
  b.update({}, {}, cursiv::kNoCancel);
  b.resetToState(*d, cursiv::DocumentState::IndexedReferences);
  b.defer = true;
  b.update({}, {}, cursiv::kNoCancel);
  CHECK(d->state == cursiv::DocumentState::IndexedReferences);
  b.defer = false;
  b.update({}, {}, cursiv::kNoCancel);
  CHECK(d->state == cursiv::DocumentState::Validated);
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
  cursiv::CancellationTokenSource source;
  source.request_stop();
  try {
    builder.build({&first, 1}, source.get_token(), narrow);
    CHECK(false);
  } catch (const cursiv::OperationCancelled&) {
  }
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
  World world([](cursiv::CoreServices& language) {
    language.validationRegistry->registerAfterDocument(
        [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
           const cursiv::CancellationToken&) {
          accept.diagnostic(cursiv::TextRange{0, 0},
                            cursiv::DiagnosticSeverity::Warning,
                            "slow check ran");
        },
        &cursiv::kSlow);
  });
  // One thread, so `a` is validated before `b`, and the cut falls between.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  cursiv::DocumentBuilder& builder = *world.shared.documentBuilder;
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const b = world.add("file:///b.ws", "datatype B\n");
  cursiv::CancellationTokenSource source;
  struct Cut final : cursiv::DocumentPhaseListener {
    cursiv::CancellationTokenSource* source = nullptr;
    const cursiv::Document* after = nullptr;
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (state == cursiv::DocumentState::Validated && &document == after)
        source->request_stop();
    }
  } cut;
  cut.source = &source;
  cut.after = a;
  builder.addDocumentPhaseListener(cut);
  cursiv::Document* const both[] = {a, b};
  bool cancelled = false;
  try {
    builder.build(both, source.get_token(), builder.updateBuildOptions());
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  builder.removeDocumentPhaseListener(cut);
  CHECK(cancelled);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(a->diagnostics.empty());

  cursiv::BuildOptions wider = builder.updateBuildOptions();
  wider.validationCategories.push_back(&cursiv::kSlow);
  cursiv::Document* const one[] = {a};
  builder.build(one, cursiv::kNoCancel, wider);
  CHECK(a->diagnostics.size() == 1);
}

// A file the store does not hold waits unparsed for the parse phase: the
// write that installs it parses nothing, so the parse runs in parallel and
// under the token. A cancelled update leaves it unparsed; the next parses it.
void a_new_file_waits_unparsed_for_the_parse_phase() {
  CountingParser* counter = nullptr;
  World world([&](cursiv::CoreServices& language) {
    auto parser = std::make_unique<CountingParser>(std::move(language.parser));
    counter = parser.get();
    language.parser = std::move(parser);
  });
  world.shared.fileSystemProvider = std::make_unique<FakeFiles>();
  cursiv::CancellationTokenSource source;
  source.request_stop();
  const std::string_view changed[] = {FakeFiles::kA};
  bool cancelled = false;
  try {
    world.shared.documentBuilder->update(changed, {}, source.get_token());
  } catch (const cursiv::OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled);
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

// The folder of `FakeFiles`, whose second file is found and then refuses to
// be read: what a file deleted or locked between the event and the build is.
class HalfReadableFiles final : public FakeFiles {
 public:
  [[nodiscard]] std::string readFile(std::string_view uri) const override {
    if (uri == FakeFiles::kB) throw cursiv::FileSystemError("gone");
    return FakeFiles::readFile(uri);
  }
};

// A new text takes the index rows of the old one with it, by either path: they
// name the tree it replaces.
void a_new_text_leaves_no_row_of_the_old_tree() {
  const auto rows = [](const World& world) {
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
  World world;
  cursiv::Document* const d =
      support::built(world.shared, "file:///rows.ws", "datatype Old\n");
  CHECK(rows(world) == 1);
  world.shared.documentFactory->attachTextDocument(
      *d, cursiv::TextDocument::create("file:///rows.ws", "workspace", 2,
                                       "datatype Fresh\n"));
  CHECK(rows(world) == 0);
  cursiv::Document* const e =
      support::built(world.shared, "file:///more.ws", "datatype More\n");
  CHECK(rows(world) == 1);
  world.shared.documentFactory->update(*e, cursiv::kNoCancel);
  CHECK(rows(world) == 0);
}

class CountingFiles final : public FakeFiles {
 public:
  mutable std::atomic<int> reads{0};
  [[nodiscard]] std::string readFile(std::string_view uri) const override {
    ++reads;
    return FakeFiles::readFile(uri);
  }
};

// A new file is read once, by the parse that needs it.
void a_new_file_is_read_once() {
  World world;
  auto owned = std::make_unique<CountingFiles>();
  const CountingFiles* const files = owned.get();
  world.shared.fileSystemProvider = std::move(owned);
  const std::string_view changed[] = {FakeFiles::kFolder};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(world.shared.documents->all().size() == 2);
  CHECK(files->reads.load() == 2);
}

// A new file that can no longer be read when the update reaches it stays empty
// and is reported, and the others are built.
void a_new_file_that_cannot_be_read_is_said_and_stays_empty() {
  World world;
  world.shared.fileSystemProvider = std::make_unique<HalfReadableFiles>();
  const support::CaptureSink* const capture =
      &support::capture_observations(world.shared);
  const std::string_view changed[] = {FakeFiles::kFolder};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);

  const auto a = world.shared.documents->getDocument(FakeFiles::kA);
  CHECK(a != nullptr && a->state.load() == cursiv::DocumentState::Validated);
  const auto b = world.shared.documents->getDocument(FakeFiles::kB);
  CHECK(b != nullptr && b->textDocument().getText().empty());
  CHECK(capture->seen.size() == 1);
  CHECK(!capture->seen.empty() &&
        capture->seen[0].code ==
            cursiv::ObservationCode::WorkspaceDocumentReadFailed &&
        capture->seen[0].uri == FakeFiles::kB);
}

// A wait on one document is answered at that document's state, not when the
// phase drains: the open document, carried first, serves its requests while
// the rest of the workspace is still in the phase.
void a_document_wait_is_answered_at_its_own_state() {
  using namespace std::chrono_literals;
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  cursiv::Document* const a = world.add("file:///a.ws", "datatype A\n");
  cursiv::Document* const b = world.add("file:///b.ws", "datatype B\n");
  a->isOpen = true;
  auto waiter = std::async(std::launch::async, [&] {
    return world.shared.documentBuilder->waitUntil(
        cursiv::DocumentState::IndexedContent, a->id, cursiv::kNoCancel);
  });
  CHECK(waiter.wait_for(20ms) == std::future_status::timeout);

  // Holds `b` in the phase until the wait on `a` is answered, five seconds
  // at most: a wait that sleeps to the phase's end is not answered here.
  struct Hold final : cursiv::DocumentPhaseListener {
    const cursiv::Document* held = nullptr;
    std::future<cursiv::WaitOutcome>* waiter = nullptr;
    bool answered = false;
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (&document != held || reached != cursiv::DocumentState::IndexedContent)
        return;
      answered = waiter->wait_for(5s) == std::future_status::ready;
    }
  } hold;
  hold.held = b;
  hold.waiter = &waiter;
  world.shared.documentBuilder->addDocumentPhaseListener(hold);
  cursiv::Document* const set[] = {b, a};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(hold);
  CHECK(hold.answered);
  CHECK(waiter.get() == cursiv::WaitOutcome::Reached);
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

// The store is changed from a write, before it allows immediate reads; a
// build phase that does it races every worker and reader beside it, and a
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

void run() {
  if (support::kHasThreads) {
    a_default_workspace_build_uses_its_workers();
    exported_symbols_are_collected_in_parallel();
    phase_callbacks_read_after_homonym_invalidation();
    a_listener_waiting_on_its_own_state_is_answered();
    concurrent_linking_waits_for_a_candidates_own_reference();
    a_wait_follows_a_document_made_again();
    a_document_wait_is_answered_at_its_own_state();
    a_wait_can_precede_the_first_build();
    a_failed_update_listener_answers_the_waiters(false);
    a_failed_update_listener_answers_the_waiters(true);
    a_request_reads_beside_a_running_build();
    a_request_reads_the_index_beside_a_running_build();
    a_cut_update_takes_the_workspace_state_down();
  }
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
  deferred_callbacks_are_drained_before_failure();
  a_listener_that_always_throws_fails_only_its_build();
  a_listener_receives_a_document_s_states_in_order();
  deferred_states_are_told_when_publishing_fails();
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
  an_update_rebuilds_what_aimed_at_the_change();
  an_update_clears_the_incoming_edge_before_deleting_its_target();
  a_document_made_again_is_validated_again();
  a_relinked_document_takes_the_updates_request();
  a_reset_forgets_an_interrupted_request();
  a_document_sent_down_by_a_listener_keeps_the_builds_request();
  retrying_a_missing_name_keeps_unfinished_validation();
  an_update_finishes_an_interrupted_request();
  updates_visit_only_documents_that_can_need_work();
  a_new_file_waits_unparsed_for_the_parse_phase();
  a_new_text_leaves_no_row_of_the_old_tree();
  a_new_file_is_read_once();
  a_new_file_that_cannot_be_read_is_said_and_stays_empty();
#if !defined(NDEBUG) && !defined(__wasi__) && !defined(_WIN32)
  the_store_refuses_a_load_from_a_build_phase();
#endif
  every_document_is_reported_on_its_own();
  the_scopes_are_barred_before_the_first_link();
  a_changed_folder_takes_its_documents_down();
  a_build_replaces_an_interrupted_request();
  a_duplicate_in_the_set_builds_once();
  a_wait_answers_all_its_outcomes();
  a_language_option_hook_may_read_the_builder();
  a_document_knows_its_links_are_broken();
  a_failed_build_answers_its_waiters();
  a_refused_record_publishes_no_diagnostic();
  a_build_cut_after_linking_relinks_next_time();
  a_reference_index_failure_keeps_the_completed_link();
  a_build_retries_a_service_that_failed_before_cancellation();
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
  a_reset_after_the_build_of_its_write_is_refused();
  every_listener_receives_each_state();
  a_throwing_listener_silences_none_after_it();
  an_update_listener_that_throws_silences_none_after_it();
  a_deleted_document_is_reported_even_if_a_reset_throws();
  a_throwing_reset_finishes_the_whole_update();
  a_build_reports_what_it_builds();
  an_update_validates_what_was_built_without_validation();
  an_update_builds_with_the_update_options();
  revalidation_reuses_cleared_diagnostic_storage();
  an_update_runs_a_category_added_to_its_options();
  an_update_rechecks_a_documents_policy_without_a_text_edit();
  a_deferred_validation_remains_pending();
  updates_follow_the_registry_and_resume_narrow_requests();
  a_build_runs_a_category_a_cut_build_did_not_ask();
}

}  // namespace document_builder

// Where a URI becomes a parsed document: the URI normalized, the language
// routed through the registry, the bytes read once, the tree cut from them.
namespace document_factory {

namespace {

const std::string kSource = "datatype String\nentity A { x : String }\n";

// A workspace with one language and a disk under it.
struct World : support::CoreWorkspace {
  cursiv::DefaultDocumentFactory factory{shared};

  explicit World(bool withDisk) {
    if (withDisk)
      shared.fileSystemProvider =
          std::make_unique<cursiv::LocalFileSystemProvider>();
    else
      shared.fileSystemProvider =
          std::make_unique<cursiv::EmptyFileSystemProvider>();
  }
};

bool throws(cursiv::FunctionRef<void()> f) {
  try {
    f();
  } catch (...) {
    return true;
  }
  return false;
}

void a_text_becomes_a_parsed_document() {
  World world(false);
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);

  CHECK(d != nullptr);
  CHECK(d->uri == "file:///w/a.ws");
  CHECK(d->state.load() == cursiv::DocumentState::Parsed);
  CHECK(d->parseResult.accepted);
  CHECK(d->hasAst());
  CHECK(!d->parseRecovered());
  // The language routed by extension is set on the text document.
  CHECK(d->textDocument().languageId() == "workspace");
  CHECK(d->textDocument().version() == 0);
  // Not stored: the factory creates, `Documents` stores.
  CHECK(!world.shared.documents->hasDocument("file:///w/a.ws"));

  // The root's parent is the document: walking up a tree ends on it, and that
  // is how any node finds the grammar that gives its element ids meaning.
  CHECK(d->parseResult.value->parent == d.get());
  CHECK(d->parseResult.value->getDocument() == d.get());
  // From a node deeper in, too.
  const cursiv::AstNode* deep = d->parseResult.nodes().back();
  CHECK(deep->getDocument() == d.get());
  // A node built by hand belongs to no document.
  const cursiv::AstNode loose;
  CHECK(loose.getDocument() == nullptr);
}

// A spelling the caller wrote is not the name the document is known by.
void the_uri_is_normalized_once() {
  World world(false);
  const auto d =
      world.factory.fromString(kSource, "FILE:/w/a%2Ews", cursiv::kNoCancel);
  CHECK(d->uri == "file:///w/a.ws");
  CHECK(d->textDocument().uri() == "file:///w/a.ws");
}

void a_language_nobody_registered_has_no_document() {
  World world(false);
  CHECK(throws([&] {
    (void)world.factory.fromString("x", "file:///w/a.txt", cursiv::kNoCancel);
  }));
}

void a_broken_text_is_still_a_document() {
  World world(false);
  const auto d =
      world.factory.fromString("datatype String\nentity A { x  String }\n",
                               "file:///w/a.ws", cursiv::kNoCancel);
  CHECK(d->hasAst());
  CHECK(d->parseRecovered());
  CHECK(!d->parseResult.diagnostics.empty());
}

void a_uri_is_read_from_the_disk_it_names() {
  // The test's own build directory, not bare /tmp: a fixed name there
  // collides between two runs sharing one machine.
  const std::filesystem::path dir =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv_factory_lane";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    std::ofstream out(dir / "a.ws", std::ios::binary);
    out << kSource;
  }
  const std::string uri = cursiv::pathToFileUri((dir / "a.ws").string());

  World world(true);
  const auto d = world.factory.fromUri(uri, cursiv::kNoCancel);
  CHECK(d->uri == uri);
  CHECK(d->textDocument().getText() == kSource);
  CHECK(d->parseResult.accepted);

  // Nothing readable behind it is not a document.
  CHECK(throws([&] {
    (void)world.factory.fromUri(
        cursiv::pathToFileUri((dir / "gone.ws").string()), cursiv::kNoCancel);
  }));
  std::filesystem::remove_all(dir);
}

// A workspace with no disk cannot answer `fromUri`, and says so.
void without_a_disk_a_uri_is_not_readable() {
  World world(false);
  CHECK(throws([&] {
    (void)world.factory.fromUri("file:///w/a.ws", cursiv::kNoCancel);
  }));
}

// A closed document's truth is the disk: an update reads it again, and a
// document nothing readable stands behind keeps the text it holds.
void an_update_reads_the_disk_again() {
  const std::filesystem::path dir =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv_factory_update";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    std::ofstream out(dir / "a.ws", std::ios::binary);
    out << kSource;
  }
  const std::string uri = cursiv::pathToFileUri((dir / "a.ws").string());
  World world(true);
  const auto d = world.factory.fromUri(uri, cursiv::kNoCancel);
  const std::string edited = "datatype Other\n";
  {
    std::ofstream out(dir / "a.ws", std::ios::binary);
    out << edited;
  }
  const auto revision = d->buildRevision;
  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->buildRevision == revision + 1);
  CHECK(d->textDocument().getText() == edited);
  CHECK(d->parseResult.accepted);

  // An open document outranks the disk.
  d->isOpen = true;
  {
    std::ofstream out(dir / "a.ws", std::ios::binary);
    out << kSource;
  }
  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->textDocument().getText() == edited);

  // Gone from the disk, the text held is what there is.
  d->isOpen = false;
  std::filesystem::remove_all(dir);
  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->textDocument().getText() == edited);
}

// The rebuild tears the previous build down: nothing of it survives into the
// next, and the revision moves so a stale key can be told apart.
void an_update_reparses_from_scratch() {
  World world(false);
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);
  d->diagnostics.push_back({});
  d->state = cursiv::DocumentState::Validated;
  const std::uint64_t before = d->buildRevision;

  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->state.load() == cursiv::DocumentState::Parsed);
  // The rebuild re-parents the new root: the old one is gone with its tree.
  CHECK(d->parseResult.value->getDocument() == d.get());
  CHECK(d->diagnostics.empty());
  CHECK(d->buildRevision == before + 1);
  CHECK(d->parseResult.accepted);
  CHECK(d->hasAst());
}

void a_cancelled_token_makes_no_document() {
  World world(false);
  cursiv::CancellationTokenSource source;
  source.request_stop();
  // Typed: the abort is a cancellation, not some other failure in disguise.
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.factory.fromString(kSource, "file:///w/a.ws",
                                   source.get_token());
  }));
}

// A text the client already versioned comes in whole, version kept.
void a_text_document_becomes_a_parsed_document() {
  World world(false);
  const auto d = world.factory.fromTextDocument(
      cursiv::TextDocument::create("file:///w/a.ws", "workspace", 7,
                                   std::string(kSource)),
      cursiv::kNoCancel);
  CHECK(d != nullptr);
  CHECK(d->textDocument().version() == 7);
  CHECK(d->parseResult.accepted && d->hasAst());

  // `create` parses nothing: the document waits at `Changed`, its language
  // resolved and named, for `update` to parse it.
  const auto waiting = world.factory.create(cursiv::TextDocument::create(
      "FILE:/w/b%2Ews", {}, 3, std::string(kSource)));
  CHECK(waiting->uri == "file:///w/b.ws");
  CHECK(waiting->state.load() == cursiv::DocumentState::Changed);
  CHECK(waiting->language != nullptr);
  CHECK(waiting->textDocument().languageId() == "workspace");
  CHECK(waiting->textDocument().version() == 3);
  CHECK(!waiting->hasAst());
  world.factory.update(*waiting, cursiv::kNoCancel);
  CHECK(waiting->state.load() == cursiv::DocumentState::Parsed);
  CHECK(waiting->parseResult.accepted && waiting->hasAst());
}

void from_text_document_preserves_the_buffer_and_client_metadata() {
  World world(false);
  std::string source = kSource;
  source.resize(64 * 1024, ' ');
  for (const std::string_view id : {"", "editor-ws"}) {
    auto input = cursiv::TextDocument::create("FILE:/w/a%2Ews", std::string(id),
                                              7, source);
    const auto buffer =
        reinterpret_cast<std::uintptr_t>(input.getText().data());
    const auto d =
        world.factory.fromTextDocument(std::move(input), cursiv::kNoCancel);
    const auto& text = d->textDocument();
    CHECK(reinterpret_cast<std::uintptr_t>(text.getText().data()) == buffer);
    CHECK(text.getText() == source);
    CHECK(text.languageId() == (id.empty() ? "workspace" : id));
    CHECK(text.version() == 7 && text.uri() == "FILE:/w/a%2Ews");
    CHECK(d->uri == "file:///w/a.ws" && d->language == world.ws);
  }
}

// The LSP layer, which holds the client's newest text, installs it here: same
// object, same id, back to `Changed` with nothing parsed yet.
void an_attached_text_takes_the_document_back_down() {
  World world(false);
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);
  d->state = cursiv::DocumentState::Validated;
  const cursiv::DocumentId id = d->id;

  world.factory.attachTextDocument(
      *d, cursiv::TextDocument::create("file:///w/a.ws", "workspace", 2,
                                       "datatype Fresh\n"));
  CHECK(d->id == id);
  CHECK(d->state.load() == cursiv::DocumentState::Changed);
  CHECK(d->textDocument().getText() == "datatype Fresh\n");
  CHECK(d->textDocument().version() == 2);
}

// An edit moves the document's own text, same object, back to `Changed`; one
// that rewrites its range with the same bytes leaves the document as it was.
void an_edit_moves_the_text_in_place() {
  using Change = cursiv::TextDocumentContentChangeEvent;
  World world(false);
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);
  d->state = cursiv::DocumentState::Validated;
  const cursiv::DocumentId id = d->id;
  const std::string before(d->textDocument().getText());

  const Change same[] = {{cursiv::Range{{0, 0}, {0, 8}}, before.substr(0, 8)}};
  CHECK(!world.factory.updateTextDocument(*d, same, 2));
  CHECK(d->state.load() == cursiv::DocumentState::Validated);
  CHECK(d->textDocument().getText() == before);
  CHECK(d->textDocument().version() == 0);

  const Change edit[] = {{cursiv::Range{{0, 0}, {0, 0}}, "datatype Fresh\n"}};
  CHECK(world.factory.updateTextDocument(*d, edit, 3));
  CHECK(d->id == id);
  CHECK(d->state.load() == cursiv::DocumentState::Changed);
  CHECK(d->textDocument().getText() == "datatype Fresh\n" + before);
  CHECK(d->textDocument().version() == 3);
  CHECK(d->textDocument().offsetAt({1, 0}, cursiv::kNoCancel) == 15);
}

}  // namespace

void run() {
  a_text_becomes_a_parsed_document();
  the_uri_is_normalized_once();
  a_language_nobody_registered_has_no_document();
  a_broken_text_is_still_a_document();
  a_uri_is_read_from_the_disk_it_names();
  without_a_disk_a_uri_is_not_readable();
  an_update_reparses_from_scratch();
  an_update_reads_the_disk_again();
  a_cancelled_token_makes_no_document();
  a_text_document_becomes_a_parsed_document();
  from_text_document_preserves_the_buffer_and_client_metadata();
  an_attached_text_takes_the_document_back_down();
  an_edit_moves_the_text_in_place();
}

}  // namespace document_factory

// What a document answers before anything has been derived from its text: the
// URI it is known by, and the first state.
namespace document {

namespace {

cursiv::TextDocument text(std::string uri) {
  return cursiv::TextDocument::create(std::move(uri), "t", 1, "abc");
}

// The text document names the document, unless the caller names it otherwise.
void the_uri_comes_from_the_text() {
  const cursiv::Document a(text("file:///a"));
  CHECK(a.uri == "file:///a");
  CHECK(a.textDocument().getText() == "abc");

  const cursiv::Document b(text("file:///b"), "file:///override");
  CHECK(b.uri == "file:///override");
}

void a_fresh_document_has_derived_nothing() {
  const cursiv::Document d(text("file:///a"));
  CHECK(d.id == cursiv::kNoDocument);
  CHECK(d.state.load() == cursiv::DocumentState::Changed);
  CHECK(!d.hasAst());
  CHECK(!d.parseResult.accepted);
  CHECK(!d.parseRecovered());
  CHECK(d.diagnostics.empty());
  // No other build shares its revision, one at the same URI included.
  CHECK(d.buildRevision != cursiv::Document(text("file:///a")).buildRevision);
  // The result exists -- it is a value, not a pointer -- and is empty.
  CHECK(d.parseResult.cst().size() == 0);
  CHECK(!static_cast<bool>(d.parseResult));
}

// Every phase writes the field it computes; nothing hands out a setter.
// A conversion that failed is not a document the parser repaired.
void only_syntax_counts_as_recovered() {
  cursiv::Document d(text("file:///a"));
  cursiv::ParseDiagnostic bad;
  bad.kind = cursiv::DiagnosticKind::ConversionError;
  d.parseResult.diagnostics.push_back(bad);
  CHECK(!d.parseRecovered());

  cursiv::ParseDiagnostic bound;
  bound.kind = cursiv::DiagnosticKind::Bounded;
  d.parseResult.diagnostics.push_back(bound);
  CHECK(!d.parseRecovered());

  cursiv::ParseDiagnostic repair;
  repair.kind = cursiv::DiagnosticKind::Deleted;
  d.parseResult.diagnostics.push_back(repair);
  CHECK(d.parseRecovered());
}

void a_phase_writes_its_own_field() {
  cursiv::Document d(text("file:///a"));
  d.state = cursiv::DocumentState::Validated;
  cursiv::Diagnostic bad;
  bad.message = "boom";
  bad.range = cursiv::TextRange{0, 3};
  d.diagnostics.push_back(std::move(bad));
  CHECK(d.state.load() == cursiv::DocumentState::Validated);
  CHECK(d.diagnostics.size() == 1);
  CHECK(d.diagnostics[0].message == "boom");
}

}  // namespace

void run() {
  the_uri_comes_from_the_text();
  a_fresh_document_has_derived_nothing();
  only_syntax_counts_as_recovered();
  a_phase_writes_its_own_field();
}

}  // namespace document

// The store of a workspace's managed documents. Two spellings of one file
// are one id and one document, and an id outlives the document it named.
namespace documents {

namespace {

// A complete container behind a store of its own: the tests below exercise
// the store alone, and every service it reaches is installed, as the registry
// requires of any container a service is reached through.
cursiv::SharedCoreServices& completeShared() {
  static cursiv::SharedCoreServices shared;
  static const bool installed = [] {
    cursiv::installDefaultSharedCoreServices(shared);
    return true;
  }();
  (void)installed;
  return shared;
}

std::shared_ptr<cursiv::Document> document(std::string uri) {
  return std::make_shared<cursiv::Document>(
      cursiv::TextDocument::create(std::move(uri), "t", 1, "abc"));
}

// The held document comes back without the factory being reached for, which
// keeps the common case cheap: a reference naming a file already open.
void get_or_create_returns_the_held_document() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("file:///a/b.t");
  store.addDocument(d);

  CHECK(store.getOrCreateDocument("file:///a/b.t", cursiv::kNoCancel) == d);
}

// Nothing held is nothing to invalidate, and no builder is needed to say so.
void invalidating_an_unknown_uri_yields_nothing() {
  cursiv::DefaultDocuments store{completeShared()};
  CHECK(store.invalidateDocument("file:///nowhere.t") == nullptr);
}

void a_document_is_found_by_uri_and_by_id() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("file:///a/b.t");
  store.addDocument(d);

  CHECK(store.hasDocument("file:///a/b.t"));
  CHECK(store.getDocument("file:///a/b.t") == d);
  CHECK(store.getDocument(d->id) == d);
  CHECK(store.getDocumentUri(d->id) == "file:///a/b.t");
  CHECK(store.all().size() == 1);

  CHECK(!store.hasDocument("file:///a/other.t"));
  CHECK(store.getDocument("file:///a/other.t") == nullptr);
  CHECK(store.getDocumentId("file:///a/other.t") == cursiv::kNoDocument);
  CHECK(store.getDocument(cursiv::kNoDocument) == nullptr);
}

// The store normalizes at every gate, or one file would be two documents.
void one_file_is_one_id_however_it_is_spelled() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("file:///a/b.t");
  store.addDocument(d);

  CHECK(store.getDocument("FILE:/a/b.t") == d);
  CHECK(store.getDocumentId("file:///a/b%2Et") == d->id);
  CHECK(store.getOrCreateDocumentId("file:///a/b.t") == d->id);
  CHECK(store.all().size() == 1);
}

// A scheme has no case, whatever it names: the store's gates and
// `containsUri` agree that both spellings are one document.
void one_scheme_is_one_id_whatever_its_case() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("MEM:///w/a.t");
  store.addDocument(d);

  CHECK(cursiv::containsUri("mem:///w", d->uri));
  CHECK(store.getDocument("mem:///w/a.t") == d);
  CHECK(store.getDocuments("mem:///w").size() == 1);
  CHECK(store.getDocuments("MEM:///w").size() == 1);
  CHECK(store.getOrCreateDocumentId("mem:///w/a.t") == d->id);
  CHECK(support::throws<cursiv::DocumentStoreError>(
      [&] { store.addDocument(document("mem:///w/a.t")); }));
  CHECK(store.all().size() == 1);
}

// A final slash names the same node in the folder index, so the same
// document: one id, and a second document under it is refused.
void a_final_slash_is_one_id() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("mem:///w/a.t");
  store.addDocument(d);

  CHECK(store.getOrCreateDocumentId("mem:///w/a.t/") == d->id);
  CHECK(store.getDocument("mem:///w/a.t/") == d);
  CHECK(support::throws<cursiv::DocumentStoreError>(
      [&] { store.addDocument(document("mem:///w/a.t/")); }));
  CHECK(store.all().size() == 1);
  CHECK(store.getDocuments("mem:///w").size() == 1);
}

// An id can exist before a document does, and still after it is gone: a
// description that outlives its document must stay nameable.
void an_id_outlives_its_document() {
  cursiv::DefaultDocuments store{completeShared()};
  const cursiv::DocumentId named = store.getOrCreateDocumentId("file:///a/b.t");
  CHECK(named != cursiv::kNoDocument);
  CHECK(store.getDocument(named) == nullptr);
  CHECK(!store.hasDocument("file:///a/b.t"));
  CHECK(store.getDocumentUri(named) == "file:///a/b.t");

  // The document gets the id its URI already had.
  const auto d = document("file:///a/b.t");
  store.addDocument(d);
  CHECK(d->id == named);

  const auto removed = store.deleteDocument("file:///a/b.t");
  CHECK(removed == d);
  CHECK(!store.hasDocument("file:///a/b.t"));
  CHECK(store.all().empty());
  // The id still names its URI, and a re-add gets it again.
  CHECK(store.getDocumentUri(named) == "file:///a/b.t");
  CHECK(store.getDocumentId("file:///a/b.t") == named);
  store.addDocument(document("file:///a/b.t"));
  CHECK(store.getDocument(named)->id == named);
}

// The caller holds what it removed: a reader mid-flight is not left dangling.
void a_removed_document_stays_alive_for_its_holder() {
  cursiv::DefaultDocuments store{completeShared()};
  store.addDocument(document("file:///a/b.t"));
  const auto held = store.deleteDocument("file:///a/b.t");
  CHECK(held != nullptr);
  CHECK(held->textDocument().getText() == "abc");
  CHECK(store.deleteDocument("file:///a/b.t") == nullptr);
  CHECK(store.deleteDocument(cursiv::kNoDocument) == nullptr);
}

void ids_are_never_reused() {
  cursiv::DefaultDocuments store{completeShared()};
  const cursiv::DocumentId first = store.getOrCreateDocumentId("file:///a/1.t");
  const cursiv::DocumentId second =
      store.getOrCreateDocumentId("file:///a/2.t");
  CHECK(first != second);
  (void)store.deleteDocument(first);
  CHECK(store.getOrCreateDocumentId("file:///a/3.t") != first);
  CHECK(store.getDocumentUri(first) == "file:///a/1.t");
}

// Refused, for the reason `deleteDocument` states: a silent replacement
// destroys the document while the index rows describing it stand.
void one_uri_is_added_once() {
  cursiv::DefaultDocuments store{completeShared()};
  store.addDocument(document("file:///a/b.t"));
  CHECK(support::throws<cursiv::DocumentStoreError>(
      [&] { store.addDocument(document("file:///a/b.t")); }));
  // ...and the one already held is still the one held.
  CHECK(store.getDocument("file:///a/b.t") != nullptr);
}

// The branch that reaches for the factory: a URI nobody holds is read, built
// into a document, and held from then on -- one read, not two.
void get_or_create_reads_the_disk_when_nothing_is_held() {
  cursiv::SharedCoreServices world;
  auto memory = std::make_unique<cursiv::MemoryFileSystemProvider>();
  memory->addFile("file:///w/a.ws", "datatype A\n");
  world.fileSystemProvider = std::move(memory);
  cursiv::installDefaultSharedCoreServices(world);
  (void)support::add_workspace<cursiv::CoreServices>(world);

  const auto created =
      world.documents->getOrCreateDocument("file:///w/a.ws", cursiv::kNoCancel);
  CHECK(created != nullptr);
  CHECK(created->textDocument().getText() == "datatype A\n");
  CHECK(world.documents->getOrCreateDocument("file:///w/a.ws",
                                             cursiv::kNoCancel) == created);

  // ...and `createDocument` builds from the text it is handed, no disk at all.
  const auto typed = world.documents->createDocument(
      "file:///w/b.ws", "datatype B\n", cursiv::kNoCancel);
  CHECK(typed != nullptr);
  CHECK(typed->textDocument().getText() == "datatype B\n");
  CHECK(world.documents->getDocument("file:///w/b.ws") == typed);
}

// A folder is a prefix: its documents come back together, and deleting it
// takes them and nobody else's.
void a_folder_answers_and_deletes_as_one() {
  cursiv::DefaultDocuments store{completeShared()};
  store.addDocument(document("file:///w/a/x.t"));
  store.addDocument(document("file:///w/a/y.t"));
  store.addDocument(document("file:///w/b/z.t"));

  CHECK(store.getDocuments("file:///w/a").size() == 2);
  CHECK(store.getDocuments("file:///w").size() == 3);

  const auto gone = store.deleteDocuments("file:///w/a");
  CHECK(gone.size() == 2);
  CHECK(store.getDocuments("file:///w/a").empty());
  CHECK(store.getDocument("file:///w/b/z.t") != nullptr);
}

// A listing and a folder query cost the documents held, not every URI ever
// named; `all` lists them in the order their ids were made.
void a_listing_walks_the_held_documents_only() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto first = document("file:///w/first.t");
  store.addDocument(first);
  for (int i = 0; i < 40'000; ++i) {
    const std::string uri = "file:///w/gone/" + std::to_string(i) + ".t";
    store.addDocument(document(uri));
    CHECK(store.deleteDocument(uri) != nullptr);
  }
  (void)store.getOrCreateDocumentId("file:///w/gone/named.t");
  const auto last = document("file:///w/last.t");
  store.addDocument(last);
  const auto back = document("file:///w/gone/7.t");
  store.addDocument(back);
  // A document at the folder's own URI leaves alone what is under it.
  store.addDocument(document("file:///w/gone"));
  CHECK(store.deleteDocument("file:///w/gone") != nullptr);

  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 5'000; ++i) {
    CHECK(store.all() == std::vector{first, back, last});
    CHECK(store.getDocuments("file:///w/gone") == std::vector{back});
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));

  CHECK(store.deleteDocuments("file:///w/gone") == std::vector{back});
  CHECK(store.all() == std::vector{first, last});
  CHECK(store.getDocumentUri(back->id) == "file:///w/gone/7.t");
}

}  // namespace

void run() {
  a_document_is_found_by_uri_and_by_id();
  get_or_create_returns_the_held_document();
  invalidating_an_unknown_uri_yields_nothing();
  one_file_is_one_id_however_it_is_spelled();
  one_scheme_is_one_id_whatever_its_case();
  a_final_slash_is_one_id();
  an_id_outlives_its_document();
  a_removed_document_stays_alive_for_its_holder();
  ids_are_never_reused();
  one_uri_is_added_once();
  get_or_create_reads_the_disk_when_nothing_is_held();
  a_folder_answers_and_deletes_as_one();
  a_listing_walks_the_held_documents_only();
}

}  // namespace documents

// How a workspace reads what it did not open: a `file:` URI names a path
// or the read fails, and nothing is ever guessed from a URI it cannot resolve.
namespace file_system_provider {

namespace {

// Every read fails and nothing exists -- what an embedder installs when
// documents only ever arrive as text.
void an_empty_workspace_has_no_disk() {
  const cursiv::EmptyFileSystemProvider fs;
  CHECK(!fs.exists("file:///a/b.txt"));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile("file:///a/b.txt"); }));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readBinary("file:///a/b.txt"); }));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.stat("file:///a/b.txt"); }));
  // Not an error: an empty workspace has directories with nothing in them.
  CHECK(fs.readDirectory("file:///a").empty());
}

void a_uri_that_names_no_path_is_a_failed_read() {
  const cursiv::LocalFileSystemProvider fs;
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile("http://example.com/a.txt"); }));
  CHECK(!fs.exists("http://example.com/a.txt"));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.stat("untitled:one"); }));
}

// A name past ASCII reads back, and every URI spells it in UTF-8.
void a_name_past_ascii_reads_back() {
  const std::filesystem::path dir =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv_fs_utf8";
  std::filesystem::remove_all(dir);
  const std::filesystem::path folder =
      dir / std::filesystem::path(u8"caf\u00e9");
  std::filesystem::create_directories(folder);
  {
    std::ofstream out(folder / std::filesystem::path(u8"\u00e9.txt"));
    out << "hello";
  }
  const cursiv::LocalFileSystemProvider fs;
  const std::string folderUri =
      cursiv::pathToFileUri(dir.string()) + "/caf%C3%A9";
  const std::string fileUri = folderUri + "/%C3%A9.txt";
  CHECK(cursiv::pathToFileUri(dir.string() + "/caf\xC3\xA9") == folderUri);
  CHECK(fs.stat(folderUri).isDirectory);
  CHECK(fs.readFile(fileUri) == "hello");
  const auto nodes = fs.readDirectory(folderUri);
  CHECK(nodes.size() == 1 && nodes.front().uri == fileUri);
  std::filesystem::remove_all(dir);
}

void what_is_on_disk_reads_back() {
  // The test's own build directory, not bare /tmp: a fixed name there
  // collides between two runs sharing one machine.
  const std::filesystem::path dir =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv_fs_lane";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "sub");
  {
    std::ofstream out(dir / "a.txt");
    out << "hello";
  }

  const cursiv::LocalFileSystemProvider fs;
  const std::string fileUri = cursiv::pathToFileUri((dir / "a.txt").string());
  const std::string dirUri = cursiv::pathToFileUri(dir.string());

  CHECK(fs.exists(fileUri));
  CHECK(fs.readFile(fileUri) == "hello");
  CHECK(fs.readBinary(fileUri).size() == 5);
  const cursiv::LocalFileSystemProvider limited(4);
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)limited.readFile(fileUri); }));
  CHECK(limited.readBinary(fileUri).size() == 5);
  CHECK(cursiv::LocalFileSystemProvider(5).readFile(fileUri) == "hello");

  const cursiv::FileSystemNode node = fs.stat(fileUri);
  CHECK(node.isFile);
  CHECK(!node.isDirectory);
  // The URI it reports is the canonical one, whatever spelling came in.
  CHECK(node.uri == fileUri);
  CHECK(fs.stat(dirUri).isDirectory);

  // Absent is false, not an error.
  CHECK(!fs.exists(cursiv::pathToFileUri((dir / "nope.txt").string())));
  CHECK(support::throws<cursiv::FileSystemError>([&] {
    (void)fs.readFile(cursiv::pathToFileUri((dir / "nope.txt").string()));
  }));
  // A folder is not readable as a file, and says so as this interface does.
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile(dirUri); }));

  const std::vector<cursiv::FileSystemNode> entries = fs.readDirectory(dirUri);
  CHECK(entries.size() == 2);
  bool sawFile = false, sawDir = false;
  for (const cursiv::FileSystemNode& e : entries) {
    sawFile = sawFile || (e.isFile && e.uri == fileUri);
    sawDir = sawDir || e.isDirectory;
  }
  CHECK(sawFile);
  CHECK(sawDir);

  // A link to the parent is an entry, not a folder to traverse again. A link
  // is neither a file nor a folder, listed or asked alone: the scan and an
  // event about it see the same entry.
  std::error_code symlinkError;
  std::filesystem::create_directory_symlink(dir, dir / "sub" / "loop",
                                            symlinkError);
  if (!symlinkError) {
    const auto linked =
        fs.readDirectory(cursiv::pathToFileUri((dir / "sub").string()));
    CHECK(linked.size() == 1);
    CHECK(!linked.front().isDirectory && !linked.front().isFile);
    const cursiv::FileSystemNode loop = fs.stat(linked.front().uri);
    CHECK(!loop.isDirectory && !loop.isFile);
  }
  std::filesystem::create_symlink(dir / "a.txt", dir / "sub" / "b.ws",
                                  symlinkError);
  if (!symlinkError) {
    const cursiv::FileSystemNode link =
        fs.stat(cursiv::pathToFileUri((dir / "sub" / "b.ws").string()));
    CHECK(!link.isDirectory && !link.isFile);
  }

  std::filesystem::remove_all(dir);
}

// An escaped NUL names no file: the system call would stop at it and read
// the file whose name ends there, under the URI of another.
void an_escaped_nul_names_no_file() {
  const std::filesystem::path dir =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv_fs_nul";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    std::ofstream(dir / "secret") << "not a .ws file";
  }
  const std::string uri =
      cursiv::pathToFileUri((dir / "secret").string()) + "%00.ws";
  CHECK(!cursiv::fileUriToPath(uri).has_value());
  const cursiv::LocalFileSystemProvider fs;
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile(uri); }));
  std::filesystem::remove_all(dir);
}

#if defined(__linux__)
void size_is_a_hint_and_read_errors_are_reported() {
  const cursiv::LocalFileSystemProvider fs;
  // procfs exposes regular files whose advertised size is zero. No timing
  // dependency is needed to exercise a read beyond the initial allocation.
  if (std::filesystem::exists("/proc/self/status")) {
    CHECK(std::filesystem::file_size("/proc/self/status") == 0);
    CHECK(fs.readFile("file:///proc/self/status").starts_with("Name:"));
    CHECK(support::throws<cursiv::FileSystemError>([] {
      (void)cursiv::LocalFileSystemProvider(16).readFile(
          "file:///proc/self/status");
    }));
    CHECK(!fs.readBinary("file:///proc/self/status").empty());
  }
  // Reading the unmapped zero page fails with EIO, after open succeeds.
  if (std::filesystem::exists("/proc/self/mem"))
    CHECK(support::throws<cursiv::FileSystemError>(
        [&] { (void)fs.readBinary("file:///proc/self/mem"); }));
}
#endif

}  // namespace

void run() {
  an_empty_workspace_has_no_disk();
  a_uri_that_names_no_path_is_a_failed_read();
  what_is_on_disk_reads_back();
  a_name_past_ascii_reads_back();
  an_escaped_nul_names_no_file();
#if defined(__linux__)
  size_is_a_hint_and_read_errors_are_reported();
#endif
}

}  // namespace file_system_provider

// What the whole workspace knows: the symbols each document exports, and
// the references each one holds -- the inverse of the linker's edge.
namespace index_manager {

namespace {

struct World : support::CoreWorkspace {
  // A document taken all the way to `IndexedReferences`.
  std::shared_ptr<cursiv::Document> built(const std::string& uri,
                                          std::string text) const {
    auto document = shared.documentFactory->fromString(
        std::move(text), std::move(uri), cursiv::kNoCancel);
    shared.documents->addDocument(document);
    shared.indexManager->updateContent(*document, cursiv::kNoCancel);
    document->localSymbols =
        ws->scopeComputation->collectLocalSymbols(*document, cursiv::kNoCancel);
    ws->linker->link(*document, cursiv::kNoCancel);
    shared.indexManager->updateReferences(*document, cursiv::kNoCancel);
    document->state = cursiv::DocumentState::IndexedReferences;
    return document;
  }

  std::vector<std::string> exported(
      const cursiv::AstTypeTag* type = nullptr) const {
    std::vector<std::string> names;
    (void)shared.indexManager->visitElements(
        type, {}, [&names](const cursiv::AstNodeDescription& d) {
          names.emplace_back(d.name);
          return true;
        });
    return names;
  }
};

bool has(const std::vector<std::string>& all, std::string_view name) {
  for (const std::string& one : all)
    if (one == name) return true;
  return false;
}

void a_document_exports_its_top_level() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "datatype String\nentity Person { age : String }\n");

  const std::vector<std::string> names = world.exported();
  CHECK(has(names, "String"));
  CHECK(has(names, "Person"));
  CHECK(!has(names, "age"));  // a feature: not exported
  (void)document;
}

void a_type_filter_includes_derived_types() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "datatype String\nentity Person { age : String }\n");
  const auto types = world.exported(&cursiv::kAstTypeTag<ws::ast::Type>);
  CHECK(types.size() == 2);
  CHECK(has(types, "String") && has(types, "Person"));
  const auto datatypes =
      world.exported(&cursiv::kAstTypeTag<ws::ast::DataType>);
  CHECK(datatypes.size() == 1 && has(datatypes, "String"));
  CHECK(world.exported(&cursiv::kAstTypeTag<ws::ast::Feature>).empty());
}

void a_nested_lookup_sees_updated_exports_during_a_visit() {
  const World world;
  auto& index = *world.shared.indexManager;
  CHECK(index.findByName({"Same", true}) == nullptr);
  const auto first = world.built("file:///a.ws", "datatype Same");
  const auto second = world.built("file:///b.ws", "datatype Same");
  CHECK(world.exported().size() == 2);

  std::vector<cursiv::DocumentId> visited;
  CHECK(index.visitByName({"Same", true}, [&](const auto& entry) {
    visited.push_back(entry.documentId);
    if (entry.documentId == first->id) {
      CHECK(index.removeContent(second->id));
      CHECK(world.exported().size() == 1);
      unsigned matches = 0;
      CHECK(index.visitByName({"Same", true}, [&](const auto& current) {
        CHECK(current.documentId == first->id);
        ++matches;
        return true;
      }));
      CHECK(matches == 1);
    }
    return true;
  }));
  CHECK((visited == std::vector{first->id, second->id}));
}

void homonyms_follow_normalized_uri_order() {
  for (unsigned permutation = 0; permutation < 4; ++permutation) {
    const World world;
    const auto first = world.shared.documentFactory->fromString(
        "datatype Same\ndatatype Same\ndatatype FirstOnly\n", "file:/a.ws",
        cursiv::kNoCancel);
    const auto second = world.shared.documentFactory->fromString(
        "datatype Same\ndatatype SecondOnly\n", "file:///b.ws",
        cursiv::kNoCancel);
    CHECK(first->uri == "file:///a.ws");
    const bool reverseIds = (permutation & 1) != 0;
    world.shared.documents->addDocument(reverseIds ? second : first);
    world.shared.documents->addDocument(reverseIds ? first : second);
    CHECK((first->id < second->id) != reverseIds);

    auto& index = *world.shared.indexManager;
    const bool reversePublication = (permutation & 2) != 0;
    index.updateContent(reversePublication ? *second : *first,
                        cursiv::kNoCancel);
    index.updateContent(reversePublication ? *first : *second,
                        cursiv::kNoCancel);
    const auto firstExports =
        world.ws->scopeComputation->collectExportedSymbols(*first,
                                                           cursiv::kNoCancel);
    const auto secondExports =
        world.ws->scopeComputation->collectExportedSymbols(*second,
                                                           cursiv::kNoCancel);
    CHECK(firstExports.size() == 3 && secondExports.size() == 2);
    if (firstExports.size() != 3 || secondExports.size() != 2) continue;

    using Symbol = std::pair<cursiv::DocumentId, cursiv::NodeId>;
    const std::vector<Symbol> expected = {
        {first->id, firstExports[0].symbolId},
        {first->id, firstExports[1].symbolId},
        {second->id, secondExports[0].symbolId}};
    const auto checkOrder = [&] {
      const auto* found = index.findByName({"Same", true});
      CHECK(found != nullptr);
      if (found != nullptr)
        CHECK(Symbol(found->documentId, found->symbolId) == expected.front());

      std::vector<Symbol> matches;
      CHECK(index.visitByName(
          {"Same", true}, [&](const cursiv::AstNodeDescription& description) {
            matches.emplace_back(description.documentId, description.symbolId);
            return true;
          }));
      CHECK(matches == expected);

      const cursiv::DocumentId documents[] = {second->id, first->id};
      std::vector<std::string> names;
      CHECK(index.visitElements(
          nullptr, documents,
          [&](const cursiv::AstNodeDescription& description) {
            names.emplace_back(description.name);
            return true;
          }));
      CHECK((names == std::vector<std::string>{"Same", "Same", "FirstOnly",
                                               "Same", "SecondOnly"}));
    };
    checkOrder();
    index.updateContent(*second, cursiv::kNoCancel);
    index.updateContent(*first, cursiv::kNoCancel);
    checkOrder();
    for (int i = 0; i < 40; ++i)
      (void)world.built("file:///extra" + std::to_string(i) + ".ws",
                        "datatype Extra");
    checkOrder();
    CHECK(index.removeContent(first->id));
    const auto* remaining = index.findByName({"Same", true});
    CHECK(remaining != nullptr && remaining->documentId == second->id);
    index.updateContent(*first, cursiv::kNoCancel);
    checkOrder();
  }
}

// A fresh view fills its shards on demand, from whichever reader needs one
// first: readers racing on the same snapshot must each see all of it.
void racing_readers_see_the_whole_view() {
  const World world;
  std::vector<std::shared_ptr<cursiv::Document>> documents;
  for (int i = 0; i < 64; ++i)
    documents.push_back(
        world.built("file:///d" + std::to_string(i) + ".ws",
                    "datatype Same\ndatatype T" + std::to_string(i) + "\n"));
  const auto& index = *world.shared.indexManager;
  std::atomic<int> wrong{0};
  world.shared.taskScheduler->parallelFor(
      cursiv::CancellationToken{}, std::views::iota(0, 32), [&](int) {
        for (int i = 0; i < 64; ++i) {
          const auto* found = index.findByName({"T" + std::to_string(i), true});
          if (found == nullptr || found->documentId != documents[i]->id)
            ++wrong;
        }
        const auto* same = index.findByName({"Same", true});
        if (same == nullptr || same->documentId != documents.front()->id)
          ++wrong;
      });
  CHECK(wrong == 0);
}

// A writer clears the view while readers fill its shards: every answer is
// whole. The writer rewrites the rows read, so an answer is used inside the
// view only.
void readers_fill_a_view_a_writer_clears() {
  const World world;
  std::vector<std::shared_ptr<cursiv::Document>> documents;
  for (int i = 0; i < 48; ++i) {
    std::string text = "datatype Same\n";
    for (int k = 0; k < 16; ++k)
      text += "datatype N" + std::to_string(i) + "_" + std::to_string(k) + "\n";
    documents.push_back(
        world.built("file:///d" + std::to_string(i) + ".ws", std::move(text)));
  }
  auto& index = *world.shared.indexManager;
  std::atomic<bool> stop{false};
  std::atomic<int> wrong{0};
  std::vector<std::jthread> readers;
  for (unsigned r = 0; r < 4; ++r)
    readers.emplace_back([&, r] {
      unsigned x = 12345u + r;
      while (!stop.load()) {
        x = x * 1103515245u + 12345u;
        const unsigned i = (x >> 8) % 48;
        const std::string name =
            "n" + std::to_string(i) + "_" + std::to_string((x >> 16) % 16);
        if (index.findByName({name, false}) == nullptr) ++wrong;
        bool right = false;
        (void)index.visitByName({name, false},
                                [&](const cursiv::AstNodeDescription& d) {
                                  right = d.documentId == documents[i]->id;
                                  return false;
                                });
        if (!right) ++wrong;
        int same = 0;
        (void)index.visitByName({"SAME", false},
                                [&same](const cursiv::AstNodeDescription&) {
                                  ++same;
                                  return true;
                                });
        if (same != 48) ++wrong;
      }
    });
  for (unsigned w = 0; w < 400; ++w)
    index.updateContent(*documents[w % 48], cursiv::kNoCancel);
  stop = true;
  readers.clear();
  CHECK(wrong == 0);
}

// Each visit sees all of a source's references or none of them.
void readers_build_the_inverse_view_beside_its_writer() {
  const World world;
  const auto target = world.built("file:///t.ws", "datatype T\n");
  std::vector<std::shared_ptr<cursiv::Document>> users;
  for (int i = 0; i < 16; ++i)
    users.push_back(
        world.built("file:///u" + std::to_string(i) + ".ws",
                    "entity E" + std::to_string(i) + " { a : T\n b : T }\n"));
  auto& index = *world.shared.indexManager;
  cursiv::NodeId symbol = cursiv::kNoNode;
  (void)index.visitElements(nullptr, {},
                            [&](const cursiv::AstNodeDescription& d) {
                              if (d.name == "T") symbol = d.symbolId;
                              return symbol == cursiv::kNoNode;
                            });
  CHECK(symbol != cursiv::kNoNode);
  const auto count = [&] {
    std::size_t rows = 0;
    (void)index.visitReferences({target->id, symbol}, cursiv::kNoCancel,
                                [&rows](const cursiv::ReferenceDescription&) {
                                  ++rows;
                                  return true;
                                });
    return rows;
  };
  CHECK(count() == 32);

  std::atomic<bool> stop{false};
  std::atomic<int> wrong{0};
  std::vector<std::jthread> readers;
  for (int r = 0; r < 4; ++r)
    readers.emplace_back([&] {
      while (!stop.load()) {
        const std::size_t rows = count();
        if (rows != 32 && rows != 30) ++wrong;
      }
    });
  // Right after its own write, the writer finds what it wrote.
  for (int w = 0; w < 300; ++w) {
    (void)index.removeReferences(users.front()->id);
    index.updateReferences(*users.front(), cursiv::kNoCancel);
    if (count() != 32) ++wrong;
  }
  stop = true;
  readers.clear();
  CHECK(wrong == 0);
  CHECK(count() == 32);
}

// The inverse edge: who points at this symbol.
void a_symbol_knows_what_points_at_it() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "datatype String\nentity Person { age : String }\n");

  // The `String` datatype is what `age : String` names.
  const cursiv::AstNode* const target =
      document->parseResult.references->handles.front().owner;
  CHECK(&cursiv::rootOf(*target) == document->parseResult.value);

  const cursiv::AstNodeDescription* string = nullptr;
  (void)world.shared.indexManager->visitElements(
      nullptr, {}, [&string](const cursiv::AstNodeDescription& d) {
        if (d.name == "String") string = &d;
        return string == nullptr;
      });
  CHECK(string != nullptr);

  std::vector<cursiv::ReferenceDescription> incoming;
  (void)world.shared.indexManager->visitReferences(
      {string->documentId, string->symbolId}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        incoming.push_back(row);
        return true;
      });
  CHECK(incoming.size() == 1);
  CHECK(incoming.front().isLocal());
  // `Feature::type` names one target, not several.
  CHECK(!incoming.front().multiReference);
  CHECK(incoming.front().sourceDocumentId == document->id);
  CHECK(document->textDocument().getText().substr(
            incoming.front().sourceBegin,
            incoming.front().sourceEnd - incoming.front().sourceBegin) ==
        "String");

  // A document indexed for the first time is seen by the next read: the view
  // read above does not outlive it.
  const cursiv::DocumentId declaring = string->documentId;
  const cursiv::NodeId symbol = string->symbolId;
  const auto other =
      world.built("file:///b.ws", "entity Other { f : String }\n");
  std::size_t now = 0;
  (void)world.shared.indexManager->visitReferences(
      {declaring, symbol}, cursiv::kNoCancel,
      [&now](const cursiv::ReferenceDescription&) {
        ++now;
        return true;
      });
  CHECK(now == 2);

  // The rows stay in source order as a document stops pointing at the symbol
  // and points at it again.
  const auto third =
      world.built("file:///c.ws", "entity Third { g : String }\n");
  const auto sources = [&] {
    std::vector<cursiv::DocumentId> found;
    (void)world.shared.indexManager->visitReferences(
        {declaring, symbol}, cursiv::kNoCancel,
        [&found](const cursiv::ReferenceDescription& row) {
          found.push_back(row.sourceDocumentId);
          return true;
        });
    return found;
  };
  const std::vector all{document->id, other->id, third->id};
  for (const auto source : all) {
    CHECK(!world.shared.indexManager->visitReferences(
        {declaring, symbol, source}, cursiv::kNoCancel,
        [&](const cursiv::ReferenceDescription& row) {
          CHECK(row.sourceDocumentId == source);
          return false;
        }));
  }
  // A nested query sees the removal while the outer visit keeps its sources.
  std::vector<cursiv::DocumentId> visited;
  CHECK(world.shared.indexManager->visitReferences(
      {declaring, symbol}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        visited.push_back(row.sourceDocumentId);
        if (row.isLocal()) {
          CHECK(world.shared.indexManager->removeReferences(other->id));
          CHECK(sources() == (std::vector{document->id, third->id}));
          CHECK(world.shared.indexManager->visitReferences(
              {declaring, symbol, other->id}, cursiv::kNoCancel,
              [](const cursiv::ReferenceDescription&) { return false; }));
        }
        return true;
      }));
  CHECK(visited == all);
  world.shared.indexManager->updateReferences(*other, cursiv::kNoCancel);
  CHECK(sources() == all);

  // A symbol nobody names has no incoming edge.
  CHECK(world.shared.indexManager->visitReferences(
      {document->id, cursiv::kNoNode}, cursiv::kNoCancel,
      [](const cursiv::ReferenceDescription&) { return false; }));
}

// Incoming rows follow the source's text, though its provider lists the
// feature's reference before the `extends` written ahead of it.
void incoming_rows_follow_the_text() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "entity B {}\nentity E extends B { f : B }\n");
  const auto described =
      world.ws->referenceDescriptionProvider->createDescriptions(
          *document, cursiv::kNoCancel);
  CHECK(!std::ranges::is_sorted(
      described.byTarget.at(document->id) | std::views::join, {},
      &cursiv::ReferenceSite::sourceBegin));
  const auto* model = document->parseResult.valueAs<ws::ast::Workspace>();
  std::vector<cursiv::TextOffset> sites;
  (void)world.shared.indexManager->visitReferences(
      {document->id, model->elements[0]->cstNodeId}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        sites.push_back(row.sourceBegin);
        return true;
      });
  CHECK(sites.size() == 2);
  CHECK(std::ranges::is_sorted(sites));
}

// A symbol can span several batches. Each batch can also be ordered
// internally while the boundary between two batches is out of order.
void a_symbol_can_span_reference_batches() {
  struct Provider final : cursiv::ReferenceDescriptionProvider {
    bool reversed = false;
    cursiv::ReferenceDescriptions createDescriptions(
        const cursiv::Document& document,
        const cursiv::CancellationToken&) const override {
      cursiv::ReferenceDescriptions result;
      auto& batches = result.byTarget[document.id];
      batches = {
          {{0, 1, 1}, {2, 3, 4}}, {}, {{4, 5, 4}}, {{6, 7, 4}, {8, 9, 7}}};
      if (reversed) std::ranges::reverse(batches);
      return result;
    }
  };

  const World world;
  auto provider = std::make_unique<Provider>();
  auto& source = *provider;
  world.ws->referenceDescriptionProvider = std::move(provider);
  const auto document = world.built("file:///batches.ws", "datatype T");
  const auto& index = *world.shared.indexManager;
  const auto offsets = [&](cursiv::NodeId symbol) {
    std::vector<cursiv::TextOffset> found;
    CHECK(index.visitReferences({document->id, symbol}, cursiv::kNoCancel,
                                [&](const cursiv::ReferenceDescription& row) {
                                  found.push_back(row.sourceBegin);
                                  return true;
                                }));
    return found;
  };
  const std::vector<cursiv::TextOffset> expected{2, 4, 6};
  CHECK(offsets(4) == expected);
  CHECK(offsets(0).empty());
  CHECK(offsets(3).empty());
  CHECK(offsets(5).empty());
  CHECK(offsets(8).empty());

  // A filtered visit keeps its source alive across removal.
  std::vector<cursiv::TextOffset> visited;
  CHECK(index.visitReferences(
      {document->id, 4, document->id}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        if (visited.empty())
          CHECK(world.shared.indexManager->removeReferences(document->id));
        visited.push_back(row.sourceBegin);
        return true;
      }));
  CHECK(visited == expected);
  CHECK(offsets(4).empty());

  source.reversed = true;
  world.shared.indexManager->updateReferences(*document, cursiv::kNoCancel);
  CHECK(offsets(4) == expected);
  CHECK(offsets(7) == std::vector<cursiv::TextOffset>{8});
}

void large_reference_visits_can_be_cancelled_and_retried() {
  const World world;
  constexpr int kCount = 4096;
  std::string text = "datatype T\nentity E {\n";
  for (int i = 0; i < kCount; ++i) text += "f" + std::to_string(i) + " : T\n";
  text += "}\n";
  const auto document = world.built("file:///refs.ws", text);
  const auto* model = document->parseResult.valueAs<ws::ast::Workspace>();
  const auto target = model->elements.front()->cstNodeId;
  const auto visit = [&](const cursiv::CancellationToken& token, auto&& hit) {
    (void)world.shared.indexManager->visitReferences(
        {document->id, target}, token,
        [&](const cursiv::ReferenceDescription&) {
          hit();
          return true;
        });
  };
  const auto window = [&](const cursiv::CancellationToken& token, auto&& hit) {
    document->parseResult.references->visitIn(
        0, static_cast<cursiv::TextOffset>(text.size()), token,
        [&](auto, auto, const auto&, bool) { hit(); },
        [](auto, auto, auto, const auto&) { CHECK(false); });
  };
  const auto check = [&](auto&& walk) {
    cursiv::CancellationTokenSource stop;
    int seen = 0;
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      walk(stop.get_token(), [&] {
        if (++seen == 1) stop.request_stop();
      });
    }));
    CHECK(seen > 0 && seen < kCount);
    seen = 0;
    CHECK(support::throws<cursiv::OperationCancelled>(
        [&] { walk(stop.get_token(), [&] { ++seen; }); }));
    CHECK(seen == 0);
    walk(cursiv::kNoCancel, [&] { ++seen; });
    CHECK(seen == kCount);
  };
  check(visit);
  check(window);
}

// Removing a document takes both halves with it.
void removing_a_document_forgets_it() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "datatype String\nentity Person { age : String }\n");
  CHECK(!world.exported().empty());

  CHECK(world.shared.indexManager->remove(document->id));
  CHECK(world.exported().empty());
  // Nothing left to remove.
  CHECK(!world.shared.indexManager->remove(document->id));
}

// A change rebuilds only what pointed at it.
void only_what_points_at_a_change_is_affected() {
  const World world;
  const auto a = world.built("file:///a.ws", "datatype String\n");
  const auto b =
      world.built("file:///b.ws", "datatype Other\nentity E { f : Other }\n");

  // `b` names only its own symbols, so `a` changing leaves it alone.
  const std::unordered_set<cursiv::DocumentId> changed = {a->id};
  CHECK(world.shared.indexManager->affectedDocuments(changed).empty());
  // ...and a local edge is not what affects it: its own change resets it
  // whole, before this is ever asked.
  const std::unordered_set<cursiv::DocumentId> itself = {b->id};
  CHECK(world.shared.indexManager->affectedDocuments(itself).empty());
}

void affected_checks_resolve_target_mask_collisions() {
  const World world;
  for (unsigned i = 0; i < 63; ++i)
    (void)world.shared.documents->getOrCreateDocumentId(
        "file:///reserved" + std::to_string(i) + ".ws");
  const auto target = world.built("file:///target.ws", "datatype Remote\n");
  const auto dependent = world.built(
      "file:///dependent.ws",
      "datatype Local\nentity Use { remote : Remote local : Local }\n");
  const auto targetId = static_cast<std::uint32_t>(target->id);
  CHECK((targetId & 63) == 63);
  cursiv::DocumentId collision = cursiv::kNoDocument;
  for (unsigned i = 0; i < 64; ++i) {
    const auto id = world.shared.documents->getOrCreateDocumentId(
        "file:///collision" + std::to_string(i) + ".ws");
    if ((static_cast<std::uint32_t>(id) & 63) == (targetId & 63)) {
      collision = id;
      break;
    }
  }
  CHECK(collision != cursiv::kNoDocument && collision != target->id);
  auto& index = *world.shared.indexManager;
  CHECK(index.affectedDocuments({collision}).empty());
  CHECK(index.affectedDocuments({dependent->id}).empty());
  CHECK(index.affectedDocuments({collision, dependent->id}).empty());
  const auto affected = index.affectedDocuments({target->id});
  CHECK(index.indexedDocumentCount() == 2);
  CHECK(affected == std::unordered_set{dependent->id});
  CHECK(index.affectedDocuments({collision, target->id, dependent->id}) ==
        affected);
  CHECK(index.removeReferences(dependent->id));
  const auto removed = index.affectedDocuments({target->id});
  CHECK(index.indexedDocumentCount() == 1 && removed.empty());
  index.updateReferences(*dependent, cursiv::kNoCancel);
  CHECK(index.affectedDocuments({target->id}) == affected);
  CHECK(index.affectedDocuments({collision}).empty());
}

void repeated_targets_and_changes_reach_only_their_importers() {
  const World world;
  std::vector<std::shared_ptr<cursiv::Document>> exports;
  std::string fields;
  for (int i = 0; i < 80; ++i) {
    const auto name = "T" + std::to_string(i);
    exports.push_back(
        world.built("file:///" + name + ".ws", "datatype " + name + "\n"));
    fields += " a" + std::to_string(i) + " : " + name;
  }
  const auto other = world.built("file:///other.ws", "datatype Other\n");
  const auto user = world.built("file:///user.ws",
                                "entity E {" + fields + " b : T0 c : T79 }");
  auto& index = *world.shared.indexManager;
  const std::unordered_set expected{user->id};
  for (const auto& target : exports)
    CHECK(index.affectedDocuments({target->id}) == expected);
  index.updateContent(*other, cursiv::kNoCancel);
  CHECK(index.affectedDocuments({}).empty());
  index.updateContent(*exports.back(), cursiv::kNoCancel);
  CHECK(index.affectedDocuments({}) == expected);
  index.updateReferences(*user, cursiv::kNoCancel);
  for (const auto& target : exports)
    index.updateContent(*target, cursiv::kNoCancel);
  CHECK(index.affectedDocuments({}) == expected);
  CHECK(index.remove(user->id));
  for (const auto& target : exports)
    CHECK(index.affectedDocuments({target->id}).empty());
}

void imported_names_follow_reference_removal_and_replacement() {
  const World world;
  const auto x = world.built("file:///x.ws", "datatype X\n");
  const auto y = world.built("file:///y.ws", "datatype Y\n");
  const auto a = world.built("file:///a.ws", "entity A { x : X y : Y }\n");
  const auto b = world.built("file:///b.ws", "entity B { x : X y : Y }\n");
  const auto c = world.built("file:///c.ws", "entity C { x : X }\n");
  const auto d = world.built("file:///d.ws", "entity D { y : Y }\n");
  auto& index = *world.shared.indexManager;
  const auto checkAffected = [&](const cursiv::Document& exporter,
                                 cursiv::DocumentId expected) {
    index.updateContent(exporter, cursiv::kNoCancel);
    const auto affected = index.affectedDocuments({});
    for (const auto& document : {a, b, c, d})
      CHECK(affected.contains(document->id) == (document->id == expected));
  };

  index.updateReferences(*a, cursiv::kNoCancel);
  CHECK(index.removeReferences(b->id));
  CHECK(index.removeReferences(a->id));
  checkAffected(*x, c->id);
  index.updateReferences(*c, cursiv::kNoCancel);
  checkAffected(*y, d->id);
  index.updateReferences(*d, cursiv::kNoCancel);

  index.updateReferences(*b, cursiv::kNoCancel);
  CHECK(index.removeReferences(c->id));
  CHECK(index.removeReferences(d->id));
  checkAffected(*x, b->id);
  index.updateReferences(*b, cursiv::kNoCancel);
  checkAffected(*y, b->id);
  index.updateReferences(*b, cursiv::kNoCancel);
  CHECK(index.removeReferences(b->id));
  checkAffected(*x, cursiv::kNoDocument);
  checkAffected(*y, cursiv::kNoDocument);
}

// One table, both policies: the by-name index is keyed case-folded, the
// query's `caseSensitive` picks the comparison, and every symbol keeps its
// spelling.
void one_table_answers_both_policies() {
  const World world;
  const auto document = world.built(
      "file:///case.ws",
      "datatype STRING\ndatatype String\nentity Owner { f : String }\n");
  (void)document;
  const cursiv::IndexManager& index = *world.shared.indexManager;
  // Exact: each spelling answers for itself, and only for itself.
  const cursiv::AstNodeDescription* exact = index.findByName({"String", true});
  CHECK(exact != nullptr && exact->name == "String");
  exact = index.findByName({"STRING", true});
  CHECK(exact != nullptr && exact->name == "STRING");
  CHECK(index.findByName({"StrinG", true}) == nullptr);

  // Folded: the first spelling in export order answers for the class.
  const cursiv::AstNodeDescription* folded =
      index.findByName({"StrinG", false});
  CHECK(folded != nullptr && folded->name == "STRING");

  // The folded visit walks the whole class; the exact one only its spelling.
  std::vector<std::string> names;
  CHECK(index.visitByName({"string", false},
                          [&](const cursiv::AstNodeDescription& d) {
                            names.emplace_back(d.name);
                            return true;
                          }));
  CHECK(names.size() == 2);
  CHECK(names[0] == "STRING" && names[1] == "String");
  names.clear();
  CHECK(index.visitByName({"string", true},
                          [&](const cursiv::AstNodeDescription& d) {
                            names.emplace_back(d.name);
                            return true;
                          }));
  CHECK(names.empty());
}

// Two languages, two policies, one index: what a case-sensitive language
// cannot see under a misspelt case, an insensitive one resolves -- against
// the very same snapshot.
void two_languages_share_the_index() {
  World world;
  // A second language over the same grammar, insensitive where the first
  // keeps the default.
  cursiv::CoreServices* const ci = &support::add_language<cursiv::CoreServices>(
      world.shared, {"workspace-ci", {".wsci"}, {}},
      ws::generated::Workspace::createParser(),
      ws::generated::Workspace::createAstReflection(),
      [](cursiv::CoreServices& language) {
        language.scopeProvider =
            std::make_unique<ws::WorkspaceScopeProvider>(language);
      });

  const auto exporter = world.built("file:///lib.ws", "datatype String\n");
  const auto site =
      world.built("file:///use.ws", "entity HasAuthor { author : StrinG }\n");
  (void)exporter;

  const cursiv::ReferenceInfo context =
      static_cast<const cursiv::DefaultAstReflection&>(*world.ws->astReflection)
          .metaData()
          .referenceInfo(site->parseResult.references->handles.front());
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "StrinG") == nullptr);
  const cursiv::AstNodeDescription* const found =
      ci->scopeProvider->getScopeEntry(context, "StrinG");
  CHECK(found != nullptr);
  CHECK(found->name == "String");
}

// Beyond ASCII, an insensitive name matches each case of each letter, in the
// document and across the workspace, and never two letters for one.
void insensitive_names_fold_every_letter() {
  World world;
  cursiv::CoreServices* const ci = &support::add_language<cursiv::CoreServices>(
      world.shared, {"workspace-ci", {".wsci"}, {}},
      ws::generated::Workspace::createParser(),
      ws::generated::Workspace::createAstReflection(),
      [](cursiv::CoreServices& language) {
        language.scopeProvider =
            std::make_unique<ws::WorkspaceScopeProvider>(language);
      });
  const auto exporter = world.built(
      "file:///lib.ws", "datatype École\ndatatype Ωmega\ndatatype kelvin\n");
  const auto site =
      world.built("file:///use.ws", "datatype Σοφία\nentity E { a : École }\n");
  (void)exporter;

  const cursiv::ReferenceInfo context =
      static_cast<const cursiv::DefaultAstReflection&>(*world.ws->astReflection)
          .metaData()
          .referenceInfo(site->parseResult.references->handles.front());
  const auto found = [&](std::string_view name) -> std::string {
    const cursiv::AstNodeDescription* const entry =
        ci->scopeProvider->getScopeEntry(context, name);
    return entry != nullptr ? std::string(entry->name) : std::string();
  };
  CHECK(found("ÉCOLE") == "École");
  CHECK(found("ΩMEGA") == "Ωmega");
  CHECK(found("ΣΟΦΊΑ") == "Σοφία");
  CHECK(found("ςοφία") == "Σοφία");
  // Cases of another length in UTF-8 match only themselves.
  CHECK(found("\u2126MEGA").empty());   // the Ohm sign
  CHECK(found("\u212Aelvin").empty());  // the Kelvin sign
}

// Only what resolved is described: a reference pointing nowhere makes no row,
// so the inverse table never answers with an edge to nothing.
void only_the_resolved_are_described() {
  const World world;
  const auto document = world.built(
      "file:///a.ws",
      "datatype String\nentity E { a : String }\nentity F { b : Missing }\n");
  const auto rows = world.ws->referenceDescriptionProvider->createDescriptions(
      *document, cursiv::kNoCancel);
  CHECK(rows.size() == 1);
  CHECK(rows.byTarget.at(document->id).front().front().targetSymbolId !=
        cursiv::kNoNode);
}

// Providers may report distinct nodes on one declaration record, repeat a
// target non-adjacently, or mix single and plural sites on one source span.
// Index rows retain the first occurrence of each complete description.
void large_reference_groups_keep_their_order_and_identity() {
  struct Edges final : cursiv::DefaultDocumentReferences {
    using DefaultDocumentReferences::DefaultDocumentReferences;
    struct Edge {
      cursiv::TextOffset begin, end;
      const cursiv::AstNode* target;
      bool multi;
    };
    std::vector<Edge> edges;
    std::stop_source* cancel = nullptr;

    // One handle per edge.
    void visitResolved(
        std::span<const cursiv::detail::RefHandle> which,
        const cursiv::CancellationToken&,
        cursiv::ResolvedReferenceVisitor visitor) const override {
      for (const auto& h : which) {
        const auto i = static_cast<std::size_t>(&h - handles.data());
        if (cancel != nullptr && i == 40) cancel->request_stop();
        const Edge& e = edges[i];
        visitor(e.begin, e.end, *e.target, e.multi);
      }
    }
  };

  const World world;
  cursiv::Document document(cursiv::TextDocument::create(
      "file:///groups.ws", "workspace", 0, "reference references"));
  cursiv::Document other(cursiv::TextDocument::create(
      "file:///other.ws", "workspace", 0, "declaration"));
  document.id = static_cast<cursiv::DocumentId>(7);
  other.id = static_cast<cursiv::DocumentId>(8);
  std::vector<cursiv::AstNode> targets(66);
  for (std::size_t i = 0; i < targets.size(); ++i) {
    targets[i].parent = &document;
    targets[i].cstNodeId = static_cast<cursiv::NodeId>((i * 17) % 64);
  }
  targets[64].cstNodeId = targets[0].cstNodeId;
  targets[65].cstNodeId = targets[0].cstNodeId;
  targets[65].parent = &other;
  auto edges = std::make_unique<Edges>(
      static_cast<const cursiv::DefaultAstReflection&>(*world.ws->astReflection)
          .metaData(),
      document.parseResult.cst());
  for (std::size_t i = 0; i < 64; ++i) {
    edges->edges.push_back({0, 9, &targets[i], true});
    if (i != 0) edges->edges.push_back({0, 9, &targets[0], true});
  }
  // The same span continues across several scheduler runs.
  for (std::size_t i = 0; i < 3 * cursiv::detail::kReferenceRun; ++i)
    edges->edges.push_back({0, 9, &targets[i % 64], true});
  edges->edges.push_back({0, 9, &targets[64], true});  // same record, one row
  edges->edges.push_back({0, 9, &targets[65], true});  // another document
  edges->edges.push_back({0, 9, &targets[0], false});  // another site kind
  edges->edges.push_back({0, 9, &targets[0], false});
  edges->edges.push_back({10, 20, &targets[0], false});
  edges->edges.push_back({10, 20, &targets[0], false});
  // A source span revisited after another run starts a fresh group, even
  // when it is large again and visits the same targets in another order.
  for (std::size_t i = 64; i-- > 0;) {
    edges->edges.push_back({0, 9, &targets[i], true});
    if (i != 63) edges->edges.push_back({0, 9, &targets[63], true});
  }
  edges->handles.resize(edges->edges.size());
  Edges* const emitted = edges.get();
  document.parseResult.references = std::move(edges);

  const auto described =
      world.ws->referenceDescriptionProvider->createDescriptions(
          document, cursiv::kNoCancel);
  CHECK(described.size() == 131);
  const auto collect = [&](cursiv::DocumentId id) {
    auto sites = described.byTarget.at(id) | std::views::join;
    return std::vector<cursiv::ReferenceSite>(sites.begin(), sites.end());
  };
  const auto rows = collect(document.id);
  const auto remote = collect(other.id);
  CHECK(rows.size() == 130 && remote.size() == 1);
  if (rows.size() != 130 || remote.size() != 1) return;
  for (std::size_t i = 0; i < 64; ++i) {
    CHECK(rows[i].targetSymbolId == targets[i].cstNodeId);
    CHECK(rows[i].multiReference);
  }
  CHECK(remote[0].targetSymbolId == targets[0].cstNodeId);
  CHECK(!rows[64].multiReference && rows[64].sourceBegin == 0);
  CHECK(rows[65].sourceBegin == 10 && rows[65].sourceEnd == 20);
  for (std::size_t i = 0; i < 64; ++i) {
    CHECK(rows[66 + i].targetSymbolId == targets[63 - i].cstNodeId);
    CHECK(rows[66 + i].multiReference);
  }
  CHECK(rows.back() == rows[0]);

  std::stop_source stop;
  emitted->cancel = &stop;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.ws->referenceDescriptionProvider->createDescriptions(
        document, stop.get_token());
  }));
}

}  // namespace

void run() {
  if (support::kHasThreads) {
    readers_fill_a_view_a_writer_clears();
    readers_build_the_inverse_view_beside_its_writer();
  }
  a_type_filter_includes_derived_types();
  a_nested_lookup_sees_updated_exports_during_a_visit();
  homonyms_follow_normalized_uri_order();
  racing_readers_see_the_whole_view();
  a_document_exports_its_top_level();
  a_symbol_knows_what_points_at_it();
  incoming_rows_follow_the_text();
  a_symbol_can_span_reference_batches();
  large_reference_visits_can_be_cancelled_and_retried();
  removing_a_document_forgets_it();
  only_what_points_at_a_change_is_affected();
  affected_checks_resolve_target_mask_collisions();
  repeated_targets_and_changes_reach_only_their_importers();
  imported_names_follow_reference_removal_and_replacement();
  one_table_answers_both_policies();
  two_languages_share_the_index();
  insensitive_names_fold_every_letter();
  only_the_resolved_are_described();
  large_reference_groups_keep_their_order_and_identity();
}

}  // namespace index_manager

// What one document declares, by container and by name: the order the
// source wrote, and the flat storage `buildIndex` turns it into.
namespace local_symbols {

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

// Declaration order is the source's order, whatever the names.
void entries_keep_the_order_the_source_wrote() {
  const cursiv::AstNode container;
  cursiv::LocalSymbols::Builder table;
  table.add(&container, named("b", cursiv::NodeId{1}));
  table.add(&container, named("a", cursiv::NodeId{2}));
  table.add(&container, named("c", cursiv::NodeId{3}));
  const cursiv::LocalSymbols symbols = table.build();

  CHECK(!symbols.empty());
  CHECK(symbols.size() == 3);
  const std::span<const cursiv::AstNodeDescription> entries =
      symbols.forContainer(&container);
  CHECK(entries.size() == 3);
  CHECK(entries[0].name == "b");
  CHECK(entries[1].name == "a");
  CHECK(entries[2].name == "c");
}

// Same name twice is not an error here: the scope provider decides which wins,
// and it needs them in declaration order to do it.
void a_name_declared_twice_keeps_both_in_order() {
  const cursiv::AstNode container;
  cursiv::LocalSymbols::Builder table;
  table.add(&container, named("x", cursiv::NodeId{1}));
  table.add(&container, named("y", cursiv::NodeId{2}));
  table.add(&container, named("x", cursiv::NodeId{3}));
  const cursiv::LocalSymbols symbols = table.build();

  const auto x = by_name(symbols, &container, "x");
  CHECK(x.size() == 2);
  CHECK(x[0]->symbolId == cursiv::NodeId{1});
  CHECK(x[1]->symbolId == cursiv::NodeId{3});
  CHECK(by_name(symbols, &container, "y").size() == 1);
  CHECK(by_name(symbols, &container, "nope").empty());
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

// Grouping is by container: two containers declaring one name are two answers,
// and the counting sort keeps each group's own order.
void each_container_owns_its_own() {
  const cursiv::AstNode a, b;
  cursiv::LocalSymbols::Builder table;
  table.add(&a, named("x", cursiv::NodeId{1}));
  table.add(&b, named("x", cursiv::NodeId{2}));
  cursiv::LocalSymbols symbols = table.build();

  CHECK(symbols.size() == 2);
  CHECK(by_name(symbols, &a, "x")[0]->symbolId == cursiv::NodeId{1});
  CHECK(by_name(symbols, &b, "x")[0]->symbolId == cursiv::NodeId{2});
  CHECK(symbols.forContainer(&a).size() == 1);
  CHECK(symbols.forContainer(&b).size() == 1);

  symbols = {};
  CHECK(symbols.empty());
  CHECK(symbols.forContainer(&a).empty());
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
      const cursiv::LocalSymbols symbols = first.build();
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
      }
      CHECK(symbols.forContainer(&containers.back()).empty());
      CHECK(by_name(symbols, &containers.back(), "alpha").empty());
    }
}

// A folded hash collision must not join different names.
void a_folded_lookup_keeps_distinct_names_apart() {
  cursiv::LocalSymbols::Builder table;
  const cursiv::AstNode container;
  table.add(&container, named("localkeypbddwrda", 1));
  table.add(&container, named("iuz4pm7718_8_9yo", 2));
  table.add(&container, named("LOCALKEYPBDDWRDA", 3));
  table.add(&container, named("iuz4pm7718_8_9yo", 4));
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
  const auto other = by_name(symbols, &container, "IUZ4PM7718_8_9YO");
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
  const auto* found = symbols.firstNamed(
      &container, {name, true}, [&](const cursiv::AstNodeDescription&) {
        name = "ALPHA";
        return ++visited != 1;
      });
  CHECK(found == nullptr);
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
    return symbols.firstNamed(container, query,
                              [](const cursiv::AstNodeDescription& entry) {
                                return entry.symbolId != cursiv::NodeId{1};
                              });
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

// Even when two containers share a filter bit, only one has declarations.
void a_container_sharing_a_bit_holds_nothing() {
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
std::shared_ptr<cursiv::Document> nested_packages(
    const support::CoreWorkspace& world, int depth, std::string_view top,
    int at, std::string_view middle, std::string_view inner) {
  std::string text(top);
  for (int i = 0; i < depth; ++i) {
    text += "package p" + std::to_string(i) + " {\n";
    if (i == at) text += middle;
  }
  text += inner;
  text += std::string(static_cast<std::size_t>(depth), '}');
  const std::shared_ptr<cursiv::Document> document =
      world.shared.documentFactory->fromString(
          std::move(text), "file:///deep.ws", cursiv::kNoCancel);
  world.shared.documents->addDocument(document);
  cursiv::Document* const one[] = {document.get()};
  world.shared.documentBuilder->build(one, cursiv::kNoCancel);
  return document;
}

// A walk from deep in a real tree reaches the containers that hold something
// in parent chain order, around and past the shortcut spacing, without
// visiting every level.
void a_deep_walk_reaches_the_holders_in_order() {
  const support::CoreWorkspace world;
  const std::shared_ptr<cursiv::Document> document =
      nested_packages(world, 300, "", -1, "", "entity E { f : E }\n");
  const cursiv::AstNode* feature = nullptr;
  for (const cursiv::AstNode* node : document->parseResult.nodes())
    if (node->type == &cursiv::kAstTypeTag<ws::ast::Feature>) feature = node;
  CHECK(feature != nullptr);
  if (feature == nullptr) return;
  // The feature, its entity, the 300 packages, the root.
  std::vector<const cursiv::AstNode*> chain;
  for (const cursiv::AstNode* at = feature; at != document.get();
       at = at->parent)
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
    const cursiv::LocalSymbols symbols = table.build();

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
        feature, document.get(), [&](const cursiv::AstNode* scope) {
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
        feature, document.get(), [&](const cursiv::AstNode* scope) {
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
  const std::shared_ptr<cursiv::Document> document =
      nested_packages(world, 300, "datatype U\ndatatype T\n", 150,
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

}  // namespace

void run() {
  nothing_is_declared_until_something_is();
  entries_keep_the_order_the_source_wrote();
  a_name_declared_twice_keeps_both_in_order();
  the_index_survives_growth();
  each_container_owns_its_own();
  grouping_keeps_each_containers_declarations_and_homonyms();
  a_folded_lookup_keeps_distinct_names_apart();
  a_callback_cannot_change_the_lookup_spelling();
  a_query_keeps_its_policy_across_containers();
  a_container_sharing_a_bit_holds_nothing();
  a_deep_walk_reaches_the_holders_in_order();
  a_deep_reference_resolves_to_the_nearest_declaration();
}

}  // namespace local_symbols

// The in-memory file system: stat/exists over files and synthesized
// folders, the two-level walk, and what removing a file takes back down.
namespace memory_file_system_provider {

namespace {

void stat_and_exists_tell_files_from_folders() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/a.txt", "hi");
  fs.addFile("mem:///w/sub/b.txt", "x");

  CHECK(fs.stat("mem:///w/a.txt").isFile);
  CHECK(!fs.stat("mem:///w/a.txt").isDirectory);
  CHECK(fs.stat("mem:///w/sub").isDirectory);
  CHECK(!fs.stat("mem:///w/sub").isFile);
  CHECK(fs.exists("mem:///w/a.txt"));
  CHECK(fs.exists("mem:///w/sub"));
  CHECK(!fs.exists("mem:///w/nope"));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.stat("mem:///w/nope"); }));
}

// A key that is itself a file also answers as the root of the deeper keys
// under it: the exact match wins, so it never reports as a folder.
void a_file_can_also_be_a_folders_root() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/x", "leaf");
  fs.addFile("mem:///w/x/y", "child");

  const cursiv::FileSystemNode node = fs.stat("mem:///w/x");
  CHECK(node.isFile);
  CHECK(!node.isDirectory);
  CHECK(fs.readFile("mem:///w/x") == "leaf");
}

// One level only: a deeper key is folded into the folder between, not listed
// itself.
void read_directory_walks_one_level() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/a.txt", "1");
  fs.addFile("mem:///w/sub/b.txt", "2");
  fs.addFile("mem:///w/sub/deep/c.txt", "3");
  fs.addFile("mem:///w/sub/deep/d.txt", "4");
  // Names that sort right before and right after the folder's keys.
  fs.addFile("mem:///w/sub.txt", "5");
  fs.addFile("mem:///w/sub0/e.txt", "6");

  const std::vector<cursiv::FileSystemNode> top = fs.readDirectory("mem:///w");
  CHECK(top.size() == 4);
  if (top.size() == 4) {
    CHECK(top[0].isFile && top[0].uri == "mem:/w/a.txt");
    CHECK(top[1].isFile && top[1].uri == "mem:/w/sub.txt");
    CHECK(top[2].isDirectory && top[2].uri == "mem:/w/sub");
    CHECK(top[3].isDirectory && top[3].uri == "mem:/w/sub0");
  }
  // Trailing slash names the same folder.
  CHECK(fs.readDirectory("mem:///w/").size() == 4);

  const std::vector<cursiv::FileSystemNode> sub =
      fs.readDirectory("mem:///w/sub");
  CHECK(sub.size() == 2);
  CHECK(sub[0].isFile && sub[0].uri == "mem:/w/sub/b.txt");
  CHECK(sub[1].isDirectory && sub[1].uri == "mem:/w/sub/deep");
}

void empty_segments_preserve_the_file_uri() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:/w//a.ws", "A");
  fs.addFile("mem:/w///sub//b.ws", "B");
  const auto entries = fs.readDirectory("mem:/w");
  CHECK(entries.size() == 2);
  if (entries.size() != 2) return;
  CHECK(entries[0].isDirectory && entries[0].uri == "mem:/w///sub");
  CHECK(entries[1].isFile && entries[1].uri == "mem:/w//a.ws");
  const auto sub = fs.readDirectory(entries[0].uri);
  CHECK(sub.size() == 1 && sub[0].isFile && sub[0].uri == "mem:/w///sub//b.ws");
}

}  // namespace

void run() {
  stat_and_exists_tell_files_from_folders();
  a_file_can_also_be_a_folders_root();
  read_directory_walks_one_level();
  empty_segments_preserve_the_file_uri();
}

}  // namespace memory_file_system_provider

// The two units a document is addressed in, and the conversion between
// them: bytes for a parse, lines and UTF-16 columns for a client.
namespace text_document {

namespace {

cursiv::TextDocument doc(std::string text) {
  return cursiv::TextDocument::create("file:///t", "t", 1, std::move(text));
}

void a_cancelled_line_index_can_be_retried() {
  std::string text(16 * 1024 - 1, 'a');
  text += "\r\n";
  text.append(16 * 1024 - 1, 'b');
  text += "😀\né";
  const auto d = doc(std::move(text));
  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)d.lineCount(stop.get_token()); }));

  CHECK(d.lineCount(cursiv::kNoCancel) == 3);
  CHECK(d.offsetAt({1, 0}, cursiv::kNoCancel) == 16 * 1024 + 1);
  CHECK(d.offsetAt({1, 16 * 1024 + 1}, cursiv::kNoCancel) == 32 * 1024 + 4);
  CHECK(d.positionAt(32 * 1024 + 7, cursiv::kNoCancel) ==
        (cursiv::Position{2, 1}));
}

void identity_is_readonly() {
  const cursiv::TextDocument d = doc("abc");
  CHECK(d.uri() == "file:///t");
  CHECK(d.languageId() == "t");
  CHECK(d.version() == 1);
  CHECK(d.getText() == "abc");
}

void lines_and_columns() {
  const cursiv::TextDocument d = doc("ab\ncd\n\nef");
  CHECK(d.lineCount(cursiv::kNoCancel) == 4);
  CHECK(d.positionAt(0, cursiv::kNoCancel) == (cursiv::Position{0, 0}));
  CHECK(d.positionAt(1, cursiv::kNoCancel) == (cursiv::Position{0, 1}));
  // The terminator belongs to the line it ends: there is no position inside it.
  CHECK(d.positionAt(2, cursiv::kNoCancel) == (cursiv::Position{0, 2}));
  CHECK(d.positionAt(3, cursiv::kNoCancel) == (cursiv::Position{1, 0}));
  CHECK(d.positionAt(6, cursiv::kNoCancel) ==
        (cursiv::Position{2, 0}));  // the empty line
  CHECK(d.positionAt(7, cursiv::kNoCancel) == (cursiv::Position{3, 0}));
  // Clamped past the end.
  CHECK(d.positionAt(9999, cursiv::kNoCancel) == (cursiv::Position{3, 2}));

  // And back, over everything `positionAt` can produce.
  for (cursiv::TextOffset i = 0; i <= 9; ++i)
    CHECK(d.offsetAt(d.positionAt(i, cursiv::kNoCancel), cursiv::kNoCancel) ==
          (i > 9 ? 9 : i));
  // A line past the end answers the end; a column past its line, that line's.
  CHECK(d.offsetAt({99, 0}, cursiv::kNoCancel) == 9);
  CHECK(d.offsetAt({1, 99}, cursiv::kNoCancel) == 5);
}

// The three LSP line terminators, `\r\n` counting once.
void a_lone_cr_ends_a_line() {
  const cursiv::TextDocument d = doc("a\rb\r\nc\nd");
  CHECK(d.lineCount(cursiv::kNoCancel) == 4);
  CHECK(d.positionAt(2, cursiv::kNoCancel) == (cursiv::Position{1, 0}));
  CHECK(d.positionAt(3, cursiv::kNoCancel) ==
        (cursiv::Position{1, 1}));  // between \r and \n
  CHECK(d.positionAt(5, cursiv::kNoCancel) == (cursiv::Position{2, 0}));
  CHECK(d.positionAt(7, cursiv::kNoCancel) == (cursiv::Position{3, 0}));
  CHECK(d.offsetAt({1, 0}, cursiv::kNoCancel) == 2);
  CHECK(d.offsetAt({2, 0}, cursiv::kNoCancel) == 5);
  CHECK(d.offsetAt({1, 99}, cursiv::kNoCancel) == 3);
}

// What a move leaves behind answers for the text it now holds: nothing.
void a_moved_from_document_forgets_its_lines() {
  cursiv::TextDocument from = doc("ab\ncd");
  CHECK(from.lineCount(cursiv::kNoCancel) == 2);
  const cursiv::TextDocument to = std::move(from);
  CHECK(to.lineCount(cursiv::kNoCancel) == 2);
  CHECK(from.getText().empty());  // NOLINT(bugprone-use-after-move)
  CHECK(from.lineCount(cursiv::kNoCancel) == 1);
  CHECK(from.positionAt(5, cursiv::kNoCancel) == (cursiv::Position{0, 0}));
}

void columns_count_utf16_units() {
  const cursiv::TextDocument d =
      doc("a\xC3\xA9\xF0\x9F\x98\x80"
          "b");
  // a(1 byte) e-acute(2 bytes, 1 unit) emoji(4 bytes, 2 units) b
  CHECK(d.positionAt(0, cursiv::kNoCancel) == (cursiv::Position{0, 0}));
  CHECK(d.positionAt(1, cursiv::kNoCancel) ==
        (cursiv::Position{0, 1}));  // after 'a'
  CHECK(d.positionAt(3, cursiv::kNoCancel) ==
        (cursiv::Position{0, 2}));  // after the e-acute
  CHECK(d.positionAt(7, cursiv::kNoCancel) ==
        (cursiv::Position{0, 4}));  // after the emoji: +2
  CHECK(d.offsetAt({0, 4}, cursiv::kNoCancel) == 7);
  CHECK(d.offsetAt({0, 2}, cursiv::kNoCancel) == 3);
}

void a_range_is_a_pair() {
  const cursiv::TextDocument d = doc("ab\ncd");
  CHECK(d.rangeAt(1, 4, cursiv::kNoCancel) == (cursiv::Range{{0, 1}, {1, 1}}));
  // `end` before `begin` is an empty range at `begin`.
  CHECK(d.rangeAt(4, 1, cursiv::kNoCancel) == (cursiv::Range{{1, 1}, {1, 1}}));
  CHECK(d.getText({{0, 1}, {1, 1}}, cursiv::kNoCancel) == "b\nc");
  CHECK(d.getText({{1, 1}, {0, 1}}, cursiv::kNoCancel) == "b\nc");
}

void changes_apply_in_order() {
  cursiv::TextDocument d = doc("hello world");
  const std::vector<cursiv::TextDocumentContentChangeEvent> changes = {
      {cursiv::Range{{0, 0}, {0, 5}}, "goodbye"},
      // Written against the text the first change left.
      {cursiv::Range{{0, 8}, {0, 13}}, "there"},
  };
  cursiv::TextDocument::update(d, changes, 7);
  CHECK(d.getText() == "goodbye there");
  CHECK(d.version() == 7);

  // A change with no range replaces the whole text.
  const std::vector<cursiv::TextDocumentContentChangeEvent> whole = {
      {std::nullopt, "reset"}};
  cursiv::TextDocument::update(d, whole, 8);
  CHECK(d.getText() == "reset");
}

// What `d` answers, in both units, is what a document built from its text
// answers.
void answers_like_a_fresh_document(const cursiv::TextDocument& d) {
  const cursiv::TextDocument fresh = doc(std::string(d.getText()));
  CHECK(d.lineCount(cursiv::kNoCancel) == fresh.lineCount(cursiv::kNoCancel));
  for (cursiv::TextOffset at = 0; at <= d.getText().size() + 1; ++at)
    CHECK(d.positionAt(at, cursiv::kNoCancel) ==
          fresh.positionAt(at, cursiv::kNoCancel));
  for (std::uint32_t line = 0; line <= fresh.lineCount(cursiv::kNoCancel);
       ++line) {
    const cursiv::TextOffset begin =
        fresh.offsetAt({line, 0}, cursiv::kNoCancel);
    const cursiv::TextOffset end =
        fresh.offsetAt({line, ~0U}, cursiv::kNoCancel);
    for (std::uint32_t column = 0; column <= end - begin + 1; ++column)
      CHECK(d.offsetAt({line, column}, cursiv::kNoCancel) ==
            fresh.offsetAt({line, column}, cursiv::kNoCancel));
  }
}

// One update's changes, each against the text the ones before it left: the
// document holds the expected text and answers like one built from it.
void update_answers_like_a_fresh_document(
    std::string text,
    const std::vector<cursiv::TextDocumentContentChangeEvent>& changes) {
  cursiv::TextDocument d = doc(text);
  CHECK(d.lineCount(cursiv::kNoCancel) != 0);
  for (const cursiv::TextDocumentContentChangeEvent& change : changes) {
    const cursiv::TextDocument before = doc(text);
    std::size_t from = before.offsetAt(change.range->start, cursiv::kNoCancel);
    std::size_t to = before.offsetAt(change.range->end, cursiv::kNoCancel);
    if (to < from) std::swap(from, to);
    text.replace(from, to - from, change.text);
  }
  cursiv::TextDocument::update(d, changes, 2);
  CHECK(d.getText() == text);
  answers_like_a_fresh_document(d);
}

// A moved document keeps the lines its source has read and still answers for
// its text, constructed or assigned.
void a_moved_document_keeps_its_lines() {
  const std::string text = "ab\ncd\r\nef\n\xc3\xa9g\nh";
  cursiv::TextDocument source = doc(text);
  CHECK(source.lineCount(cursiv::kNoCancel) == 5);
  cursiv::TextDocument moved = std::move(source);
  CHECK(moved.getText() == text);
  answers_like_a_fresh_document(moved);
  cursiv::TextDocument assigned = doc("z");
  assigned = std::move(moved);
  answers_like_a_fresh_document(assigned);
}

// Ranged changes keep the lines right: `\r\n` formed or broken at either edge,
// terminators added or removed, the empty last line, valid and ill-formed
// UTF-8, many changes per update, more than 64 lines.
void ranged_changes_keep_the_lines_right() {
  using Change = cursiv::TextDocumentContentChangeEvent;
  const auto at = [](std::uint32_t line, std::uint32_t column,
                     std::uint32_t toLine, std::uint32_t toColumn,
                     std::string text) {
    return Change{cursiv::Range{{line, column}, {toLine, toColumn}},
                  std::move(text)};
  };
  // A `\n` after a lone `\r` joins it, at the start and at the end.
  update_answers_like_a_fresh_document("a\rb", {at(1, 0, 1, 0, "\nx")});
  update_answers_like_a_fresh_document("a\nb", {at(0, 1, 0, 1, "\r")});
  update_answers_like_a_fresh_document("a\rXY\nb", {at(1, 0, 1, 2, "")});
  // A pair broken by what comes between or replaces one of its ends.
  update_answers_like_a_fresh_document("a\r\nb", {at(0, 0, 1, 0, "a\r")});
  update_answers_like_a_fresh_document("a\r\nb", {at(0, 1, 1, 0, "\rx\n")});
  // Terminators inserted, deleted, and the empty last line.
  update_answers_like_a_fresh_document("ab\ncd\n", {at(0, 1, 0, 1, "\n\n")});
  update_answers_like_a_fresh_document("ab\ncd\n", {at(0, 2, 1, 0, "")});
  update_answers_like_a_fresh_document("ab\ncd\n", {at(1, 2, 2, 0, "")});
  update_answers_like_a_fresh_document("ab\ncd\n", {at(2, 0, 2, 0, "e\r")});
  // Same length, with a line added or removed: the later lines stay.
  update_answers_like_a_fresh_document("ab\ncd\nef\n", {at(0, 1, 0, 2, "\n")});
  update_answers_like_a_fresh_document("ab\ncd\nef\n", {at(0, 2, 1, 0, "x")});
  update_answers_like_a_fresh_document("ab\ncd\nef\n", {at(1, 0, 1, 1, "z")});
  // Valid and ill-formed UTF-8 on the lines a change touches.
  update_answers_like_a_fresh_document(
      "\xc3\xa9t\xc3\xa9\nabc\xff\n\xf0\x9f\x98\x80",
      {at(0, 1, 1, 1, "\xe2\x82"), at(0, 0, 0, 0, "\xac"),
       at(1, 3, 2, 1, "\n\xff\r")});

  // Random changes over random texts made of the pieces above.
  constexpr std::string_view kPieces[] = {
      "abcdefghij", "a",        "\r",       "\n",
      "\r\n",       "\n\n\n",   "\xc3\xa9", "\xf0\x9f\x98\x80",
      "\xff",       "\xe2\x82", "\xac",     ""};
  unsigned x = 11;
  const auto next = [&x](std::size_t bound) {
    x = (x * 1103515245U) + 12345U;
    return static_cast<std::size_t>((x >> 8U) % bound);
  };
  const auto pieces = [&](std::size_t most) {
    std::string text;
    for (std::size_t n = next(most + 1); n > 0; --n)
      text += kPieces[next(std::size(kPieces))];
    return text;
  };
  for (int round = 0; round < 400; ++round) {
    const std::string text = pieces(200);
    std::vector<Change> changes;
    std::string now = text;
    for (std::size_t n = 1 + next(12); n > 0; --n) {
      const cursiv::TextDocument current = doc(now);
      const cursiv::Position start = current.positionAt(
          static_cast<cursiv::TextOffset>(next(now.size() + 1)),
          cursiv::kNoCancel);
      const cursiv::Position end = current.positionAt(
          static_cast<cursiv::TextOffset>(next(now.size() + 1)),
          cursiv::kNoCancel);
      changes.push_back({cursiv::Range{start, end}, pieces(4)});
      std::size_t from = current.offsetAt(start, cursiv::kNoCancel);
      std::size_t to = current.offsetAt(end, cursiv::kNoCancel);
      if (to < from) std::swap(from, to);
      now.replace(from, to - from, changes.back().text);
    }
    update_answers_like_a_fresh_document(text, changes);
  }
}

// Edits are the other way round: they are all written against the same text,
// so applying them front to back would move the ground under the later ones.
void edits_leave_the_document_alone() {
  const cursiv::TextDocument d = doc("one two three");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 0}, {0, 3}}, "1"},
      {{{0, 8}, {0, 13}}, "3"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) ==
        "1 two 3");
  std::stop_source request;
  request.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)cursiv::TextDocument::applyEdits(d, edits, request.get_token());
  }));
  CHECK(d.getText() == "one two three");  // untouched
}

// Two insertions at the same point keep their array order.
void equal_starts_keep_the_array_order() {
  const cursiv::TextDocument d = doc("ab");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 1}, {0, 1}}, "X"},
      {{{0, 1}, {0, 1}}, "Y"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) ==
        "aXYb");
}

// An inverted range is straightened -- a replacement, never an insertion.
void an_inverted_range_is_straightened() {
  const cursiv::TextDocument d = doc("abcd");
  const std::vector<cursiv::TextEdit> edits = {{{{0, 3}, {0, 1}}, "Z"}};
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) == "aZd");
}

void edits_are_sorted_after_normalizing_their_ranges() {
  const cursiv::TextDocument d = doc("0123456789");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 8}, {0, 8}}, "I"},
      {{{0, 8}, {0, 6}}, "R"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel) ==
        "012345RI89");
  const std::vector<cursiv::TextEdit> clamped = {
      {{{0, 99}, {0, 99}}, "A"},
      {{{0, 10}, {0, 10}}, "B"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, clamped, cursiv::kNoCancel) ==
        "0123456789BA");
}

// Overlapping edits are refused, never silently merged into corrupt text.
void overlapping_edits_are_refused() {
  const cursiv::TextDocument d = doc("abcdef");
  const std::vector<cursiv::TextEdit> edits = {
      {{{0, 0}, {0, 3}}, "X"},
      {{{0, 2}, {0, 5}}, "Y"},
  };
  CHECK(support::throws<std::invalid_argument>([&] {
    (void)cursiv::TextDocument::applyEdits(d, edits, cursiv::kNoCancel);
  }));
  // Touching is legal: one edit may end where the next starts.
  const std::vector<cursiv::TextEdit> touching = {
      {{{0, 0}, {0, 2}}, "X"},
      {{{0, 2}, {0, 4}}, "Y"},
  };
  CHECK(cursiv::TextDocument::applyEdits(d, touching, cursiv::kNoCancel) ==
        "XYef");
}

// The column of a line that holds no lead byte is its byte column, and the
// index says so per line: a line with an accent on it still counts its units,
// and a line whose accent stands past the offset counts them too.
void an_ascii_line_answers_in_bytes() {
  const cursiv::TextDocument d =
      doc("plain\nca\xC3\xA7"
          "a\nplain\n\xC3\xA9nd");
  CHECK(d.lineCount(cursiv::kNoCancel) == 4);
  CHECK(d.positionAt(5, cursiv::kNoCancel) == (cursiv::Position{0, 5}));
  // `ca`, the c-cedilla (one unit for two bytes), then `a`.
  CHECK(d.positionAt(11, cursiv::kNoCancel) == (cursiv::Position{1, 4}));
  CHECK(d.offsetAt({1, 4}, cursiv::kNoCancel) == 11);
  CHECK(d.offsetAt({1, 2}, cursiv::kNoCancel) == 8);
  CHECK(d.positionAt(17, cursiv::kNoCancel) == (cursiv::Position{2, 5}));
  CHECK(d.positionAt(21, cursiv::kNoCancel) == (cursiv::Position{3, 2}));
}

// Mixed terminators preserve empty lines and UTF-16 columns at every alignment.
void mixed_line_breaks_at_every_alignment() {
  for (cursiv::TextOffset n = 0; n <= 32; ++n) {
    const std::string prefix(n, 'x');
    const auto d =
        doc(prefix + "\r\n" + prefix + "\xC3\xA9j\n\n\r\r\n0123456789abcdef");
    CHECK(d.lineCount(cursiv::kNoCancel) == 6);
    CHECK(d.positionAt(n, cursiv::kNoCancel) == (cursiv::Position{0, n}));
    CHECK(d.positionAt(n + 1, cursiv::kNoCancel) == (cursiv::Position{0, n}));
    CHECK(d.positionAt(n + 2, cursiv::kNoCancel) == (cursiv::Position{1, 0}));
    CHECK(d.positionAt(2 * n + 5, cursiv::kNoCancel) ==
          (cursiv::Position{1, n + 2}));
    CHECK(d.offsetAt({1, n + 1}, cursiv::kNoCancel) == 2 * n + 4);
    CHECK(d.offsetAt({2, 0}, cursiv::kNoCancel) == 2 * n + 6);
    CHECK(d.offsetAt({3, 0}, cursiv::kNoCancel) == 2 * n + 7);
    CHECK(d.offsetAt({4, 0}, cursiv::kNoCancel) == 2 * n + 8);
    CHECK(d.offsetAt({5, 0}, cursiv::kNoCancel) == 2 * n + 10);
  }
}

// One bit per line: the word the bits live in fills at 64, and the line that
// crosses the boundary is the one to ask.
void the_flag_holds_past_sixty_four_lines() {
  std::string text;
  for (int i = 0; i < 70; ++i) text += i == 65 ? "\xC3\xA9x\n" : "ab\n";
  const cursiv::TextDocument d = doc(text);
  CHECK(d.lineCount(cursiv::kNoCancel) == 71);
  CHECK(d.positionAt(cursiv::TextOffset(64 * 3 + 2), cursiv::kNoCancel) ==
        (cursiv::Position{64, 2}));
  // Line 65 is `<e-acute>x`: three bytes, two units.
  CHECK(d.positionAt(cursiv::TextOffset(65 * 3 + 3), cursiv::kNoCancel) ==
        (cursiv::Position{65, 2}));
  CHECK(d.offsetAt({65, 2}, cursiv::kNoCancel) == 65 * 3 + 3);
  CHECK(d.positionAt(cursiv::TextOffset(65 * 3 + 4 + 2), cursiv::kNoCancel) ==
        (cursiv::Position{66, 2}));
}

// Far into a long line that is not ASCII, a column costs a block of the line,
// not the line before it.
void a_far_column_costs_a_block_of_its_line() {
  constexpr cursiv::TextOffset kUnits = 1U << 22;
  std::string text;
  text.reserve(2 * kUnits + 2);
  for (cursiv::TextOffset i = 0; i < kUnits; ++i) text += "\xC3\xA9";
  text += "\nz";
  const cursiv::TextDocument d = doc(std::move(text));
  const auto start = std::chrono::steady_clock::now();
  for (cursiv::TextOffset k = 1; k <= 4000; ++k) {
    const cursiv::TextOffset at = 2 * (kUnits - k);
    CHECK(d.positionAt(at, cursiv::kNoCancel) == (cursiv::Position{0, at / 2}));
    CHECK(d.offsetAt({0, at / 2}, cursiv::kNoCancel) == at);
    CHECK(d.rangeAt(at, at + 2, cursiv::kNoCancel) ==
          (cursiv::Range{{0, at / 2}, {0, at / 2 + 1}}));
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}

// A column near the start of a long line that is not ASCII, or past its end,
// costs no count of the line, even after an edit elsewhere drops what was
// counted on it.
void a_line_end_costs_no_count_of_its_line() {
  constexpr cursiv::TextOffset kUnits = 1U << 22;
  std::string text;
  text.reserve(2 * kUnits + 2);
  for (cursiv::TextOffset i = 0; i < kUnits; ++i) text += "\xC3\xA9";
  text += "\nz";
  cursiv::TextDocument d = doc(std::move(text));
  const auto start = std::chrono::steady_clock::now();
  for (std::uint32_t k = 0; k < 2000; ++k) {
    const cursiv::TextDocumentContentChangeEvent change{
        cursiv::Range{{1, k + 1}, {1, k + 1}}, "z"};
    cursiv::TextDocument::update(d, std::span(&change, 1), k + 2);
    CHECK(d.offsetAt({0, 0}, cursiv::kNoCancel) == 0);
    CHECK(d.offsetAt({0, 1000}, cursiv::kNoCancel) == 2000);
    CHECK(d.offsetAt({0, ~0U}, cursiv::kNoCancel) == 2 * kUnits);
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
  CHECK(d.offsetAt({0, kUnits - 1}, cursiv::kNoCancel) == 2 * kUnits - 2);
  CHECK(d.offsetAt({0, kUnits}, cursiv::kNoCancel) == 2 * kUnits);
}

}  // namespace

// Both conversions count eight bytes at a time where the word ends on a
// boundary; a walk that reads one byte at a time is what says they agree.
void the_word_count_answers_what_a_byte_walk_answers() {
  constexpr std::string_view kPieces[] = {
      "a",  "z",    "\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\x98\x80", " ",
      "\n", "\r\n", "\r"};
  const auto units = [](std::string_view text, std::size_t from,
                        std::size_t to) {
    std::uint32_t n = 0;
    for (std::size_t at = from; at < to;) {
      const std::size_t step = cursiv::utf8Width(text[at]);
      n += step == 4 ? 2U : 1U;
      at += step;
    }
    return n;
  };
  for (unsigned seed = 1; seed <= 200; ++seed) {
    std::string text;
    unsigned x = seed;
    for (int i = 0; i < 40; ++i) {
      x = (x * 1103515245U) + 12345U;
      text += kPieces[(x >> 16U) % 9];
    }
    const cursiv::TextDocument d =
        cursiv::TextDocument::create("file:///a", "t", 1, text);
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 0; i < text.size();) {
      if (text[i] == '\r')
        starts.push_back(i +=
                         (i + 1 < text.size() && text[i + 1] == '\n') ? 2 : 1);
      else if (text[i] == '\n')
        starts.push_back(++i);
      else
        ++i;
    }
    for (std::size_t off = 0; off <= text.size(); ++off) {
      if (off < text.size() &&
          (static_cast<unsigned char>(text[off]) & 0xC0U) == 0x80U)
        continue;
      std::size_t line = 0;
      for (std::size_t i = 0; i < starts.size(); ++i)
        if (starts[i] <= off) line = i;
      std::size_t end =
          line + 1 < starts.size() ? starts[line + 1] : text.size();
      while (end > starts[line] &&
             (text[end - 1] == '\n' || text[end - 1] == '\r'))
        --end;
      const std::size_t clamped = off > end ? end : off;
      const cursiv::Position at =
          d.positionAt(static_cast<cursiv::TextOffset>(off), cursiv::kNoCancel);
      CHECK(at.line == line);
      CHECK(at.character == units(text, starts[line], clamped));
      CHECK(d.offsetAt(at, cursiv::kNoCancel) == clamped);
    }
  }
}

// A text that is not UTF-8 -- a Latin-1 file read from disk -- counts as an
// editor decoding it with replacement shows it: each maximal ill-formed
// subpart is one U+FFFD, one unit. The column never goes back.
void an_ill_formed_subpart_is_one_replacement() {
  const cursiv::TextDocument illFormed =
      doc("\xB0\xB0"
          "abcdefgh");
  CHECK(illFormed.positionAt(7, cursiv::kNoCancel).character == 7);
  CHECK(illFormed.positionAt(8, cursiv::kNoCancel).character == 8);
  const cursiv::Range r = illFormed.rangeAt(7, 8, cursiv::kNoCancel);
  CHECK(r.start.character <= r.end.character);
  CHECK(illFormed.offsetAt({0, 8}, cursiv::kNoCancel) == 8);
  // A Latin-1 e-acute reads as a lead whose sequence never comes.
  const cursiv::TextDocument latin1 =
      doc("\xE9"
          "abcdefghij");
  CHECK(latin1.positionAt(8, cursiv::kNoCancel).character == 8);
  CHECK(latin1.offsetAt({0, 1}, cursiv::kNoCancel) == 1);
  // A well-formed prefix cut short is one subpart, not one per byte.
  CHECK(doc("\xE2\x82"
            "A")
            .positionAt(3, cursiv::kNoCancel)
            .character == 2);
  // Overlong, surrogate and out-of-range forms are a subpart per byte.
  CHECK(doc("\xC0\x80").positionAt(2, cursiv::kNoCancel).character == 2);
  CHECK(doc("\xED\xA0\x80").positionAt(3, cursiv::kNoCancel).character == 3);
  CHECK(doc("\xF4\x90\x80\x80").positionAt(4, cursiv::kNoCancel).character ==
        4);
  CHECK(doc("\xF5z").positionAt(2, cursiv::kNoCancel).character == 2);
}

// A decoder written from the Encoding Standard's UTF-8 decoder, one item per
// scalar or U+FFFD: where it starts, how many bytes, how many units.
struct Item {
  std::size_t start;
  std::size_t units;
};

std::vector<Item> replacing_decode(std::string_view text) {
  std::vector<Item> items;
  std::size_t needed = 0, seen = 0, start = 0;
  unsigned lower = 0x80, upper = 0xBF;
  for (std::size_t i = 0; i < text.size();) {
    const auto b = static_cast<unsigned char>(text[i]);
    if (needed == 0) {
      start = i;
      if (b <= 0x7F) {
        items.push_back({i, 1});
      } else if (b >= 0xC2 && b <= 0xDF) {
        needed = 1;
      } else if (b >= 0xE0 && b <= 0xEF) {
        if (b == 0xE0) lower = 0xA0;
        if (b == 0xED) upper = 0x9F;
        needed = 2;
      } else if (b >= 0xF0 && b <= 0xF4) {
        if (b == 0xF0) lower = 0x90;
        if (b == 0xF4) upper = 0x8F;
        needed = 3;
      } else {
        items.push_back({i, 1});
      }
      ++i;
      continue;
    }
    if (b < lower || b > upper) {
      // The sequence so far is one replacement; this byte is read again.
      items.push_back({start, 1});
      needed = seen = 0;
      lower = 0x80;
      upper = 0xBF;
      continue;
    }
    lower = 0x80;
    upper = 0xBF;
    ++i;
    if (++seen == needed) {
      items.push_back({start, needed == 3 ? 2u : 1u});
      needed = seen = 0;
    }
  }
  if (needed != 0) items.push_back({start, 1});
  return items;
}

// Every offset of random lines -- well-formed runs long enough for the word
// count, invalid and truncated bytes between them -- against that decoder, and
// every column back.
void ill_formed_text_answers_what_a_replacing_decoder_answers() {
  constexpr std::string_view kPieces[] = {"abcdefgh",
                                          "a",
                                          "\xc3\xa9",
                                          "\xe2\x82\xac",
                                          "\xf0\x9f\x98\x80",
                                          "\n",
                                          "\r\n",
                                          "\x80",
                                          "\xbf",
                                          "\xc3",
                                          "\xe2\x82",
                                          "\xf0\x9f\x98",
                                          "\xc0\x80",
                                          "\xed\xa0\x80",
                                          "\xf5",
                                          "\xff"};
  constexpr std::size_t kCount = std::size(kPieces);
  unsigned x = 7;
  for (int round = 0; round < 1500; ++round) {
    std::string text;
    const int pieces = 1 + static_cast<int>((x >> 8U) % 24);
    for (int i = 0; i < pieces; ++i) {
      x = (x * 1103515245U) + 12345U;
      text += kPieces[(x >> 16U) % kCount];
    }
    const cursiv::TextDocument d = doc(text);
    const std::vector<Item> items = replacing_decode(text);
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 0; i < text.size();) {
      if (text[i] == '\r')
        starts.push_back(i +=
                         (i + 1 < text.size() && text[i + 1] == '\n') ? 2 : 1);
      else if (text[i] == '\n')
        starts.push_back(++i);
      else
        ++i;
    }
    std::uint32_t last = 0;
    std::size_t lastLine = 0;
    for (std::size_t off = 0; off <= text.size(); ++off) {
      std::size_t line = 0;
      for (std::size_t i = 0; i < starts.size(); ++i)
        if (starts[i] <= off) line = i;
      std::size_t end =
          line + 1 < starts.size() ? starts[line + 1] : text.size();
      while (end > starts[line] &&
             (text[end - 1] == '\n' || text[end - 1] == '\r'))
        --end;
      const std::size_t clamped = off > end ? end : off;
      std::uint32_t want = 0;
      for (const Item& item : items)
        if (item.start >= starts[line] && item.start < clamped)
          want += static_cast<std::uint32_t>(item.units);
      const cursiv::Position at =
          d.positionAt(static_cast<cursiv::TextOffset>(off), cursiv::kNoCancel);
      CHECK(at.line == line);
      CHECK(at.character == want);
      if (line == lastLine) CHECK(at.character >= last);
      last = at.character;
      lastLine = line;
    }
    // Back: a column maps to the first item that reaches it.
    for (std::size_t line = 0; line < starts.size(); ++line) {
      std::size_t end =
          line + 1 < starts.size() ? starts[line + 1] : text.size();
      while (end > starts[line] &&
             (text[end - 1] == '\n' || text[end - 1] == '\r'))
        --end;
      std::uint32_t total = 0;
      std::vector<std::pair<std::size_t, std::uint32_t>> bounds;
      for (const Item& item : items)
        if (item.start >= starts[line] && item.start < end) {
          bounds.emplace_back(item.start, total);
          total += static_cast<std::uint32_t>(item.units);
        }
      for (std::uint32_t column = 0; column <= total + 1; ++column) {
        std::size_t want = end;
        for (const auto& [start, before] : bounds)
          if (before >= column) {
            want = start;
            break;
          }
        CHECK(d.offsetAt({static_cast<std::uint32_t>(line), column},
                         cursiv::kNoCancel) == want);
      }
    }
  }
}

// A line many blocks long, ill-formed bytes included, answers what the
// replacing decoder answers: both ways, and from a cursor that starts far in.
void a_long_line_answers_what_a_replacing_decoder_answers() {
  constexpr std::string_view kPieces[] = {
      "abcdefgh", "a",    "\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\x98\x80",
      "\x80",     "\xc3", "\xe2\x82", "\xf0\x9f\x98", "\xed\xa0\x80",
      "\xff"};
  unsigned x = 11;
  for (int round = 0; round < 8; ++round) {
    std::string text;
    while (text.size() < 5 * 4096 + 77) {
      x = (x * 1103515245U) + 12345U;
      text += kPieces[(x >> 16U) % std::size(kPieces)];
    }
    const std::size_t end = text.size();
    text += "\nz\xc3\xa9";
    cursiv::TextDocument d = doc(text);
    std::uint32_t column = 0;
    std::size_t k = 0;
    for (const Item& item : replacing_decode(text)) {
      if (item.start >= end) break;
      const auto at = static_cast<cursiv::TextOffset>(item.start);
      CHECK(d.positionAt(at, cursiv::kNoCancel) ==
            (cursiv::Position{0, column}));
      CHECK(d.offsetAt({0, column}, cursiv::kNoCancel) == at);
      if (++k % 97 == 0) {
        cursiv::TextDocument::Cursor cursor(d, at, cursiv::kNoCancel);
        CHECK(cursor.positionAt(at) == (cursiv::Position{0, column}));
      }
      column += static_cast<std::uint32_t>(item.units);
    }
    CHECK(d.positionAt(static_cast<cursiv::TextOffset>(end),
                       cursiv::kNoCancel) == (cursiv::Position{0, column}));
    CHECK(d.offsetAt({0, column + 1}, cursiv::kNoCancel) == end);
    // An edit before the marks moves every column after it.
    const cursiv::TextDocumentContentChangeEvent change{
        cursiv::Range{{0, 0}, {0, 0}}, "\xf0\x9f\x98\x80"};
    cursiv::TextDocument::update(d, std::span(&change, 1), 2);
    CHECK(d.positionAt(static_cast<cursiv::TextOffset>(end + 4),
                       cursiv::kNoCancel) == (cursiv::Position{0, column + 2}));
    CHECK(d.offsetAt({0, column + 2}, cursiv::kNoCancel) == end + 4);
  }
}

void run() {
  identity_is_readonly();
  a_cancelled_line_index_can_be_retried();
  lines_and_columns();
  a_lone_cr_ends_a_line();
  a_moved_from_document_forgets_its_lines();
  columns_count_utf16_units();
  an_ascii_line_answers_in_bytes();
  mixed_line_breaks_at_every_alignment();
  the_flag_holds_past_sixty_four_lines();
  a_far_column_costs_a_block_of_its_line();
  a_line_end_costs_no_count_of_its_line();
  the_word_count_answers_what_a_byte_walk_answers();
  an_ill_formed_subpart_is_one_replacement();
  ill_formed_text_answers_what_a_replacing_decoder_answers();
  a_long_line_answers_what_a_replacing_decoder_answers();
  a_range_is_a_pair();
  changes_apply_in_order();
  ranged_changes_keep_the_lines_right();
  a_moved_document_keeps_its_lines();
  edits_leave_the_document_alone();
  equal_starts_keep_the_array_order();
  an_inverted_range_is_straightened();
  edits_are_sorted_after_normalizing_their_ranges();
  overlapping_edits_are_refused();
}

}  // namespace text_document

// A cursor walking a document answers each offset as the document does.
namespace text_document_cursor {

using cursiv::TextDocument;
using cursiv::TextOffset;
using Cursor = cursiv::TextDocument::Cursor;

namespace {

void matches_position_at(const std::string& text) {
  const auto document = TextDocument::create("file:///cursor", "test", 1, text);
  const auto size = static_cast<TextOffset>(text.size());
  for (const TextOffset first : {TextOffset{0}, size / 2, size}) {
    Cursor cursor(document, first, cursiv::kNoCancel);
    for (TextOffset offset = first; offset <= size; ++offset) {
      const auto expected = document.positionAt(offset, cursiv::kNoCancel);
      CHECK(cursor.positionAt(offset) == expected);
      CHECK(cursor.positionAt(offset) == expected);
    }
    CHECK(cursor.positionAt(std::numeric_limits<TextOffset>::max()) ==
          document.positionAt(std::numeric_limits<TextOffset>::max(),
                              cursiv::kNoCancel));
  }
}

void unicode_and_line_boundaries() {
  for (const std::string_view text : {
           "",
           "ascii",
           "\n\r\r\n",
           "a\rb\r\nc\nd\r\n",
           "a\xc3\xa9\xf0\x9f\x98\x80z\r\n\xe4\xb8\xad\n",
           "\xe2\x82"
           "A\r\n\xc0\x80\xed\xa0\x80\xf4\x90\x80\x80",
           "abcdefgh\xf0\x9f\x98\x80\xe2\x82\xacijklmnop",
       })
    matches_position_at(std::string(text));

  std::string manyLines;
  for (int i = 0; i < 140; ++i)
    manyLines += i % 3 == 0 ? "\xc3\xa9\xf0\x9f\x98\x80\r\n" : "abcdefgh\r\n";
  matches_position_at(manyLines);
}

// Include every byte offset, even inside a scalar or a malformed subpart.
// Adjacent pieces can also join into a valid sequence, so these exercise both
// the vectorised well-formed path and the replacement decoder.
void generated_texts_match_the_public_conversion() {
  constexpr std::string_view pieces[] = {"abcdefgh",
                                         "a",
                                         "\xc3\xa9",
                                         "\xe2\x82\xac",
                                         "\xf0\x9f\x98\x80",
                                         "\n",
                                         "\r\n",
                                         "\r",
                                         "\x80",
                                         "\xbf",
                                         "\xc3",
                                         "\xe2\x82",
                                         "\xf0\x9f\x98",
                                         "\xc0\x80",
                                         "\xed\xa0\x80",
                                         "\xf5",
                                         "\xff"};
  std::uint32_t state = 7;
  for (int round = 0; round < 1000; ++round) {
    std::string text;
    for (int i = 0; i < 24; ++i) {
      state = state * 1103515245U + 12345U;
      text += pieces[(state >> 16U) % std::size(pieces)];
    }
    matches_position_at(text);
  }
}

void sparse_offsets_and_independent_cursors() {
  std::string text;
  for (int i = 0; i < 10000; ++i) text += "long prefix\r\n";
  text += "\xc3\xa9\xf0\x9f\x98\x80 end\n";
  const auto document = TextDocument::create("file:///sparse", "test", 1, text);
  const auto size = static_cast<TextOffset>(text.size());
  Cursor full(document, 0, cursiv::kNoCancel);
  Cursor range(document, size - 10, cursiv::kNoCancel);
  CHECK(full.positionAt(1) == document.positionAt(1, cursiv::kNoCancel));
  CHECK(range.positionAt(size - 10) ==
        document.positionAt(size - 10, cursiv::kNoCancel));
  CHECK(full.positionAt(size - 7) ==
        document.positionAt(size - 7, cursiv::kNoCancel));
  CHECK(range.positionAt(size - 7) ==
        document.positionAt(size - 7, cursiv::kNoCancel));
  CHECK(full.positionAt(size) == document.positionAt(size, cursiv::kNoCancel));
  CHECK(range.positionAt(size) == document.positionAt(size, cursiv::kNoCancel));
}

void line_ends_and_transitions_match_the_public_conversion() {
  const std::string text = "é😀\r\n\r\nx\r最後";
  const auto document = TextDocument::create("file:///lines", "test", 1, text);
  constexpr auto pastEnd = std::numeric_limits<TextOffset>::max();
  for (const TextOffset first : {0U, 1U, 3U, 7U, 8U, 99U}) {
    Cursor cursor(document, first, cursiv::kNoCancel);
    auto position = cursor.positionAt(first);
    for (;;) {
      const auto end =
          document.offsetAt({position.line, pastEnd}, cursiv::kNoCancel);
      CHECK(cursor.lineEnd() == document.positionAt(end, cursiv::kNoCancel));
      CHECK(cursor.lineEnd() == document.positionAt(end, cursiv::kNoCancel));
      if (position.line + 1 == document.lineCount(cursiv::kNoCancel)) {
        CHECK(!cursor.crossesLine(pastEnd));
        break;
      }
      const auto next =
          document.offsetAt({position.line + 1, 0}, cursiv::kNoCancel);
      CHECK(!cursor.crossesLine(next - 1));
      CHECK(cursor.crossesLine(next));
      position = cursor.nextLine();
      CHECK(position == document.positionAt(next, cursiv::kNoCancel));
    }
  }
}

}  // namespace

void run() {
  unicode_and_line_boundaries();
  generated_texts_match_the_public_conversion();
  sparse_offsets_and_independent_cursors();
  line_ends_and_transitions_match_the_public_conversion();
}

}  // namespace text_document_cursor

// The workspace scan: the folders' claimed files reach the store built,
// the filter keeps what a language claims, the additional-documents hook runs
// before any folder, and `ready` resolves once the documents are in.
namespace workspace_manager {

namespace {

// A manager with a library of its own, loaded through the additional-documents
// hook.
class LibraryWorkspaceManager final : public cursiv::DefaultWorkspaceManager {
 public:
  using DefaultWorkspaceManager::DefaultWorkspaceManager;

 protected:
  void loadAdditionalDocuments(
      std::span<const cursiv::WorkspaceFolder>,
      cursiv::FunctionRef<void(std::string_view, std::string)> add) override {
    add("mem:///lib.ws", "datatype Library\n");
  }
};

struct World {
  cursiv::SharedCoreServices shared;
  cursiv::MemoryFileSystemProvider* disk = nullptr;

  explicit World(bool withLibrary = false) {
    auto memory = std::make_unique<cursiv::MemoryFileSystemProvider>();
    disk = memory.get();
    shared.fileSystemProvider = std::move(memory);
    if (withLibrary)
      shared.workspaceManager =
          std::make_unique<LibraryWorkspaceManager>(shared);
    cursiv::installDefaultSharedCoreServices(shared);
    (void)support::add_workspace<cursiv::CoreServices>(shared);
  }
};

void the_scan_builds_what_the_folders_hold() {
  World world;
  world.disk->addFile("file:///w/a.ws", "datatype A\n");
  world.disk->addFile("file:///w/sub/b.ws", "datatype B\n");
  world.disk->addFile("file:///w/note.txt", "not ours\n");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);

  const cursiv::Documents& store = *world.shared.documents;
  const auto a = store.getDocument("file:///w/a.ws");
  const auto b = store.getDocument("file:///w/sub/b.ws");
  CHECK(a != nullptr && b != nullptr);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(b->state.load() == cursiv::DocumentState::Validated);
  CHECK(store.getDocument("file:///w/note.txt") == nullptr);  // unclaimed
  CHECK(world.shared.workspaceManager->workspaceFolders().size() == 1);

  // Resolved once the documents are in: no wait left.
  CHECK(world.shared.workspaceManager->isReady());
  CHECK(world.shared.workspaceManager->waitUntilReady(cursiv::kNoCancel));
}

// A second scan links what was broken against what arrived, on the same parse.
void a_scan_relinks_what_is_broken_with_its_scopes_kept() {
  World world;
  world.disk->addFile("file:///w/use.ws", "entity E { f : Late }\n");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);
  const auto use = world.shared.documents->getDocument("file:///w/use.ws");
  CHECK(use != nullptr && use->hasLinkingErrors());
  if (use == nullptr) return;

  struct Scoped final : cursiv::DocumentPhaseListener {
    cursiv::DocumentId watched = cursiv::kNoDocument;
    std::atomic<unsigned> scoped{0};
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState state,
                         const cursiv::CancellationToken&) override {
      if (document.id == watched &&
          state == cursiv::DocumentState::ComputedScopes)
        ++scoped;
    }
  } phases;
  phases.watched = use->id;
  world.shared.documentBuilder->addDocumentPhaseListener(phases);
  world.disk->addFile("file:///w/late.ws", "datatype Late\n");
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);
  world.shared.documentBuilder->removeDocumentPhaseListener(phases);
  CHECK(!use->hasLinkingErrors());
  CHECK(!use->localSymbols.empty());
  CHECK(phases.scoped == 0);
}

void a_folder_update_obeys_the_scan_read_policy() {
  using Manager = cursiv::DefaultWorkspaceManager;
  struct Files final : cursiv::MemoryFileSystemProvider {
    std::vector<cursiv::FileSystemNode> readDirectory(
        std::string_view uri) const override {
      if (uri == "file:///w/sub") throw cursiv::FileSystemError("unreadable");
      return MemoryFileSystemProvider::readDirectory(uri);
    }
  };
  World world;
  auto files = std::make_unique<Files>();
  files->addFile("file:///w/a.ws", "datatype A");
  files->addFile("file:///w/sub/b.ws", "datatype B");
  world.shared.fileSystemProvider = std::move(files);
  auto& shared = world.shared;
  const std::string_view folder[] = {"file:///w"};
  shared.workspaceManager =
      std::make_unique<Manager>(shared, Manager::ReadErrors::Throw);
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { shared.documentBuilder->update(folder, {}, cursiv::kNoCancel); }));
  struct CustomFolders final : Manager {
    using Manager::Manager;
    cursiv::WorkspaceFolder root{"file:///w/sub", "sub"};
    std::span<const cursiv::WorkspaceFolder> workspaceFolders()
        const noexcept override {
      return {&root, 1};
    }
  };
  const auto& log = support::capture_observations(shared);
  shared.workspaceManager = std::make_unique<CustomFolders>(shared);
  shared.documentBuilder->update(folder, {}, cursiv::kNoCancel);
  CHECK(log.seen.size() == 1);
  CHECK(!log.seen.empty() &&
        log.seen.front().code ==
            cursiv::ObservationCode::WorkspaceBootstrapFailed &&
        log.seen.front().severity == cursiv::ObservationSeverity::Error);
  CHECK(shared.documents->hasDocument("file:///w/a.ws"));
  CHECK(!shared.documents->hasDocument("file:///w/sub/b.ws"));
}

void an_unclaimed_file_kept_by_a_custom_filter_is_skipped() {
  struct IncludeAll final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
    bool shouldIncludeEntry(const cursiv::FileSystemNode&) const override {
      return true;
    }
  };
  World world;
  world.shared.workspaceManager = std::make_unique<IncludeAll>(world.shared);
  world.disk->addFile("file:///w/a.ws", "datatype A\n");
  world.disk->addFile("file:///w/unknown.txt", "not a language");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);
  CHECK(world.shared.documents->all().size() == 1);
  CHECK(world.shared.documents->hasDocument("file:///w/a.ws"));

  world.disk->addFile("file:///w/z.ws", "datatype Z");
  const std::string_view changed[] = {"file:///w"};
  CHECK(!support::throws<cursiv::ServiceRegistryError>([&] {
    world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  }));
  CHECK(world.shared.documents->hasDocument("file:///w/z.ws"));
  const std::string_view unknown[] = {"file:///w/unknown.txt"};
  CHECK(!support::throws<cursiv::ServiceRegistryError>([&] {
    world.shared.documentBuilder->update(unknown, {}, cursiv::kNoCancel);
  }));
  CHECK(!world.shared.documents->hasDocument("file:///w/unknown.txt"));
}

void the_filter_keeps_what_a_language_claims() {
  World world;
  const cursiv::WorkspaceManager& manager = *world.shared.workspaceManager;
  CHECK(manager.shouldIncludeEntry(
      {.isFile = true, .isDirectory = false, .uri = "file:///w/a.ws"}));
  CHECK(!manager.shouldIncludeEntry(
      {.isFile = true, .isDirectory = false, .uri = "file:///w/a.txt"}));
  // A hidden entry is refused, file and directory the same.
  CHECK(!manager.shouldIncludeEntry(
      {.isFile = false, .isDirectory = true, .uri = "file:///w/.git"}));
}

// The memory provider keys a file as `normalizeUri` spells it: added under
// an upper-case scheme, it reads back under either case, and a workspace
// opened on the same upper-case folder finds it.
void an_upper_case_scheme_names_the_same_file() {
  World world;
  world.disk->addFile("MEM:///w/a.ws", "datatype A\n");
  CHECK(world.disk->readFile("MEM:///w/a.ws") == "datatype A\n");
  CHECK(world.disk->readFile("mem:///w/a.ws") == "datatype A\n");
  const cursiv::WorkspaceFolder folders[] = {{"MEM:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);
  const auto a = world.shared.documents->getDocument("MEM:///w/a.ws");
  CHECK(a != nullptr && a->state.load() == cursiv::DocumentState::Validated);
}

// A root narrower than its workspace folder: an entry inside the folder but
// outside the root is one the scan never reaches, so it is not included. Only
// an entry no workspace folder holds is judged on its own.
void an_entry_outside_the_root_of_its_folder_is_not_included() {
  struct SourceRoot final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
    cursiv::WorkspaceFolder folder{"mem:///w", "w"};
    std::span<const cursiv::WorkspaceFolder> workspaceFolders()
        const noexcept override {
      return {&folder, 1};
    }

   protected:
    std::string getRootFolder(
        const cursiv::WorkspaceFolder& folder) const override {
      return cursiv::normalizeUri(folder.uri) + "/src";
    }
  };
  World world;
  world.shared.workspaceManager = std::make_unique<SourceRoot>(world.shared);
  world.disk->addFile("mem:///w/src/a.ws", "datatype A\n");
  world.disk->addFile("mem:///w/docs/b.ws", "datatype B\n");
  auto& workspace = *world.shared.workspaceManager;
  CHECK(!workspace.isIncluded({true, false, "mem:///w/docs/b.ws"}));
  workspace.initializeWorkspace(workspace.workspaceFolders(),
                                cursiv::kNoCancel);
  CHECK(world.shared.documents->hasDocument("mem:///w/src/a.ws"));
  CHECK(!world.shared.documents->hasDocument("mem:///w/docs/b.ws"));

  const cursiv::WorkspaceManager& manager = *world.shared.workspaceManager;
  const auto file = [](std::string uri) {
    return cursiv::FileSystemNode{
        .isFile = true, .isDirectory = false, .uri = std::move(uri)};
  };
  CHECK(manager.isIncluded(file("mem:///w/src/a.ws")));
  CHECK(!manager.isIncluded(file("mem:///w/src/out%2Fa.ws")));
  CHECK(!manager.isIncluded(file("mem:///w/src/.cache%2Fa.ws")));
  CHECK(!manager.isIncluded(file("mem:///w/docs/b.ws")));
  CHECK(manager.isIncluded(file("mem:///elsewhere/c.ws")));
  cursiv::CancellationTokenSource cancelled;
  cancelled.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)manager.searchFolder("mem:///w/empty", cancelled.get_token());
  }));
}

// The hook's documents are in the store and built, workspace files beside
// them, even when the folders hold nothing at all.
void additional_documents_load_even_without_folders() {
  World world(/*withLibrary=*/true);
  world.shared.workspaceManager->initializeWorkspace({}, cursiv::kNoCancel);
  const auto library = world.shared.documents->getDocument("mem:///lib.ws");
  CHECK(library != nullptr);
  CHECK(library->state.load() == cursiv::DocumentState::Validated);
}

void the_scan_relinks_an_open_document_built_before_startup() {
  World world;
  const auto document = world.shared.documents->createDocument(
      "file:///w/open.ws", "entity E { f : Library }\n", cursiv::kNoCancel);
  document->isOpen = true;
  cursiv::Document* documents[] = {document.get()};
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        world.shared.documentBuilder->build(documents, token);
      });
  CHECK(document->hasLinkingErrors());
  CHECK(!document->diagnostics.empty());
  const auto* root = document->parseResult.value;
  const auto revision = document->buildRevision;

  world.disk->addFile("file:///w/library.ws", "datatype Library\n");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        world.shared.workspaceManager->initializeWorkspace(folders, token);
      });
  CHECK(!document->hasLinkingErrors());
  CHECK(document->diagnostics.empty());
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
  CHECK(document->parseResult.value == root);
  CHECK(document->buildRevision == revision);
}

void a_scan_updates_existing_links_and_keeps_the_requested_options() {
  World world;
  world.disk->addFile("file:///w/b.ws", "datatype Same");
  world.disk->addFile("file:///w/use.ws", "entity E { f : Same }");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);
  const auto use = world.shared.documents->getDocument("file:///w/use.ws");
  const auto* root = use->parseResult.value;
  const auto revision = use->buildRevision;
  const auto target = [&] {
    const auto* entity = cursiv::ast_cast<ws::ast::Entity>(
        use->parseResult.valueAs<ws::ast::Workspace>()->elements[0]);
    const auto* resolved = entity->features[0]->type.get();
    return resolved == nullptr ? std::string{} : resolved->getDocument()->uri;
  };
  CHECK(target() == "file:///w/b.ws");
  world.disk->addFile("file:///w/a.ws", "datatype Same");
  world.shared.workspaceManager->initialBuildOptions() = {false, {}};
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        world.shared.workspaceManager->initializeWorkspace(folders, token);
      });
  CHECK(target() == "file:///w/a.ws");
  CHECK(use->parseResult.value == root);
  CHECK(use->buildRevision == revision);
  CHECK(use->state.load() == cursiv::DocumentState::IndexedReferences);
}

// The option set before the first scan governs the first build: a broken
// reference publishes nothing when the scan was asked not to validate.
void the_initial_options_govern_the_first_build() {
  World world;
  world.disk->addFile("file:///w/a.ws", "entity E { f : Missing }\n");
  world.shared.workspaceManager->initialBuildOptions() =
      cursiv::BuildOptions{false, {}};
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);

  const auto a = world.shared.documents->getDocument("file:///w/a.ws");
  CHECK(a != nullptr);
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(a->diagnostics.empty());  // asked for none, published none
}

// The first scan asks what an update asks, so a keystroke gives its
// diagnostics again: neither runs a slow check unasked.
void the_scan_asks_what_an_update_asks() {
  World world;
  world.shared.serviceRegistry->all()[0]
      ->validationRegistry->registerAfterDocument(
          [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
             const cursiv::CancellationToken&) {
            accept.diagnostic(cursiv::TextRange{0, 0},
                              cursiv::DiagnosticSeverity::Warning,
                              "slow check ran");
          },
          &cursiv::kSlow);
  world.disk->addFile("file:///w/a.ws", "datatype A\n");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);
  const auto a = world.shared.documents->getDocument("file:///w/a.ws");
  CHECK(a != nullptr && a->state.load() == cursiv::DocumentState::Validated);
  CHECK(a != nullptr && a->diagnostics.empty());
  const std::string_view changed[] = {"file:///w/a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(a != nullptr && a->diagnostics.empty());
}

// `ready` resolves whatever the scan met, a hook that throws included: the
// failure still reaches the caller, and nobody awaiting the scan is left
// waiting forever.
void ready_resolves_when_the_scan_throws() {
  struct Failing final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;

   protected:
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder>,
        cursiv::FunctionRef<void(std::string_view, std::string)>) override {
      throw std::runtime_error("the library is gone");
    }
  };
  World world;
  world.shared.workspaceManager = std::make_unique<Failing>(world.shared);
  CHECK(support::throws<std::runtime_error>([&] {
    world.shared.workspaceManager->initializeWorkspace({}, cursiv::kNoCancel);
  }));
  CHECK(world.shared.workspaceManager->isReady());
}

// A folder's files are read and parsed on the pool, and still enter the store
// in the order of the walk: the ids a scan reading them one by one gives.
void the_scan_parses_a_folder_on_the_pool() {
  struct Together final : cursiv::DefaultDocumentFactory {
    using DefaultDocumentFactory::DefaultDocumentFactory;
    mutable std::latch entered{2};
    mutable std::atomic<unsigned> calls{0};
    mutable std::atomic<bool> overlapped{true};

   protected:
    void parse(cursiv::Document& document, const cursiv::CoreServices& services,
               const cursiv::CancellationToken& token) const override {
      if (calls.fetch_add(1) < 2) entered.count_down();
      // Two files must be parsed together. A timeout reports a serial scan
      // without hanging.
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!entered.try_wait() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
      if (!entered.try_wait()) overlapped = false;
      DefaultDocumentFactory::parse(document, services, token);
    }
  };
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  auto factory = std::make_unique<Together>(world.shared);
  const Together& observed = *factory;
  world.shared.documentFactory = std::move(factory);
  world.disk->addFile("file:///w/b.ws", "datatype B\n");
  world.disk->addFile("file:///w/a.ws", "entity A { f : C }\n");
  world.disk->addFile("file:///w/sub/c.ws", "datatype C\n");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);

  CHECK(observed.calls == 3);
  CHECK(observed.overlapped);
  const cursiv::Documents& store = *world.shared.documents;
  const std::vector<std::string> walked =
      world.shared.workspaceManager->searchFolder("file:///w",
                                                  cursiv::kNoCancel);
  CHECK(walked.size() == 3);
  for (std::size_t i = 0; i < walked.size(); ++i)
    CHECK(store.getDocumentId(walked[i]) == static_cast<cursiv::DocumentId>(i));
  const auto a = store.getDocument("file:///w/a.ws");
  CHECK(a != nullptr && !a->hasLinkingErrors());
  CHECK(a != nullptr && a->state.load() == cursiv::DocumentState::Validated);
}

void a_parser_failure_is_local_to_its_document() {
  using enum cursiv::DocumentState;
  using enum cursiv::WaitOutcome;
  struct Failing final : cursiv::DefaultDocumentFactory {
    using DefaultDocumentFactory::DefaultDocumentFactory;
    void parse(cursiv::Document& document, const cursiv::CoreServices& services,
               const cursiv::CancellationToken& token) const override {
      if (document.textDocument().getText() == "broken")
        throw std::runtime_error("test parser");
      if (document.textDocument().getText() == "exhausted")
        throw std::bad_alloc();
      DefaultDocumentFactory::parse(document, services, token);
    }
  };
  World world;
  world.shared.documentFactory = std::make_unique<Failing>(world.shared);
  world.disk->addFile("file:///w/a.ws", "entity A { f : B }");
  world.disk->addFile("file:///w/b.ws", "broken");
  world.disk->addFile("file:///w/c.ws", "datatype C");
  const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
  world.shared.workspaceManager->initializeWorkspace(folders,
                                                     cursiv::kNoCancel);
  auto& builder = *world.shared.documentBuilder;
  const auto& store = *world.shared.documents;
  const auto a = store.getDocument("file:///w/a.ws");
  const auto b = store.getDocument("file:///w/b.ws");
  const auto c = store.getDocument("file:///w/c.ws");
  CHECK(a && b && c);
  if (!a || !b || !c) return;
  CHECK(world.shared.workspaceManager->isReady());
  CHECK(builder.waitUntil(Validated, cursiv::kNoCancel) == Reached);
  CHECK(builder.waitUntil(Validated, c->id, cursiv::kNoCancel) == Reached);
  CHECK(builder.waitUntil(Validated, a->id, cursiv::kNoCancel) == Reached);
  CHECK(a->hasLinkingErrors());

  const auto failed = [&] {
    CHECK(b->buildFailed && b->state == Changed && !b->hasAst());
    CHECK(b->textDocument().getText() == "broken");
    CHECK(builder.waitUntil(Parsed, b->id, cursiv::kNoCancel) == BuildFailed);
    CHECK(b->diagnostics.size() == 1);
    if (!b->diagnostics.empty()) {
      CHECK(b->diagnostics[0].code == "language-service-error");
      CHECK(b->diagnostics[0].message == "Parsing failed: test parser");
    }
  };
  failed();
  const std::string_view changed[] = {b->uri};
  world.disk->addFile(b->uri, "datatype B");
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(builder.waitUntil(Validated, b->id, cursiv::kNoCancel) == Reached);
  CHECK(!b->buildFailed && b->diagnostics.empty());
  CHECK(!a->hasLinkingErrors());
  world.disk->addFile(b->uri, "broken");
  builder.update(changed, {}, cursiv::kNoCancel);
  failed();
  CHECK(a->hasLinkingErrors());
  CHECK(c->state == Validated && c->diagnostics.empty());

  world.disk->addFile(b->uri, "exhausted");
  CHECK(support::throws<std::bad_alloc>(
      [&] { builder.update(changed, {}, cursiv::kNoCancel); }));
  CHECK(!b->buildFailed && b->diagnostics.empty());
  CHECK(builder.waitUntil(Validated, cursiv::kNoCancel) == BuildFailed);
}

}  // namespace

void run() {
  the_scan_builds_what_the_folders_hold();
  a_folder_update_obeys_the_scan_read_policy();
  a_scan_relinks_what_is_broken_with_its_scopes_kept();
  the_filter_keeps_what_a_language_claims();
  an_upper_case_scheme_names_the_same_file();
  an_entry_outside_the_root_of_its_folder_is_not_included();
  an_unclaimed_file_kept_by_a_custom_filter_is_skipped();
  additional_documents_load_even_without_folders();
  the_scan_relinks_an_open_document_built_before_startup();
  a_scan_updates_existing_links_and_keeps_the_requested_options();
  the_initial_options_govern_the_first_build();
  the_scan_asks_what_an_update_asks();
  ready_resolves_when_the_scan_throws();
  if (support::kHasThreads) the_scan_parses_a_folder_on_the_pool();
  a_parser_failure_is_local_to_its_document();
}

}  // namespace workspace_manager

int main() {
  ast_node_locator::run();
  document_builder::run();
  document_factory::run();
  document::run();
  documents::run();
  file_system_provider::run();
  index_manager::run();
  local_symbols::run();
  memory_file_system_provider::run();
  text_document::run();
  text_document_cursor::run();
  workspace_manager::run();
  return cursiv::test::report("workspace");
}
