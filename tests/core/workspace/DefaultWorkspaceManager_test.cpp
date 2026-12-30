// The workspace scan: the folders' claimed files reach the store built,
// the filter keeps what a language claims, the additional-documents hook runs
// before any folder, and `ready` resolves once the documents are in.

#include "cursiv/workspace/DefaultWorkspaceManager.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/LocalSymbols.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "support/Builds.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
namespace {

using support::add_slow_check;
using support::install;
using support::Meeting;
using support::RefusingFiles;
using support::stopped_token;
using support::target_document;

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

// One language over files in memory.
struct World : support::CoreWorkspace {
  RefusingFiles& disk = install<RefusingFiles>(shared.fileSystemProvider);

  // Scans the folder `file:///w`.
  void scan(const cursiv::CancellationToken& token = cursiv::kNoCancel) const {
    const cursiv::WorkspaceFolder folders[] = {{"file:///w", "w"}};
    shared.workspaceManager->initializeWorkspace(folders, token);
  }
};

void the_scan_builds_what_the_folders_hold() {
  const World world;
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  world.disk.addFile("file:///w/sub/b.ws", "datatype B\n");
  world.disk.addFile("file:///w/note.txt", "not ours\n");
  world.scan();

  const cursiv::Documents& store = *world.shared.documents;
  const auto a = store.getDocument("file:///w/a.ws");
  const auto b = store.getDocument("file:///w/sub/b.ws");
  CHECK(a != nullptr && b != nullptr);
  CHECK(a->state.load() == cursiv::DocumentState::Validated);
  CHECK(b->state.load() == cursiv::DocumentState::Validated);
  CHECK(store.getDocument("file:///w/note.txt") == nullptr);  // unclaimed
  CHECK(world.shared.workspaceManager->workspaceFolders().size() == 1);

  CHECK(world.shared.workspaceManager->isReady());
}

// A library document already held when the scan starts stays, and the folder
// links against it.
void the_scan_keeps_a_held_library_document() {
  World world;
  auto& shared = world.shared;
  install<LibraryWorkspaceManager>(shared.workspaceManager, shared);
  world.disk.addFile("file:///w/a.ws", "entity A { f : Edited }\n");
  const auto* held = world.add("mem:///lib.ws", "datatype Edited\n");
  world.scan();
  CHECK(shared.documents->getDocument("mem:///lib.ws").get() == held);
  const auto a = shared.documents->getDocument("file:///w/a.ws");
  CHECK(a != nullptr && !a->hasLinkingErrors());
}

// A second scan links what was broken against what arrived, on the same parse.
void a_scan_relinks_what_is_broken_with_its_scopes_kept() {
  const World world;
  world.disk.addFile("file:///w/use.ws", "entity E { f : Late }\n");
  world.scan();
  const auto use = world.shared.documents->getDocument("file:///w/use.ws");
  CHECK(use != nullptr && use->hasLinkingErrors());
  if (use == nullptr) return;

  std::atomic<unsigned> scoped{0};
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.documentPhase = [&](auto& document, auto state) {
        if (document.id == use->id &&
            state == cursiv::DocumentState::ComputedScopes)
          ++scoped;
      }});
  world.disk.addFile("file:///w/late.ws", "datatype Late\n");
  world.scan();
  CHECK(!use->hasLinkingErrors());
  CHECK(!use->localSymbols.empty());
  CHECK(scoped == 0);
}

// A refused root is reported as a startup failure and skipped: the other
// folders are read and `ready` resolves, or every request waiting for the scan
// would wait forever.
void a_refused_root_is_said_and_the_others_are_read() {
  World world;
  auto& shared = world.shared;
  const auto& log = support::capture_observations(shared);
  world.disk.refused = "file:///gone";
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  const cursiv::WorkspaceFolder folders[] = {{"file:///gone", "gone"},
                                             {"file:///w", "w"}};
  CHECK(!support::throws<cursiv::FileSystemError>([&] {
    shared.workspaceManager->initializeWorkspace(folders, cursiv::kNoCancel);
  }));
  CHECK(shared.documents->hasDocument("file:///w/a.ws"));
  CHECK(shared.workspaceManager->isReady());
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code == cursiv::ObservationCode::WorkspaceBootstrapFailed &&
        log.seen[0].severity == cursiv::ObservationSeverity::Error);
}

// A subfolder's refusal is said and stepped over: the scan keeps its
// siblings, and nothing propagates.
void a_refused_subfolder_is_said_and_stepped_over() {
  World world;
  const auto& log = support::capture_observations(world.shared);
  world.disk.refused = "file:///w/sub";
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  world.disk.addFile("file:///w/sub/b.ws", "datatype B\n");
  world.disk.addFile("file:///w/other/c.ws", "datatype C\n");
  world.scan();

  const auto& store = *world.shared.documents;
  CHECK(store.hasDocument("file:///w/a.ws"));
  CHECK(store.hasDocument("file:///w/other/c.ws"));
  CHECK(!store.hasDocument("file:///w/sub/b.ws"));
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code ==
            cursiv::ObservationCode::WorkspaceDirectoryReadFailed &&
        log.seen[0].severity == cursiv::ObservationSeverity::Warning);
}

// A file the scan found and could not read is said, as one an update cannot
// read is, and left out; the files beside it are read.
void an_unreadable_file_is_said_and_the_others_are_read() {
  World world;
  const auto& log = support::capture_observations(world.shared);
  world.disk.refused = "file:///w/b.ws";
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  world.disk.addFile("file:///w/b.ws", "datatype B\n");
  world.scan();

  CHECK(world.shared.documents->hasDocument("file:///w/a.ws"));
  CHECK(!world.shared.documents->hasDocument("file:///w/b.ws"));
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code ==
            cursiv::ObservationCode::WorkspaceDocumentReadFailed &&
        log.seen[0].severity == cursiv::ObservationSeverity::Warning &&
        log.seen[0].uri == "file:///w/b.ws");
}

// A changed folder an update cannot list is said as the folder it is, not as
// the workspace root the scan read.
void a_changed_folder_no_update_can_list_is_a_folder() {
  World world;
  auto& log = support::capture_observations(world.shared);
  world.disk.refused = "file:///w/sub";
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  world.disk.addFile("file:///w/sub/b.ws", "datatype B\n");
  world.scan();
  log.seen.clear();

  const std::string_view changed[] = {"file:///w/sub"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code ==
            cursiv::ObservationCode::WorkspaceDirectoryReadFailed &&
        log.seen[0].severity == cursiv::ObservationSeverity::Warning &&
        log.seen[0].uri == "file:///w/sub");
}

// Only a root stops the scan: an unreadable subfolder is reported and skipped.
void a_folder_update_obeys_the_scan_read_policy() {
  using Manager = cursiv::DefaultWorkspaceManager;
  World world;
  world.disk.refused = "file:///w/sub";
  world.disk.addFile("file:///w/a.ws", "datatype A");
  world.disk.addFile("file:///w/sub/b.ws", "datatype B");
  auto& shared = world.shared;
  const std::string_view folder[] = {"file:///w"};
  struct CustomFolders final : Manager {
    using Manager::Manager;
    cursiv::WorkspaceFolder root{"file:///w/sub/", "sub"};
    std::span<const cursiv::WorkspaceFolder> workspaceFolders()
        const noexcept override {
      return {&root, 1};
    }
  };
  auto& log = support::capture_observations(shared);
  using ReadErrors = cursiv::SharedCoreServices::ReadErrors;
  shared.readErrors = ReadErrors::Throw;
  shared.documentBuilder->update(folder, {}, cursiv::kNoCancel);
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code ==
            cursiv::ObservationCode::WorkspaceDirectoryReadFailed &&
        log.seen[0].message == "refused");
  log.seen.clear();
  shared.workspaceManager = std::make_unique<CustomFolders>(shared);
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { shared.documentBuilder->update(folder, {}, cursiv::kNoCancel); }));
  CHECK(log.seen.empty());
  shared.readErrors = ReadErrors::Report;
  shared.documentBuilder->update(folder, {}, cursiv::kNoCancel);
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code == cursiv::ObservationCode::WorkspaceBootstrapFailed &&
        log.seen[0].severity == cursiv::ObservationSeverity::Error);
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
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  world.disk.addFile("file:///w/unknown.txt", "not a language");
  world.scan();
  CHECK(world.shared.documents->all().size() == 1);
  CHECK(world.shared.documents->hasDocument("file:///w/a.ws"));

  world.disk.addFile("file:///w/z.ws", "datatype Z");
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
  const World world;
  world.disk.addFile("MEM:///w/a.ws", "datatype A\n");
  CHECK(world.disk.readFile("MEM:///w/a.ws") == "datatype A\n");
  CHECK(world.disk.readFile("mem:///w/a.ws") == "datatype A\n");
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
  auto& manager =
      install<SourceRoot>(world.shared.workspaceManager, world.shared);
  world.disk.addFile("mem:///w/src/a.ws", "datatype A\n");
  world.disk.addFile("mem:///w/docs/b.ws", "datatype B\n");
  CHECK(!manager.isIncluded({true, false, "mem:///w/docs/b.ws"}));
  manager.initializeWorkspace(manager.workspaceFolders(), cursiv::kNoCancel);
  CHECK(world.shared.documents->hasDocument("mem:///w/src/a.ws"));
  CHECK(!world.shared.documents->hasDocument("mem:///w/docs/b.ws"));

  const auto file = [](std::string uri) {
    return cursiv::FileSystemNode{
        .isFile = true, .isDirectory = false, .uri = std::move(uri)};
  };
  CHECK(manager.isIncluded(file("mem:///w/src/a.ws")));
  CHECK(!manager.isIncluded(file("mem:///w/src/out%2Fa.ws")));
  CHECK(!manager.isIncluded(file("mem:///w/src/.cache%2Fa.ws")));
  CHECK(!manager.isIncluded(file("mem:///w/docs/b.ws")));
  CHECK(manager.isIncluded(file("mem:///elsewhere/c.ws")));
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)manager.searchFolder("mem:///w/empty", stopped_token()); }));
}

// The hook's documents are in the store and built, workspace files beside
// them, even when the folders hold nothing at all.
void additional_documents_load_even_without_folders() {
  World world;
  auto& manager = install<LibraryWorkspaceManager>(
      world.shared.workspaceManager, world.shared);
  manager.initializeWorkspace({}, cursiv::kNoCancel);
  const auto library = world.shared.documents->getDocument("mem:///lib.ws");
  CHECK(library != nullptr);
  CHECK(library->state.load() == cursiv::DocumentState::Validated);

  // It stays when the folder that also holds it is no longer given.
  world.disk.addFile("mem:///other.ws", "datatype Other\n");
  const cursiv::WorkspaceFolder folders[] = {{"mem:///", "library"}};
  manager.initializeWorkspace(folders, cursiv::kNoCancel);
  for (int scan = 0; scan < 2; ++scan) {
    manager.initializeWorkspace({}, cursiv::kNoCancel);
    CHECK(world.shared.documents->getDocument("mem:///lib.ws") == library);
    CHECK(!world.shared.documents->hasDocument("mem:///other.ws"));
  }
}

// A folder can be read from another root: what a former folder shares with it
// stays, until the folder read from there goes too.
void a_document_read_from_another_root_goes_with_its_folder() {
  struct Rooted final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;

   protected:
    std::string getRootFolder(
        const cursiv::WorkspaceFolder& folder) const override {
      return folder.uri == "file:///q" ? "file:///p/shared" : folder.uri;
    }
  };
  World world;
  auto& manager = install<Rooted>(world.shared.workspaceManager, world.shared);
  world.disk.addFile("file:///p/a.ws", "datatype A\n");
  world.disk.addFile("file:///p/shared/s.ws", "datatype S\n");
  const cursiv::WorkspaceFolder former[] = {{"file:///p", "p"}};
  const cursiv::WorkspaceFolder given[] = {{"file:///q", "q"}};
  manager.initializeWorkspace(former, cursiv::kNoCancel);
  manager.initializeWorkspace(given, cursiv::kNoCancel);
  CHECK(world.shared.documents->hasDocument("file:///p/shared/s.ws"));
  CHECK(!world.shared.documents->hasDocument("file:///p/a.ws"));
  manager.initializeWorkspace({}, cursiv::kNoCancel);
  CHECK(!world.shared.documents->hasDocument("file:///p/shared/s.ws"));
}

// What a former folder shares with a given one stays only if the scan of that
// one reaches it. A folder still given loses nothing.
void a_former_folder_goes_with_what_the_others_exclude() {
  const World world;
  world.disk.addFile("file:///p/use.ws", "entity E { f : S }\n");
  world.disk.addFile("file:///p/lib/l.ws", "datatype L\n");
  world.disk.addFile("file:///p/out/s.ws", "datatype S\n");
  auto& manager = *world.shared.workspaceManager;
  const cursiv::WorkspaceFolder former[] = {
      {"file:///p", "p"}, {"file:///p/lib", "lib"}, {"file:///p/out", "out"}};
  manager.initializeWorkspace(former, cursiv::kNoCancel);
  const cursiv::Documents& store = *world.shared.documents;
  CHECK(!store.getDocument("file:///p/use.ws")->hasLinkingErrors());

  manager.initializeWorkspace({former, 1}, cursiv::kNoCancel);
  CHECK(store.hasDocument("file:///p/lib/l.ws"));
  CHECK(!store.hasDocument("file:///p/out/s.ws"));
  CHECK(store.getDocument("file:///p/use.ws")->hasLinkingErrors());

  world.add("file:///p/out/s.ws", "datatype S\n");
  manager.initializeWorkspace({former, 1}, cursiv::kNoCancel);
  CHECK(store.hasDocument("file:///p/out/s.ws"));
}

void the_scan_relinks_an_open_document_built_before_startup() {
  const World world;
  auto* document =
      world.built("file:///w/open.ws", "entity E { f : Library }\n");
  document->isOpen = true;
  CHECK(document->hasLinkingErrors());
  CHECK(!document->diagnostics.empty());
  const auto* root = document->parseResult.value;
  const auto revision = document->buildRevision;

  world.disk.addFile("file:///w/library.ws", "datatype Library\n");
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) { world.scan(token); });
  CHECK(!document->hasLinkingErrors());
  CHECK(document->diagnostics.empty());
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
  CHECK(document->parseResult.value == root);
  CHECK(document->buildRevision == revision);
}

// A later scan is an update: it asks what an update asks.
void a_later_scan_updates_existing_links_with_the_update_options() {
  const World world;
  world.disk.addFile("file:///w/b.ws", "datatype Same");
  world.disk.addFile("file:///w/use.ws", "entity E { f : Same }");
  world.scan();
  const auto use = world.shared.documents->getDocument("file:///w/use.ws");
  const auto* root = use->parseResult.value;
  const auto revision = use->buildRevision;
  const auto target = [&] {
    const auto* declaring = target_document(*use);
    return declaring == nullptr ? std::string{} : declaring->uri;
  };
  CHECK(target() == "file:///w/b.ws");
  world.disk.addFile("file:///w/a.ws", "datatype Same");
  world.shared.documentBuilder->updateBuildOptions() = {false, {}};
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) { world.scan(token); });
  CHECK(target() == "file:///w/a.ws");
  CHECK(use->parseResult.value == root);
  CHECK(use->buildRevision == revision);
  CHECK(use->state.load() == cursiv::DocumentState::IndexedReferences);
}

// A later scan builds the texts it loaded: no file is read twice, and a
// document of the hook wins over the file with its URI. Both are told.
void a_later_scan_reads_each_new_file_once() {
  struct Files final : cursiv::MemoryFileSystemProvider {
    mutable std::atomic<int> reads{0};
    std::string readFile(std::string_view uri) const override {
      ++reads;
      return MemoryFileSystemProvider::readFile(uri);
    }
  };
  struct Library final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;

   protected:
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder> folders,
        cursiv::FunctionRef<void(std::string_view, std::string)> add) override {
      if (!folders.empty()) add("file:///w/lib.ws", "datatype Library\n");
    }
  };
  World world;
  auto& files = install<Files>(world.shared.fileSystemProvider);
  auto& manager = install<Library>(world.shared.workspaceManager, world.shared);
  files.addFile("file:///w/lib.ws", "datatype Saved\n");
  files.addFile("file:///w/use.ws", "entity E { f : Library }\n");
  manager.initializeWorkspace({}, cursiv::kNoCancel);
  std::set<std::string> changed;
  const support::Listening listening(*world.shared.documentBuilder,
                                     {.update = [&](auto come, auto) {
                                       changed.insert(come.begin(), come.end());
                                     }});
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) { world.scan(token); });

  CHECK(files.reads == 1);
  CHECK((changed ==
         std::set<std::string>{"file:///w/lib.ws", "file:///w/use.ws"}));
  const cursiv::Documents& store = *world.shared.documents;
  const auto library = store.getDocument("file:///w/lib.ws");
  const auto use = store.getDocument("file:///w/use.ws");
  CHECK(library->textDocument().getText() == "datatype Library\n");
  CHECK(library->state.load() == cursiv::DocumentState::Validated);
  CHECK(use->state.load() == cursiv::DocumentState::Validated);
  CHECK(!use->hasLinkingErrors());
}

// A file a later scan cannot read is said and left out: the next one reads it.
void a_later_scan_leaves_out_what_it_cannot_read() {
  World world;
  const auto& log = support::capture_observations(world.shared);
  world.disk.addFile("file:///w/b.ws", "datatype B\n");
  world.scan();
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  world.disk.refused = "file:///w/a.ws";
  world.scan();
  CHECK(log.seen.size() == 1 &&
        log.seen[0].code ==
            cursiv::ObservationCode::WorkspaceDocumentReadFailed &&
        log.seen[0].uri == "file:///w/a.ws");
  CHECK(!world.shared.documents->hasDocument("file:///w/a.ws"));

  world.disk.refused.clear();
  world.scan();
  const auto a = world.shared.documents->getDocument("file:///w/a.ws");
  CHECK(a != nullptr && a->textDocument().getText() == "datatype A\n");
  CHECK(a != nullptr && a->state.load() == cursiv::DocumentState::Validated);
}

// A later scan is one update, which tells the files that come and the closed
// ones that leave: a name that moved between them is never missing.
void a_later_scan_tells_what_comes_and_what_leaves() {
  const World world;
  world.disk.addFile("file:///w/use.ws", "entity E { f : Moved }\n");
  world.disk.addFile("file:///old/moved.ws", "datatype Moved\n");
  world.disk.addFile("file:///old/open.ws", "datatype Open\n");
  world.disk.addFile("file:///old/in/kept.ws", "datatype Kept\n");
  world.disk.addFile("file:///new/moved.ws", "datatype Moved\n");
  auto& manager = *world.shared.workspaceManager;
  const std::vector<cursiv::WorkspaceFolder> before{{"file:///w", "w"},
                                                    {"file:///old", "old"}};
  manager.initializeWorkspace(before, cursiv::kNoCancel);
  const cursiv::Documents& store = *world.shared.documents;
  store.getDocument("file:///old/open.ws")->isOpen = true;

  std::vector<std::string> changed;
  std::vector<std::string> deleted;
  int updates = 0;
  const support::Listening listening(*world.shared.documentBuilder,
                                     {.update = [&](auto come, auto gone) {
                                       ++updates;
                                       changed.assign(come.begin(), come.end());
                                       deleted.assign(gone.begin(), gone.end());
                                     }});
  const std::vector<cursiv::WorkspaceFolder> after{
      {"file:///w", "w"}, {"file:///old/in", "in"}, {"file:///new", "new"}};
  manager.initializeWorkspace(after, cursiv::kNoCancel);
  CHECK(updates == 1);
  CHECK(changed == std::vector<std::string>{"file:///new/moved.ws"});
  CHECK(deleted == std::vector<std::string>{"file:///old/moved.ws"});
  CHECK(!store.hasDocument("file:///old/moved.ws"));
  CHECK(store.hasDocument("file:///old/open.ws"));
  CHECK(store.hasDocument("file:///old/in/kept.ws"));
  const auto use = store.getDocument("file:///w/use.ws");
  CHECK(!use->hasLinkingErrors());
  const auto* declaring = target_document(*use);
  CHECK(declaring != nullptr && declaring->uri == "file:///new/moved.ws");
}

// The option set before the first scan governs the first build: a broken
// reference publishes nothing when the scan was asked not to validate.
void the_initial_options_govern_the_first_build() {
  const World world;
  world.disk.addFile("file:///w/a.ws", "entity E { f : Missing }\n");
  world.shared.workspaceManager->initialBuildOptions() = {false, {}};
  world.scan();

  const auto a = world.shared.documents->getDocument("file:///w/a.ws");
  CHECK(a != nullptr);
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(a->diagnostics.empty());  // asked for none, published none
}

// A cancelled scan still loads its files and records its options: the next
// build finishes it as asked.
void the_build_after_a_cancelled_scan_keeps_the_initial_options() {
  const World world;
  world.disk.addFile("file:///w/a.ws", "entity E { f : Missing }\n");
  world.shared.workspaceManager->initialBuildOptions() = {false, {}};
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken&) { world.scan(stopped_token()); });
  const auto a = world.shared.documents->getDocument("file:///w/a.ws");
  CHECK(a != nullptr);
  CHECK(a->state.load() < cursiv::DocumentState::IndexedReferences);

  world.shared.documentBuilder->update({}, {}, cursiv::kNoCancel);
  CHECK(a->state.load() == cursiv::DocumentState::IndexedReferences);
  CHECK(a->diagnostics.empty());
}

// The first scan asks what an update asks, so a keystroke gives its
// diagnostics again: neither runs a slow check unasked.
void the_scan_asks_what_an_update_asks() {
  const World world;
  add_slow_check(*world.ws);
  world.disk.addFile("file:///w/a.ws", "datatype A\n");
  world.scan();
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

// A stop asked while a folder is filtered ends the scan at the next entry.
void a_stop_during_the_filter_ends_the_scan() {
  struct Stopping final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
    mutable cursiv::CancellationTokenSource stop;
    mutable int asked = 0;
    bool shouldIncludeEntry(
        const cursiv::FileSystemNode& entry) const override {
      ++asked;
      stop.request_stop();
      return DefaultWorkspaceManager::shouldIncludeEntry(entry);
    }
  };
  World world;
  auto& manager =
      install<Stopping>(world.shared.workspaceManager, world.shared);
  for (const char* const name : {"a", "b", "c"})
    world.disk.addFile("file:///w/" + std::string(name) + ".ws", "");
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)manager.searchFolder("file:///w", manager.stop.get_token());
  }));
  CHECK(manager.asked == 1);
}

// The folders of a level are listed on the pool, and their files come in the
// order of the folders, whichever is listed first.
void the_scan_lists_the_folders_of_a_level_on_the_pool() {
  struct Together final : RefusingFiles {
    mutable Meeting meeting;
    std::vector<cursiv::FileSystemNode> readDirectory(
        std::string_view uri) const override {
      if (uri == "file:///w/a") meeting.join();
      auto entries = RefusingFiles::readDirectory(uri);
      if (uri == "file:///w/b") meeting.join();
      return entries;
    }
  };
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  const auto& log = support::capture_observations(world.shared);
  auto& disk = install<Together>(world.shared.fileSystemProvider);
  disk.refused = "file:///w/c";
  disk.addFile("file:///w/a/1.ws", "");
  disk.addFile("file:///w/b/2.ws", "");
  disk.addFile("file:///w/c/3.ws", "");

  CHECK(world.shared.workspaceManager->searchFolder("file:///w",
                                                    cursiv::kNoCancel) ==
        std::vector<std::string>{"file:///w/a/1.ws", "file:///w/b/2.ws"});
  CHECK(disk.meeting.overlapped);
  CHECK(log.seen.size() == 1 && log.seen[0].uri == "file:///w/c");
}

// A folder's files are read and parsed on the pool, and still enter the store
// in the order of the walk: the ids a scan reading them one by one gives.
void the_scan_parses_a_folder_on_the_pool() {
  struct Together final : cursiv::DefaultDocumentFactory {
    using DefaultDocumentFactory::DefaultDocumentFactory;
    mutable Meeting meeting;

   protected:
    void parse(cursiv::Document& document, const cursiv::CoreServices& services,
               const cursiv::CancellationToken& token) const override {
      meeting.join();
      DefaultDocumentFactory::parse(document, services, token);
    }
  };
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  const auto& factory =
      install<Together>(world.shared.documentFactory, world.shared);
  world.disk.addFile("file:///w/b.ws", "datatype B\n");
  world.disk.addFile("file:///w/a.ws", "entity A { f : C }\n");
  world.disk.addFile("file:///w/sub/c.ws", "datatype C\n");
  world.scan();

  CHECK(factory.meeting.calls == 3);
  CHECK(factory.meeting.overlapped);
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
  using support::reaches;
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
  world.disk.addFile("file:///w/a.ws", "entity A { f : B }");
  world.disk.addFile("file:///w/b.ws", "broken");
  world.disk.addFile("file:///w/c.ws", "datatype C");
  world.scan();
  auto& builder = *world.shared.documentBuilder;
  const auto& store = *world.shared.documents;
  const auto a = store.getDocument("file:///w/a.ws");
  const auto b = store.getDocument("file:///w/b.ws");
  const auto c = store.getDocument("file:///w/c.ws");
  CHECK(a && b && c);
  if (!a || !b || !c) return;
  CHECK(world.shared.workspaceManager->isReady());
  CHECK(reaches(world.shared, Validated));
  CHECK(reaches(world.shared, c->uri, Validated));
  CHECK(reaches(world.shared, a->uri, Validated));
  CHECK(a->hasLinkingErrors());

  const auto failed = [&] {
    CHECK(b->buildFailed && b->state == Changed && !b->hasAst());
    CHECK(b->textDocument().getText() == "broken");
    CHECK(!reaches(world.shared, b->uri, Parsed));
    CHECK(b->diagnostics.size() == 1);
    if (!b->diagnostics.empty()) {
      CHECK(b->diagnostics[0].code == "language-service-error");
      CHECK(b->diagnostics[0].message == "Parsing failed: test parser");
    }
  };
  failed();
  const std::string_view changed[] = {b->uri};
  world.disk.addFile(b->uri, "datatype B");
  builder.update(changed, {}, cursiv::kNoCancel);
  CHECK(reaches(world.shared, b->uri, Validated));
  CHECK(!b->buildFailed && b->diagnostics.empty());
  CHECK(!a->hasLinkingErrors());
  world.disk.addFile(b->uri, "broken");
  builder.update(changed, {}, cursiv::kNoCancel);
  failed();
  CHECK(a->hasLinkingErrors());
  CHECK(c->state == Validated && c->diagnostics.empty());

  world.disk.addFile(b->uri, "exhausted");
  CHECK(support::throws<std::bad_alloc>(
      [&] { builder.update(changed, {}, cursiv::kNoCancel); }));
  CHECK(!b->buildFailed && b->diagnostics.empty());
  CHECK(!reaches(world.shared, Validated));
}

}  // namespace

int main() {
  the_scan_builds_what_the_folders_hold();
  the_scan_keeps_a_held_library_document();
  a_refused_root_is_said_and_the_others_are_read();
  a_refused_subfolder_is_said_and_stepped_over();
  an_unreadable_file_is_said_and_the_others_are_read();
  a_changed_folder_no_update_can_list_is_a_folder();
  a_folder_update_obeys_the_scan_read_policy();
  a_scan_relinks_what_is_broken_with_its_scopes_kept();
  the_filter_keeps_what_a_language_claims();
  an_upper_case_scheme_names_the_same_file();
  an_entry_outside_the_root_of_its_folder_is_not_included();
  an_unclaimed_file_kept_by_a_custom_filter_is_skipped();
  additional_documents_load_even_without_folders();
  a_document_read_from_another_root_goes_with_its_folder();
  a_former_folder_goes_with_what_the_others_exclude();
  the_scan_relinks_an_open_document_built_before_startup();
  a_later_scan_updates_existing_links_with_the_update_options();
  a_later_scan_reads_each_new_file_once();
  a_later_scan_leaves_out_what_it_cannot_read();
  a_later_scan_tells_what_comes_and_what_leaves();
  the_initial_options_govern_the_first_build();
  the_build_after_a_cancelled_scan_keeps_the_initial_options();
  the_scan_asks_what_an_update_asks();
  ready_resolves_when_the_scan_throws();
  a_stop_during_the_filter_ends_the_scan();
  the_scan_lists_the_folders_of_a_level_on_the_pool();
  the_scan_parses_a_folder_on_the_pool();
  a_parser_failure_is_local_to_its_document();
  return cursiv::test::report("DefaultWorkspaceManager_test");
}
