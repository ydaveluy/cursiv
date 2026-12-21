#include <lsp/connection.h>
#include <lsp/io/stream.h>
#include <lsp/json/json.h>
#include <lsp/jsonrpc/jsonrpc.h>
#include <lsp/types.h>

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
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
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/actions/CodeLensProvider.hpp"
#include "cursiv/completion/CompletionContext.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/completion/CompletionProviderOptions.hpp"
#include "cursiv/completion/DefaultCompletionProvider.hpp"
#include "cursiv/content/DefaultTextDocumentContentProvider.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/runtime/DefaultLanguageServer.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/runtime/LanguageServerMain.hpp"
#include "cursiv/runtime/LanguageServerRuntime.hpp"
#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"
#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/services/AbstractExecuteCommandHandler.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/DefaultConfigurationProvider.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/DefaultIndexManager.hpp"
#include "cursiv/workspace/DefaultNotebookDocuments.hpp"
#include "cursiv/workspace/DefaultWorkspaceLock.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentSaveHandler.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileOperationHandler.hpp"
#include "cursiv/workspace/LocalFileSystemProvider.hpp"
#include "cursiv/workspace/LspDocumentBuilder.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"
#include "doc/generated/DocG/Module.hpp"
#include "lsp/types.h"
#include "lsp/uri.h"
#include "support/Editor.hpp"
#include "support/OffersEveryKeyword.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/generated/Workspace/Module.hpp"

#ifndef __wasi__
#include <unistd.h>
#endif

// Fails one allocation on the calling thread, after `after` others. Where the
// global allocator is not this file's, nothing fails.
namespace {
thread_local int refuseAfter = -1;
thread_local bool refusedOne = false;
void refuse_allocation(int after) {
  refusedOne = false;
  refuseAfter = after;
}
// Whether the requested failure happened; the request is cleared either way.
bool refusal_made() {
  refuseAfter = -1;
  return refusedOne;
}
}  // namespace

#ifdef CURSIV_TEST_REFUSES_ALLOCATIONS
void* operator new(std::size_t size) {
  if (refuseAfter >= 0 && refuseAfter-- == 0) {
    refusedOne = true;
    throw std::bad_alloc();
  }
  if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
// The `nothrow` forms call the throwing one, as the standard library's do, so
// `delete` frees only memory this file allocated.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  try {
    return ::operator new(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  return ::operator new(size, std::nothrow);
}
void operator delete(void* p) noexcept {
  if (p != nullptr) std::free(p);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
#endif

// The language server without a transport: a recording client keeps what it
// is sent.
namespace language_server {

namespace {

constexpr std::string_view kUri = "file:///w/a.ws";
// A reference to an undeclared type: the document parses, so its diagnostic
// comes from validation, not from the parser's recovery.
constexpr std::string_view kBroken = "entity A { x : Missing }\n";
constexpr std::string_view kRepaired =
    "datatype Missing\nentity A { x : Missing }\n";

// Count reads and record write modes under the default locking rules.
struct RecordingLock final : cursiv::DefaultWorkspaceLock {
  std::vector<WriteMode> modes;
  std::atomic<int> reads{0};
  bool read(ReadAction action, const cursiv::CancellationToken& token,
            ReadPriority priority) override {
    ++reads;
    return DefaultWorkspaceLock::read(action, token, priority);
  }
  void write(WriteAction action, WriteMode mode) override {
    modes.push_back(mode);
    cursiv::DefaultWorkspaceLock::write(action, mode);
  }
};

// Keeps what it is sent, so the tests can read publications back.
struct RecordingClient final : cursiv::LanguageClient {
  std::vector<lsp::PublishDiagnosticsParams> published;
  std::vector<lsp::RegistrationParams> registered;
  std::vector<lsp::ShowMessageParams> shown;
  std::function<void(std::vector<lsp::LSPAny>)> configurationAnswer;
  // The next `failing` publications throw, as a failing transport would.
  int failing = 0;

  void publishDiagnostics(lsp::PublishDiagnosticsParams params) override {
    if (failing > 0) {
      --failing;
      throw std::runtime_error("publication refused");
    }
    published.push_back(std::move(params));
  }
  void registerCapability(lsp::RegistrationParams params) override {
    registered.push_back(std::move(params));
  }
  void showMessage(lsp::ShowMessageParams params) override {
    shown.push_back(std::move(params));
  }
  void configuration(
      lsp::ConfigurationParams,
      std::function<void(std::vector<lsp::LSPAny>)> then) override {
    configurationAnswer = std::move(then);
  }
};

// A language that claims two trigger characters and one commit character. The
// answer itself is empty: what is under test is the handshake, not the list.
struct TriggeringCompletion final : cursiv::CompletionProvider {
  [[nodiscard]] cursiv::CompletionProviderOptions completionOptions()
      const override {
    return {.triggerCharacters = {".", ":"}, .allCommitCharacters = {";"}};
  }

  [[nodiscard]] lsp::CompletionList getCompletion(
      const cursiv::Document&, const lsp::CompletionParams&,
      const cursiv::CancellationToken&) const override {
    return {};
  }
};

// Offers no keyword where the client asked on a trigger character: the
// request's context reaches the hooks.
struct QuietAfterTrigger final : cursiv::DefaultCompletionProvider {
  using DefaultCompletionProvider::DefaultCompletionProvider;

  [[nodiscard]] bool filterKeyword(const cursiv::CompletionContext& context,
                                   std::string_view keyword) const override {
    if (context.trigger.has_value() &&
        context.trigger->triggerKind ==
            lsp::CompletionTriggerKind::TriggerCharacter)
      return false;
    return DefaultCompletionProvider::filterKeyword(context, keyword);
  }
};

struct EchoCommands final : cursiv::AbstractExecuteCommandHandler {
 protected:
  void registerCommands(
      const cursiv::ExecuteCommandAcceptor& acceptor) const override {
    acceptor(
        "cursiv.echo",
        [](const lsp::LSPArray& arguments,
           const cursiv::CancellationToken&) -> std::optional<lsp::LSPAny> {
          if (arguments.empty()) return std::nullopt;
          return arguments.front();
        });
  }
};

// Declares only the two rename operations: `didRenameFiles` records its files,
// `willRenameFiles` returns an edit on the new URI.
struct RecordingFiles final : cursiv::FileOperationHandler {
  std::vector<lsp::FileRename> renamed;
  mutable cursiv::CancellationToken received;
  lsp::FileOperationOptions options;

  RecordingFiles() {
    lsp::FileOperationFilter filter;
    filter.pattern.glob = "**/*.ws";
    filter.scheme = "file";
    lsp::FileOperationRegistrationOptions registration;
    registration.filters.push_back(std::move(filter));
    options.didRename = registration;
    options.willRename = std::move(registration);
  }

  [[nodiscard]] const lsp::FileOperationOptions& fileOperationOptions()
      const noexcept override {
    return options;
  }

  void didRenameFiles(const lsp::RenameFilesParams& params) override {
    renamed = params.files;
  }

  std::optional<lsp::WorkspaceEdit> willRenameFiles(
      const lsp::RenameFilesParams& params,
      const cursiv::CancellationToken& token) const override {
    received = token;
    if (params.files.empty()) return std::nullopt;
    lsp::WorkspaceEdit edit;
    lsp::Map<lsp::DocumentUri, lsp::Array<lsp::TextEdit>> changes;
    changes[params.files.front().newUri].push_back(
        lsp::TextEdit{.range = {}, .newText = std::string("renamed")});
    edit.changes = std::move(changes);
    return edit;
  }
};

// Records the two save notifications, and asks for a final line break before
// a save: the edit is measured on the document the request names.
struct RecordingSaves final : cursiv::DocumentSaveHandler {
  cursiv::DocumentSaveOptions options;
  std::vector<lsp::TextDocumentSaveReasonEnum> willSaved;
  std::vector<std::string> saved;

  [[nodiscard]] cursiv::DocumentSaveOptions saveOptions()
      const noexcept override {
    return options;
  }
  void willSaveDocument(
      const lsp::WillSaveTextDocumentParams& params) override {
    willSaved.push_back(params.reason);
  }
  void didSaveDocument(const lsp::DidSaveTextDocumentParams& params) override {
    saved.push_back(params.textDocument.uri.toString());
  }
  [[nodiscard]] std::vector<lsp::TextEdit> willSaveDocumentWaitUntil(
      const cursiv::Document& document, const lsp::WillSaveTextDocumentParams&,
      const cursiv::CancellationToken&) const override {
    const std::string_view text = document.textDocument().getText();
    if (text.ends_with('\n')) return {};
    const lsp::Position end = cursiv::toLsp(document.textDocument().positionAt(
        static_cast<cursiv::TextOffset>(text.size()), cursiv::kNoCancel));
    return {lsp::TextEdit{.range = {end, end}, .newText = "\n"}};
  }
};

// Records notebook saves after the base updates its state.
struct RecordingNotebooks final : cursiv::DefaultNotebookDocuments {
  using DefaultNotebookDocuments::DefaultNotebookDocuments;
  std::vector<std::string> saved;

  void didSave(const lsp::DidSaveNotebookDocumentParams& params) override {
    DefaultNotebookDocuments::didSave(params);
    saved.push_back(params.notebookDocument.uri.toString());
  }
};

// The default services installed as a host would, on the workspace language,
// whose references give linking diagnostics and find-references answers.
struct World {
  cursiv::SharedLspServices shared;
  cursiv::LspServices* ws = nullptr;
  RecordingClient* client = nullptr;
  cursiv::MemoryFileSystemProvider* disk = nullptr;
  RecordingLock* lock = nullptr;

  // `disk`: the files the scan finds, and what a closed tab falls back to.
  explicit World(bool withDisk = false) {
    if (withDisk) {
      auto memory = std::make_unique<cursiv::MemoryFileSystemProvider>();
      disk = memory.get();
      shared.fileSystemProvider = std::move(memory);
    }
    auto recordingLock = std::make_unique<RecordingLock>();
    lock = recordingLock.get();
    shared.workspaceLock = std::move(recordingLock);
    cursiv::installDefaultSharedLspServices(shared);
    ws = &support::add_workspace<cursiv::LspServices>(shared);
    auto recording = std::make_unique<RecordingClient>();
    client = recording.get();
    shared.languageClient = std::move(recording);
  }

  [[nodiscard]] cursiv::LanguageServer& server() const {
    return *shared.languageServer;
  }

  // The handshake and its acknowledgement: the first subscribes the server
  // to the builder, the second scans the folders the params carried.
  lsp::InitializeResult handshake(
      const lsp::InitializeParams& params = {}) const {
    lsp::InitializeResult result = server().initialize(params);
    server().initialized();
    return result;
  }

  void open(std::string_view text) const {
    support::open(server(), kUri, "workspace", text);
  }

  void change(int version, std::string_view text) const {
    support::change(server(), kUri, version, text);
  }

  void close(std::string_view uri = kUri) const {
    lsp::DidCloseTextDocumentParams params;
    params.textDocument.uri = lsp::Uri::parse(std::string(uri));
    server().didClose(params);
  }

  [[nodiscard]] lsp::InitializeParams folderParams() const {
    lsp::InitializeParams params;
    lsp::Array<lsp::WorkspaceFolder> folders;
    folders.push_back(
        lsp::WorkspaceFolder{.uri = lsp::Uri::parse("file:///w"), .name = "w"});
    params.workspaceFolders = std::move(folders);
    return params;
  }
};

// The last publication about `uri`, if any.
const lsp::PublishDiagnosticsParams* lastSnapshotOf(const RecordingClient& of,
                                                    std::string_view uri) {
  for (auto it = of.published.rbegin(); it != of.published.rend(); ++it)
    if (it->uri.toString() == uri) return &*it;
  return nullptr;
}

// The last publication, for tests that open a single document.
const lsp::PublishDiagnosticsParams* lastSnapshot(const RecordingClient& of) {
  return of.published.empty() ? nullptr : &of.published.back();
}

void the_installed_defaults_leave_no_slot_missing() {
  const World world;
  CHECK(world.shared.firstMissingService().empty());
  CHECK(world.ws->firstMissingService().empty());
}

// The handshake announces only what is installed; an absent capability means
// unsupported.
void the_handshake_promises_only_what_is_installed() {
  const World world;
  const lsp::InitializeResult result = world.handshake();

  CHECK(result.capabilities.documentSymbolProvider.has_value());
  CHECK(result.capabilities.definitionProvider.has_value());
  CHECK(result.capabilities.referencesProvider.has_value());
  CHECK(result.capabilities.workspaceSymbolProvider.has_value());
  CHECK(result.capabilities.renameProvider.has_value());
  // Completion is announced with no trigger character: only an explicit
  // request opens the list.
  CHECK(result.capabilities.completionProvider.has_value());
  CHECK(result.capabilities.completionProvider.has_value() &&
        !result.capabilities.completionProvider->triggerCharacters.has_value());

  // Optional services the defaults leave empty are not announced.
  CHECK(!result.capabilities.declarationProvider.has_value());
  CHECK(!result.capabilities.implementationProvider.has_value());
  CHECK(!result.capabilities.typeDefinitionProvider.has_value());
  CHECK(!result.capabilities.callHierarchyProvider.has_value());
  CHECK(!result.capabilities.typeHierarchyProvider.has_value());
  // No semantic tokens unless a language installs them.
  CHECK(!result.capabilities.semanticTokensProvider.has_value());
  CHECK(!result.capabilities.signatureHelpProvider.has_value());
  CHECK(!result.capabilities.inlayHintProvider.has_value());
  CHECK(!result.capabilities.documentLinkProvider.has_value());
  CHECK(!result.capabilities.codeLensProvider.has_value());
  CHECK(!result.capabilities.executeCommandProvider.has_value());
  CHECK(!result.capabilities.documentFormattingProvider.has_value());
  // `workspace` is announced for the folders, without file operations.
  CHECK(result.capabilities.workspace.has_value());
  CHECK(!result.capabilities.workspace->fileOperations.has_value());
  // Saves and notebooks are received of only through a handler.
  const auto* const sync = result.capabilities.textDocumentSync.has_value()
                               ? std::get_if<lsp::TextDocumentSyncOptions>(
                                     &*result.capabilities.textDocumentSync)
                               : nullptr;
  CHECK(sync != nullptr && !sync->willSave.has_value() &&
        !sync->willSaveWaitUntil.has_value() && !sync->save.has_value());
  CHECK(!result.capabilities.notebookDocumentSync.has_value());
}

// The announced semantic token options, or null.
[[nodiscard]] const lsp::SemanticTokensOptions* colour_options(
    const lsp::InitializeResult& result) {
  const auto& announced = result.capabilities.semanticTokensProvider;
  return announced.has_value()
             ? std::get_if<lsp::SemanticTokensOptions>(&*announced)
             : nullptr;
}

[[nodiscard]] bool announces_delta(const lsp::SemanticTokensOptions& options) {
  const auto* const full =
      options.full.has_value()
          ? std::get_if<lsp::SemanticTokensFullDelta>(&*options.full)
          : nullptr;
  return full != nullptr && full->delta.value_or(false);
}

// The grammar's colours with a legend of their own, the protocol's types
// with `extra` appended, and `delta` as asked.
struct LegendColours final : cursiv::GrammarSemanticTokenProvider {
  LegendColours(const cursiv::CoreServices& core,
                std::vector<std::string_view> extra, bool delta)
      : GrammarSemanticTokenProvider(core),
        _types(cursiv::kSemanticTokenTypes.begin(),
               cursiv::kSemanticTokenTypes.end()),
        _delta(delta) {
    _types.insert(_types.end(), extra.begin(), extra.end());
  }

  [[nodiscard]] std::span<const std::string_view> tokenTypes() const override {
    return _types;
  }

  [[nodiscard]] lsp::SemanticTokensOptions semanticTokensOptions()
      const override {
    lsp::SemanticTokensOptions options =
        GrammarSemanticTokenProvider::semanticTokensOptions();
    lsp::SemanticTokensFullDelta full;
    full.delta = _delta;
    options.full = std::move(full);
    return options;
  }

 private:
  std::vector<std::string_view> _types;
  bool _delta;
};

// A second language of the workspace grammar, coloured by `colours`.
void add_coloured_language(
    World& world, std::string id,
    std::function<std::unique_ptr<const cursiv::SemanticTokenProvider>(
        const cursiv::LspServices&)>
        colours) {
  (void)support::add_language<cursiv::LspServices>(
      world.shared, {id, {"." + id}, {}},
      ws::generated::Workspace::createParser(),
      ws::generated::Workspace::createAstReflection(),
      [&](cursiv::LspServices& second) {
        second.semanticTokenProvider = colours(second);
      });
}

// A language that asks for colours has them announced, with what reads them:
// the protocol's own legend, `full` and `range`, and no `delta`.
void the_handshake_announces_the_colours_a_language_installs() {
  World world;
  world.ws->semanticTokenProvider =
      std::make_unique<const cursiv::GrammarSemanticTokenProvider>(*world.ws);
  const lsp::InitializeResult result = world.handshake();
  const lsp::SemanticTokensOptions* const options = colour_options(result);
  CHECK(options != nullptr);
  if (options == nullptr) return;
  CHECK(std::ranges::equal(options->legend.tokenTypes,
                           cursiv::kSemanticTokenTypes));
  CHECK(std::ranges::equal(options->legend.tokenModifiers,
                           cursiv::kSemanticTokenModifiers));
  CHECK(options->full.has_value() && !announces_delta(*options));
  CHECK(options->range.has_value());
}

// The session announces one legend, the languages' legends merged index by
// index, a type one language adds included. `delta` is announced only when
// every language supports it.
void the_colour_legends_merge_over_the_languages() {
  for (const bool delta : {false, true}) {
    World world;
    world.ws->semanticTokenProvider = std::make_unique<const LegendColours>(
        *world.ws, std::vector<std::string_view>{}, true);
    add_coloured_language(world, "second", [&](const cursiv::LspServices& l) {
      return std::make_unique<const LegendColours>(
          l, std::vector<std::string_view>{"label"}, delta);
    });
    const lsp::InitializeResult result = world.handshake();
    const lsp::SemanticTokensOptions* const options = colour_options(result);
    CHECK(options != nullptr);
    if (options == nullptr) continue;
    CHECK(options->legend.tokenTypes.size() ==
              cursiv::kSemanticTokenTypes.size() + 1 &&
          options->legend.tokenTypes.back() == "label");
    CHECK(announces_delta(*options) == delta);
  }

  // Two names at one index cannot share the session's legend.
  World world;
  world.ws->semanticTokenProvider = std::make_unique<const LegendColours>(
      *world.ws, std::vector<std::string_view>{"label"}, false);
  add_coloured_language(world, "second", [](const cursiv::LspServices& l) {
    return std::make_unique<const LegendColours>(
        l, std::vector<std::string_view>{"tag"}, false);
  });
  CHECK(support::throws<std::invalid_argument>(
      [&] { (void)world.server().initialize({}); }));
}

// The provider's characters reach the client as they are: the client reopens
// the list only on an announced character.
void the_completion_triggers_are_the_providers_own() {
  World world;
  world.ws->completionProvider = std::make_unique<TriggeringCompletion>();

  const lsp::InitializeResult result = world.handshake();
  CHECK(result.capabilities.completionProvider.has_value());
  const lsp::CompletionOptions& announced =
      *result.capabilities.completionProvider;
  CHECK(announced.triggerCharacters.has_value() &&
        announced.triggerCharacters->size() == 2);
  CHECK(announced.allCommitCharacters.has_value() &&
        announced.allCommitCharacters->size() == 1 &&
        announced.allCommitCharacters->front() == ";");
  // Completion resolve is never announced: no provider supports it.
  CHECK(!announced.resolveProvider.has_value());
}

// A list asked on a trigger character differs from one asked by hand, and the
// hooks can tell them apart.
void the_completion_context_reaches_the_hooks() {
  World world;
  world.ws->completionProvider = std::make_unique<QuietAfterTrigger>(*world.ws);
  (void)world.handshake();
  world.open("");
  lsp::CompletionParams query;
  query.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  CHECK(support::offers(world.server().completion(query, cursiv::kNoCancel),
                        "entity"));

  lsp::CompletionContext invoked;
  invoked.triggerKind =
      lsp::CompletionTriggerKindEnum(lsp::CompletionTriggerKind::Invoked);
  query.context = invoked;
  CHECK(support::offers(world.server().completion(query, cursiv::kNoCancel),
                        "entity"));

  lsp::CompletionContext typed;
  typed.triggerKind = lsp::CompletionTriggerKindEnum(
      lsp::CompletionTriggerKind::TriggerCharacter);
  typed.triggerCharacter = std::string(".");
  query.context = std::move(typed);
  CHECK(!support::offers(world.server().completion(query, cursiv::kNoCancel),
                         "entity"));
}

// Names each candidate by the document that declares it.
struct WhereDeclared final : cursiv::DefaultCompletionProvider {
  using DefaultCompletionProvider::DefaultCompletionProvider;
  cursiv::CompletionValueItem createReferenceCompletionItem(
      const cursiv::AstNodeDescription& candidate,
      const cursiv::ReferenceInfo& reference,
      const cursiv::CompletionContext& context) const override {
    cursiv::CompletionValueItem item =
        DefaultCompletionProvider::createReferenceCompletionItem(
            candidate, reference, context);
    item.detail = std::string(
        services.lspShared.documents->getDocumentUri(candidate.documentId));
    return item;
  }
};

// Two declarations of one name each reach the item hook, which may tell them
// apart: the document's own, and another document's beyond it.
void each_declaration_of_a_name_reaches_the_item_hook() {
  World world;
  world.ws->completionProvider = std::make_unique<WhereDeclared>(*world.ws);
  (void)world.handshake();
  support::open(world.server(), "file:///w/b.ws", "workspace",
                "datatype Same\n");
  world.open("datatype Same\nentity E { x : Sa }\n");
  lsp::CompletionParams query;
  query.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  query.position = {.line = 1, .character = 17};
  std::vector<std::string> details;
  for (const lsp::CompletionItem& item :
       world.server().completion(query, cursiv::kNoCancel).items)
    if (item.label == "Same" && item.detail.has_value())
      details.push_back(*item.detail);
  std::ranges::sort(details);
  CHECK(details ==
        (std::vector<std::string>{"file:///w/a.ws", "file:///w/b.ws"}));
}

// The provider builds the edit the client declared it applies: both ranges
// where it chooses between inserting and replacing, the insert range alone
// otherwise. `x : Mi|ssing` offers `Missing` over the whole word.
void completion_edits_follow_insert_replace_support() {
  for (const std::optional<bool> support :
       {std::optional<bool>{}, std::optional<bool>{false},
        std::optional<bool>{true}}) {
    World world;
    lsp::InitializeParams params;
    if (support.has_value())
      params.capabilities.textDocument.emplace()
          .completion.emplace()
          .completionItem.emplace()
          .insertReplaceSupport = *support;
    (void)world.handshake(params);
    world.open(kRepaired);
    lsp::CompletionParams query;
    query.textDocument.uri = lsp::Uri::parse(kUri);
    query.position = {1, 17};
    const lsp::CompletionList list =
        world.server().completion(query, cursiv::kNoCancel);
    const auto at = std::ranges::find(list.items, std::string("Missing"),
                                      &lsp::CompletionItem::label);
    CHECK(at != list.items.end() && at->textEdit.has_value());
    if (at == list.items.end() || !at->textEdit.has_value()) continue;
    if (support.value_or(false)) {
      const auto* edit = std::get_if<lsp::InsertReplaceEdit>(&*at->textEdit);
      CHECK(edit != nullptr && edit->insert.start.character == 15 &&
            edit->insert.end.character == 17 &&
            edit->replace.end.character == 22);
    } else {
      const auto* edit = std::get_if<lsp::TextEdit>(&*at->textEdit);
      CHECK(edit != nullptr && edit->range.start.character == 15 &&
            edit->range.end.character == 17 && edit->newText == "Missing");
    }
  }
}

void hover_and_completion_follow_their_own_format_preferences() {
  using Formats = std::optional<lsp::Array<lsp::MarkupKindEnum>>;
  using enum lsp::MarkupKind;
  const lsp::MarkupKindEnum markdown(Markdown);
  const lsp::MarkupKindEnum plain(PlainText);
  const Formats none;
  const Formats plainOnly{{plain}};
  const Formats plainFirst{{plain, markdown}};
  const Formats markdownFirst{{markdown, plain}};
  const Formats markdownOnly{{markdown}};
  const Formats unknownFirst{
      {lsp::MarkupKindEnum(std::string("custom")), markdown}};
  struct Case {
    Formats hover;
    Formats completion;
    lsp::MarkupKind hoverKind;
    lsp::MarkupKind completionKind;
  };
  const Case cases[] = {{none, none, PlainText, PlainText},
                        {plainOnly, plainOnly, PlainText, PlainText},
                        {plainFirst, plainFirst, PlainText, PlainText},
                        {markdownFirst, markdownFirst, Markdown, Markdown},
                        {markdownOnly, none, Markdown, PlainText},
                        {none, markdownOnly, PlainText, Markdown},
                        {plainFirst, unknownFirst, PlainText, Markdown}};
  for (const Case& each : cases) {
    World world;
    lsp::InitializeParams params;
    auto& text = params.capabilities.textDocument.emplace();
    text.hover.emplace().contentFormat = each.hover;
    text.completion.emplace().completionItem.emplace().documentationFormat =
        each.completion;
    (void)world.handshake(params);
    world.open("");

    lsp::CompletionParams query;
    query.textDocument.uri = lsp::Uri::parse(kUri);
    query.position = {0, 0};
    const lsp::CompletionList list =
        world.server().completion(query, cursiv::kNoCancel);
    std::size_t documented = 0;
    for (const lsp::CompletionItem& item : list.items) {
      if (!item.documentation.has_value()) continue;
      const auto* doc = std::get_if<lsp::MarkupContent>(&*item.documentation);
      CHECK(doc != nullptr && doc->kind == each.completionKind &&
            !doc->value.empty());
      ++documented;
    }
    CHECK(documented != 0);

    world.change(2, "entity E {}");
    lsp::HoverParams hoverQuery;
    hoverQuery.textDocument.uri = lsp::Uri::parse(kUri);
    hoverQuery.position = {0, 1};
    const std::optional<lsp::Hover> hover =
        world.server().hover(hoverQuery, cursiv::kNoCancel);
    CHECK(hover.has_value());
    if (!hover.has_value()) continue;
    const auto* content = std::get_if<lsp::MarkupContent>(&hover->contents);
    CHECK(content != nullptr && content->kind == each.hoverKind &&
          content->value.starts_with("Declares an entity"));
  }
}

void virtual_content_waits_for_the_workspace_scan(bool withFolders) {
  struct DeferredWorkspace final : cursiv::DefaultWorkspaceManager {
    std::shared_future<void> loaded;
    DeferredWorkspace(cursiv::SharedCoreServices& shared,
                      std::shared_future<void> ready)
        : DefaultWorkspaceManager(shared), loaded(std::move(ready)) {}
    bool isReady() const noexcept override {
      return loaded.wait_for(std::chrono::seconds(0)) ==
             std::future_status::ready;
    }
    bool waitUntilReady(const cursiv::CancellationToken& token) const override {
      while (loaded.wait_for(std::chrono::milliseconds(1)) !=
             std::future_status::ready)
        if (token.stop_requested()) return false;
      return true;
    }
  };
  World world;
  std::promise<void> loaded;
  world.shared.workspaceManager = std::make_unique<DeferredWorkspace>(
      world.shared, loaded.get_future().share());
  struct Content final : cursiv::DefaultTextDocumentContentProvider {
    using DefaultTextDocumentContentProvider::
        DefaultTextDocumentContentProvider;
    cursiv::CancellationTokenSource request;
    std::optional<lsp::TextDocumentContentResult> provideTextDocumentContent(
        const lsp::TextDocumentContentParams& params,
        const cursiv::CancellationToken& token) const override {
      CHECK(token == request.get_token());
      return DefaultTextDocumentContentProvider::provideTextDocumentContent(
          params, token);
    }
  };
  auto provider = std::make_unique<Content>(
      world.shared, std::vector<std::string>{"builtin"});
  const auto token = provider->request.get_token();
  world.shared.textDocumentContentProvider = std::move(provider);
  (void)world.server().initialize(withFolders ? world.folderParams()
                                              : lsp::InitializeParams{});
  lsp::TextDocumentContentParams params;
  params.uri = lsp::Uri::parse("builtin:/library.ws");
  std::latch started(1);
  auto answer = std::async(std::launch::async, [&]() {
    started.count_down();
    return world.server().textDocumentContent(params, token);
  });
  started.wait();
  CHECK(answer.wait_for(std::chrono::milliseconds(30)) ==
        std::future_status::timeout);
  world.shared.workspaceLock->write([&](const cursiv::CancellationToken&) {
    world.shared.documents->addDocument(
        world.shared.documentFactory->fromString(
            "datatype Library", params.uri.toString(), cursiv::kNoCancel));
  });
  loaded.set_value();
  CHECK(answer.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
  const auto content = answer.get();
  CHECK(content.has_value() && content->text == "datatype Library");
}

// A library on a scheme the content provider serves has no file behind it:
// its text lives in the store. Closing its tab keeps it there, and the
// reference into it still resolves.
void a_closed_virtual_document_stays() {
  struct LibraryWorkspace final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;

   protected:
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder>,
        cursiv::FunctionRef<void(std::string_view, std::string)> add) override {
      add("builtin:/library.ws", "datatype Library\n");
    }
  };
  constexpr std::string_view kLibrary = "builtin:/library.ws";
  World world;
  world.shared.workspaceManager =
      std::make_unique<LibraryWorkspace>(world.shared);
  world.shared.textDocumentContentProvider =
      std::make_unique<cursiv::DefaultTextDocumentContentProvider>(
          world.shared, std::vector<std::string>{"builtin"});
  (void)world.handshake();
  world.open("entity A { x : Library }\n");
  support::open(world.server(), kLibrary, "workspace", "datatype Library\n");

  world.close(kLibrary);
  const auto library = world.shared.documents->getDocument(kLibrary);
  CHECK(library != nullptr && !library->isOpen);
  lsp::DefinitionParams definition;
  definition.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  definition.position = {0, 16};
  const auto links = world.server().definition(definition, cursiv::kNoCancel);
  CHECK(links.size() == 1 && links.front().targetUri.toString() == kLibrary);
  lsp::TextDocumentContentParams content;
  content.uri = lsp::Uri::parse(std::string(kLibrary));
  const auto text =
      world.server().textDocumentContent(content, cursiv::kNoCancel);
  CHECK(text.has_value() && text->text == "datatype Library\n");
}

// The server announces the file operations the handler declares, and sends
// those requests to it.
void the_file_operations_are_the_handlers_own() {
  World world;
  auto files = std::make_unique<RecordingFiles>();
  RecordingFiles* handler = files.get();
  world.shared.fileOperationHandler = std::move(files);

  const lsp::InitializeResult result = world.handshake();
  CHECK(result.capabilities.workspace.has_value());
  CHECK(result.capabilities.workspace->fileOperations.has_value());
  const lsp::FileOperationOptions& announced =
      *result.capabilities.workspace->fileOperations;
  CHECK(announced.didRename.has_value() && announced.willRename.has_value());
  CHECK(!announced.didCreate.has_value() && !announced.willCreate.has_value());
  CHECK(!announced.didDelete.has_value() && !announced.willDelete.has_value());
  CHECK(!announced.didRename->filters.empty() &&
        announced.didRename->filters.front().pattern.glob == "**/*.ws");

  lsp::RenameFilesParams params;
  params.files.push_back(
      lsp::FileRename{.oldUri = lsp::DocumentUri::parse(std::string(kUri)),
                      .newUri = lsp::DocumentUri::parse("file:///w/b.ws")});

  const cursiv::CancellationTokenSource source;
  const std::optional<lsp::WorkspaceEdit> edit =
      world.server().willRenameFiles(params, source.get_token());
  CHECK(handler->received == source.get_token());
  CHECK(edit.has_value() && edit->changes.has_value());
  CHECK(edit.has_value() && edit->changes.has_value() &&
        edit->changes->size() == 1);

  world.server().didRenameFiles(params);
  CHECK(handler->renamed.size() == 1);
  CHECK(!handler->renamed.empty() &&
        handler->renamed.front().newUri.toString() == "file:///w/b.ws");

  // Without a handler, file operation requests answer nothing rather than
  // fail.
  const World bare;
  CHECK(!bare.server().willRenameFiles(params, cursiv::kNoCancel).has_value());
  bare.server().didRenameFiles(params);
}

// The server announces the save notifications the handler names and sends
// each to it. The edits before a save are measured on the open document; an
// unopened document gets none.
void the_save_notifications_reach_the_handler() {
  World world;
  auto saves = std::make_unique<RecordingSaves>();
  RecordingSaves& handler = *saves;
  handler.options = {
      .willSave = true, .willSaveWaitUntil = true, .didSave = true};
  world.shared.documentSaveHandler = std::move(saves);
  const lsp::InitializeResult result = world.handshake();
  const auto* const sync = std::get_if<lsp::TextDocumentSyncOptions>(
      &*result.capabilities.textDocumentSync);
  CHECK(sync != nullptr && sync->willSave == true &&
        sync->willSaveWaitUntil == true && sync->save.has_value());

  world.open("datatype String");
  lsp::WillSaveTextDocumentParams will;
  will.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  will.reason =
      lsp::TextDocumentSaveReasonEnum(lsp::TextDocumentSaveReason::Manual);
  world.server().willSave(will);
  CHECK(handler.willSaved.size() == 1 &&
        handler.willSaved.front() == lsp::TextDocumentSaveReason::Manual);
  const std::vector<lsp::TextEdit> edits =
      world.server().willSaveWaitUntil(will, cursiv::kNoCancel);
  CHECK(edits.size() == 1 && edits.front().newText == "\n" &&
        edits.front().range.start.line == 0 &&
        edits.front().range.start.character == 15);
  lsp::WillSaveTextDocumentParams elsewhere = will;
  elsewhere.textDocument.uri = lsp::Uri::parse("file:///w/unopened.ws");
  CHECK(world.server().willSaveWaitUntil(elsewhere, cursiv::kNoCancel).empty());

  lsp::DidSaveTextDocumentParams did;
  did.textDocument.uri = will.textDocument.uri;
  world.server().didSave(did);
  CHECK(handler.saved == std::vector<std::string>{std::string(kUri)});

  // Only the notifications the options name are promised.
  World other;
  auto only = std::make_unique<RecordingSaves>();
  only->options = {.didSave = true};
  other.shared.documentSaveHandler = std::move(only);
  const lsp::InitializeResult announced = other.handshake();
  const auto* const saveOnly = std::get_if<lsp::TextDocumentSyncOptions>(
      &*announced.capabilities.textDocumentSync);
  CHECK(saveOnly != nullptr && saveOnly->save.has_value() &&
        !saveOnly->willSave.has_value() &&
        !saveOnly->willSaveWaitUntil.has_value());
}

[[nodiscard]] lsp::NotebookCell code_cell(std::string_view uri) {
  lsp::NotebookCell cell;
  cell.kind = lsp::NotebookCellKindEnum(lsp::NotebookCellKind::Code);
  cell.document = lsp::Uri::parse(std::string(uri));
  return cell;
}

[[nodiscard]] lsp::TextDocumentItem cell_text(std::string_view uri,
                                              std::string_view text) {
  lsp::TextDocumentItem item;
  item.uri = lsp::Uri::parse(std::string(uri));
  item.languageId = std::string("workspace");
  item.version = 1;
  item.text = std::string(text);
  return item;
}

// A notebook's cells are documents: opened with it, built and linked to each
// other, changed by its changes and closed with it, each notification in one
// write. The notebook's own state follows the client's.
void a_notebook_syncs_its_cells_as_documents() {
  constexpr std::string_view kNotebook = "file:///w/book.wsnb";
  constexpr std::string_view kFirst = "vscode-notebook-cell:/w/book.wsnb#a";
  constexpr std::string_view kSecond = "vscode-notebook-cell:/w/book.wsnb#b";
  constexpr std::string_view kThird = "vscode-notebook-cell:/w/book.wsnb#c";
  World world;
  lsp::NotebookDocumentSyncOptions options;
  lsp::NotebookDocumentFilterWithNotebook filter;
  filter.notebook = std::string("workspace-notebook");
  filter.cells =
      lsp::Array<lsp::NotebookCellLanguage>{{.language = "workspace"}};
  options.notebookSelector.emplace_back(std::move(filter));
  options.save = true;
  auto notebooks = std::make_unique<RecordingNotebooks>(options);
  RecordingNotebooks& model = *notebooks;
  world.shared.notebookDocuments = std::move(notebooks);
  const lsp::InitializeResult result = world.handshake();
  const auto* const announced =
      result.capabilities.notebookDocumentSync.has_value()
          ? std::get_if<lsp::NotebookDocumentSyncOptions>(
                &*result.capabilities.notebookDocumentSync)
          : nullptr;
  CHECK(announced != nullptr && announced->save == true &&
        announced->notebookSelector.size() == 1);
  const cursiv::Documents& documents = *world.shared.documents;
  const auto clean = [&](std::string_view uri) {
    const auto* const published = lastSnapshotOf(*world.client, uri);
    return published != nullptr && published->diagnostics.empty();
  };

  lsp::DidOpenNotebookDocumentParams open;
  open.notebookDocument.uri = lsp::Uri::parse(std::string(kNotebook));
  open.notebookDocument.notebookType = "workspace-notebook";
  open.notebookDocument.version = 1;
  open.notebookDocument.cells = {code_cell(kFirst), code_cell(kSecond)};
  open.cellTextDocuments = {
      cell_text(kFirst, "datatype String\n"),
      cell_text(kSecond, "entity Person {\n  name : String\n}\n")};
  const std::size_t writes = world.lock->modes.size();
  world.server().didOpenNotebookDocument(open);
  CHECK(world.lock->modes.size() == writes + 1);
  const std::shared_ptr<cursiv::Document> second =
      documents.getDocument(kSecond);
  CHECK(second != nullptr && second->isOpen && second->language == world.ws);
  CHECK(documents.getDocument(kFirst) != nullptr);
  CHECK(clean(kFirst) && clean(kSecond));
  const auto holder = model.findNotebookDocumentForCell(kSecond);
  CHECK(holder.has_value() && holder->uri.toString() == kNotebook);
  CHECK(model.getNotebookCell(kFirst).has_value());

  // The first cell replaced by a third, and the second edited to name what
  // the third declares.
  lsp::DidChangeNotebookDocumentParams change;
  change.notebookDocument.uri = open.notebookDocument.uri;
  change.notebookDocument.version = 2;
  lsp::NotebookDocumentCellChangeStructure structure;
  structure.array.start = 0;
  structure.array.deleteCount = 1;
  structure.array.cells = lsp::Array<lsp::NotebookCell>{code_cell(kThird)};
  structure.didOpen =
      lsp::Array<lsp::TextDocumentItem>{cell_text(kThird, "datatype Text\n")};
  structure.didClose = lsp::Array<lsp::TextDocumentIdentifier>{
      lsp::TextDocumentIdentifier{.uri = lsp::Uri::parse(std::string(kFirst))}};
  lsp::NotebookDocumentCellContentChanges edit;
  edit.document.uri = lsp::Uri::parse(std::string(kSecond));
  edit.document.version = 2;
  lsp::TextDocumentContentChangeWholeDocument whole;
  whole.text = "entity Person {\n  name : Text\n}\n";
  edit.changes.emplace_back(std::move(whole));
  lsp::NotebookDocumentCellChanges cells;
  cells.structure = std::move(structure);
  cells.textContent =
      lsp::Array<lsp::NotebookDocumentCellContentChanges>{std::move(edit)};
  change.change.cells = std::move(cells);
  world.server().didChangeNotebookDocument(change);
  CHECK(world.lock->modes.size() == writes + 2);
  CHECK(documents.getDocument(kFirst) == nullptr);
  CHECK(documents.getDocument(kThird) != nullptr);
  CHECK(second->textDocument().getText() ==
        "entity Person {\n  name : Text\n}\n");
  CHECK(clean(kSecond) && clean(kFirst));
  const auto changed = model.getNotebookDocument(kNotebook);
  CHECK(changed.has_value() && changed->version == 2 &&
        changed->cells.size() == 2 &&
        changed->cells.front().document.toString() == kThird);
  CHECK(!model.getNotebookCell(kFirst).has_value());

  // A metadata change moves no cell, yet still builds: as a document update,
  // it cancels the build in progress.
  lsp::DidChangeNotebookDocumentParams relabel;
  relabel.notebookDocument.uri = open.notebookDocument.uri;
  relabel.notebookDocument.version = 3;
  relabel.change.metadata = lsp::LSPObject{};
  world.server().didChangeNotebookDocument(relabel);
  CHECK(world.lock->modes.size() == writes + 3);
  const auto relabelled = model.getNotebookDocument(kNotebook);
  CHECK(relabelled.has_value() && relabelled->version == 3 &&
        relabelled->metadata.has_value() && relabelled->cells.size() == 2);

  support::change(world.server(), kThird, 5, "datatype Text\n");
  for (const int stale : {3, 2}) {
    change.notebookDocument.version = stale;
    world.server().didChangeNotebookDocument(change);
    const auto held = model.getNotebookDocument(kNotebook);
    const auto cell = documents.getDocument(kThird);
    CHECK(held && held->version == 3);
    CHECK(cell && cell->textDocument().version() == 5);
  }

  lsp::DidSaveNotebookDocumentParams save;
  save.notebookDocument.uri = open.notebookDocument.uri;
  world.server().didSaveNotebookDocument(save);
  CHECK(model.saved == std::vector<std::string>{std::string(kNotebook)});

  lsp::DidCloseNotebookDocumentParams close;
  close.notebookDocument.uri = open.notebookDocument.uri;
  close.cellTextDocuments = {
      lsp::TextDocumentIdentifier{.uri = lsp::Uri::parse(std::string(kThird))},
      lsp::TextDocumentIdentifier{.uri =
                                      lsp::Uri::parse(std::string(kSecond))}};
  const auto beforeClose = world.lock->modes.size();
  world.server().didCloseNotebookDocument(close);
  CHECK(world.lock->modes.size() == beforeClose + 1);
  CHECK(documents.getDocument(kSecond) == nullptr &&
        documents.getDocument(kThird) == nullptr);
  CHECK(!model.getNotebookDocument(kNotebook).has_value() &&
        !model.findNotebookDocumentForCell(kSecond).has_value());
  world.server().didChangeNotebookDocument(change);
  CHECK(documents.getDocument(kThird) == nullptr);
}

// When the notebook store throws on a change, the cells still get their new
// text and are built; the error is then rethrown.
void a_failing_notebook_still_moves_its_cells() {
  constexpr std::string_view kNotebook = "file:///w/book.wsnb";
  constexpr std::string_view kCell = "vscode-notebook-cell:/w/book.wsnb#a";
  struct Deaf final : cursiv::DefaultNotebookDocuments {
    using DefaultNotebookDocuments::DefaultNotebookDocuments;
    bool didChange(const lsp::DidChangeNotebookDocumentParams&) override {
      throw std::runtime_error("deaf");
    }
  };
  World world;
  world.shared.notebookDocuments =
      std::make_unique<Deaf>(lsp::NotebookDocumentSyncOptions{});
  (void)world.handshake();
  lsp::DidOpenNotebookDocumentParams open;
  open.notebookDocument.uri = lsp::Uri::parse(std::string(kNotebook));
  open.notebookDocument.notebookType = "workspace-notebook";
  open.notebookDocument.version = 1;
  open.notebookDocument.cells = {code_cell(kCell)};
  open.cellTextDocuments = {cell_text(kCell, kBroken)};
  world.server().didOpenNotebookDocument(open);
  const auto* broken = lastSnapshotOf(*world.client, kCell);
  CHECK(broken != nullptr && !broken->diagnostics.empty());

  lsp::DidChangeNotebookDocumentParams change;
  change.notebookDocument.uri = open.notebookDocument.uri;
  change.notebookDocument.version = 2;
  lsp::NotebookDocumentCellContentChanges edit;
  edit.document.uri = lsp::Uri::parse(std::string(kCell));
  edit.document.version = 2;
  lsp::TextDocumentContentChangeWholeDocument whole;
  whole.text = std::string(kRepaired);
  edit.changes.emplace_back(std::move(whole));
  lsp::NotebookDocumentCellChanges cells;
  cells.textContent =
      lsp::Array<lsp::NotebookDocumentCellContentChanges>{std::move(edit)};
  change.change.cells = std::move(cells);
  CHECK(support::throws<std::runtime_error>(
      [&] { world.server().didChangeNotebookDocument(change); }));
  CHECK(world.shared.documents->getDocument(kCell)->textDocument().getText() ==
        kRepaired);
  const auto* repaired = lastSnapshotOf(*world.client, kCell);
  CHECK(repaired != nullptr && repaired->diagnostics.empty());
}

// A change that replaces every cell of a notebook costs about what opening
// them did, not a comparison per pair of cells: long URIs of one length make
// each comparison cost.
void replacing_every_cell_is_linear_in_the_cells() {
  constexpr std::size_t kCells = 5000;
  const std::string prefix =
      "vscode-notebook-cell:/w/" + std::string(1000, 'n') + ".wsnb#";
  const auto uri = [&](char generation, std::size_t i) {
    const std::string digits = std::to_string(i);
    return prefix + generation + std::string(5 - digits.size(), '0') + digits;
  };
  World world;
  lsp::NotebookDocumentSyncOptions options;
  lsp::NotebookDocumentFilterWithNotebook filter;
  filter.notebook = std::string("workspace-notebook");
  filter.cells =
      lsp::Array<lsp::NotebookCellLanguage>{{.language = "workspace"}};
  options.notebookSelector.emplace_back(std::move(filter));
  world.shared.notebookDocuments =
      std::make_unique<cursiv::DefaultNotebookDocuments>(options);
  (void)world.handshake();

  lsp::DidOpenNotebookDocumentParams open;
  open.notebookDocument.uri = lsp::Uri::parse("file:///w/book.wsnb");
  open.notebookDocument.notebookType = "workspace-notebook";
  open.notebookDocument.version = 1;
  lsp::DidChangeNotebookDocumentParams change;
  change.notebookDocument.uri = open.notebookDocument.uri;
  change.notebookDocument.version = 2;
  lsp::NotebookDocumentCellChangeStructure structure;
  structure.array.start = 0;
  structure.array.deleteCount = kCells;
  structure.array.cells.emplace();
  structure.didOpen.emplace();
  structure.didClose.emplace();
  for (std::size_t i = 0; i < kCells; ++i) {
    open.notebookDocument.cells.push_back(code_cell(uri('a', i)));
    open.cellTextDocuments.push_back(cell_text(uri('a', i), ""));
    structure.array.cells->push_back(code_cell(uri('b', i)));
    structure.didOpen->push_back(cell_text(uri('b', i), ""));
    structure.didClose->push_back(
        lsp::TextDocumentIdentifier{.uri = lsp::Uri::parse(uri('a', i))});
  }
  lsp::NotebookDocumentCellChanges cells;
  cells.structure = std::move(structure);
  change.change.cells = std::move(cells);

  // The change opens and closes as many cells as the open opened.
  const auto start = std::chrono::steady_clock::now();
  world.server().didOpenNotebookDocument(open);
  const auto opened = std::chrono::steady_clock::now();
  world.server().didChangeNotebookDocument(change);
  const auto changed = std::chrono::steady_clock::now();
  CHECK(changed - opened < 4 * (opened - start));
  const cursiv::Documents& documents = *world.shared.documents;
  CHECK(documents.getDocument(uri('a', 0)) == nullptr &&
        documents.getDocument(uri('b', 0)) != nullptr);
}

// An allocation that fails part-way through a notebook's update leaves the
// store as it was or as the update made it, never between: each cell names its
// notebook, and that notebook lists it.
void a_refused_allocation_leaves_the_notebook_index_whole() {
  // Longer than a short string holds, so every index entry needs room.
  const std::string notebookUri =
      "file:///w/a-notebook-with-a-name-longer-than-a-short-string.wsnb";
  const std::string cellUri =
      "vscode-notebook-cell:/w/a-notebook-with-a-long-name.wsnb#";
  const std::vector<std::string> cellUris = {cellUri + "a", cellUri + "b",
                                             cellUri + "c", cellUri + "d"};
  lsp::DidOpenNotebookDocumentParams open;
  open.notebookDocument.uri = lsp::Uri::parse(notebookUri);
  open.notebookDocument.notebookType = "workspace-notebook";
  open.notebookDocument.version = 1;
  open.notebookDocument.cells = {code_cell(cellUris[0]), code_cell(cellUris[1]),
                                 code_cell(cellUris[2])};
  // Insert a fourth cell before the second.
  lsp::DidChangeNotebookDocumentParams change;
  change.notebookDocument.uri = open.notebookDocument.uri;
  change.notebookDocument.version = 2;
  lsp::NotebookDocumentCellChangeStructure structure;
  structure.array.start = 1;
  structure.array.deleteCount = 0;
  structure.array.cells = lsp::Array<lsp::NotebookCell>{code_cell(cellUris[3])};
  lsp::NotebookDocumentCellChanges cells;
  cells.structure = std::move(structure);
  cells.data.emplace();
  for (const auto i : {1, 0, 3}) {
    auto& updated = cells.data->emplace_back(code_cell(cellUris[i]));
    updated.kind = lsp::NotebookCellKind::Markup;
  }
  change.change.cells = std::move(cells);

  // A store that throws on a read, or holds a half-copied URI, is not whole.
  const auto whole = [&](const cursiv::DefaultNotebookDocuments& store) {
    try {
      for (const std::string& cell : cellUris) {
        const std::optional<lsp::NotebookDocument> owner =
            store.findNotebookDocumentForCell(cell);
        if (owner.has_value() &&
            std::ranges::none_of(owner->cells,
                                 [&](const lsp::NotebookCell& held) {
                                   return held.document.toString() == cell;
                                 }))
          return false;
      }
      const auto notebook = store.getNotebookDocument(notebookUri);
      if (notebook.has_value())
        for (const lsp::NotebookCell& held : notebook->cells) {
          const auto cell = store.getNotebookCell(held.document.toString());
          if (!cell || cell->document != held.document ||
              !store.findNotebookDocumentForCell(held.document.toString()))
            return false;
        }
      return true;
    } catch (const std::out_of_range&) {
      return false;
    }
  };
  for (int after = 0;; ++after) {
    cursiv::DefaultNotebookDocuments store({});
    refuse_allocation(after);
    try {
      store.didOpen(open);
    } catch (const std::bad_alloc&) {  // NOLINT(bugprone-empty-catch)
    }
    const bool refused = refusal_made();
    CHECK(whole(store));
    if (!refused) break;
  }
  for (const bool structural : {true, false}) {
    if (!structural) change.change.cells->structure.reset();
    for (int after = 0;; ++after) {
      cursiv::DefaultNotebookDocuments store({});
      store.didOpen(open);
      refuse_allocation(after);
      try {
        store.didChange(change);
      } catch (const std::bad_alloc&) {  // NOLINT(bugprone-empty-catch)
      }
      const bool refused = refusal_made();
      CHECK(whole(store));
      const auto held = store.getNotebookDocument(notebookUri);
      CHECK(held && held->version == (refused ? 1 : 2));
      CHECK(held && held->cells.size() == (structural && !refused ? 4u : 3u));
      const auto changed = store.getNotebookCell(cellUris[1]);
      CHECK(changed &&
            changed->kind == (refused ? lsp::NotebookCellKind::Code
                                      : lsp::NotebookCellKind::Markup));
      if (!refused) {
        CHECK(!store.didChange(change));
        const auto inserted = store.getNotebookCell(cellUris[3]);
        CHECK(structural
                  ? inserted && inserted->kind == lsp::NotebookCellKind::Markup
                  : !inserted);
        break;
      }
    }
  }
}

// A document update always reaches a build: an allocation failure anywhere
// before it leaves the old text or the new one, and the build answers whoever
// waited on the build the update cut.
void an_update_always_reaches_a_build() {
  struct CountingBuilder final : cursiv::LspDocumentBuilder {
    using LspDocumentBuilder::LspDocumentBuilder;
    mutable int updates = 0;
    // Whether the allocation failure was still to come when the last build
    // began.
    mutable bool refusalAhead = false;
    void update(std::span<const std::string_view> changed,
                std::span<const std::string_view> deleted,
                const cursiv::CancellationToken& token) override {
      ++updates;
      refusalAhead = refuseAfter >= 0;
      LspDocumentBuilder::update(changed, deleted, token);
    }
  };
  World world;
  auto counting = std::make_unique<CountingBuilder>(world.shared);
  const CountingBuilder& builder = *counting;
  world.shared.documentBuilder = std::move(counting);
  (void)world.handshake();
  world.open("datatype A\n");
  int version = 2;
  // The recording lock's list has room for the two writes of each attempt.
  world.lock->modes.reserve(2);
  // `make` builds the notification before the refusal, `send` hands it over.
  const auto sweep = [&](const auto& make, const auto& send) {
    for (int after = 0;; ++after) {
      // Each attempt starts from a built document, so the allocations before
      // its failure are always the same.
      world.lock->modes.clear();
      world.change(version++, "datatype A" + std::to_string(after) + "\n");
      const auto params = make(after);
      const int before = builder.updates;
      refuse_allocation(after);
      try {
        send(params);
      } catch (const std::bad_alloc&) {  // NOLINT(bugprone-empty-catch)
      }
      const bool refused = refusal_made();
      const bool built = builder.updates > before;
      CHECK(built);
      // Past this point, the failure falls inside the build alone.
      if (!refused || (built && builder.refusalAhead)) break;
    }
  };
  sweep(
      [&](int after) {
        lsp::DidChangeTextDocumentParams params;
        params.textDocument.uri = lsp::Uri::parse(std::string(kUri));
        params.textDocument.version = version++;
        lsp::TextDocumentContentChangeWholeDocument whole;
        whole.text = "datatype B" + std::to_string(after) + "\n";
        params.contentChanges.emplace_back(std::move(whole));
        return params;
      },
      [&](const lsp::DidChangeTextDocumentParams& params) {
        world.server().didChange(params);
      });
  sweep(
      [](int) {
        // Longer than a short string holds: the event's URI needs room.
        lsp::DidChangeWatchedFilesParams params;
        params.changes.push_back(lsp::FileEvent{
            .uri = lsp::Uri::parse("file:///w/a-folder-with-a-long-name"),
            .type = lsp::FileChangeType::Deleted});
        return params;
      },
      [&](const lsp::DidChangeWatchedFilesParams& params) {
        world.server().didChangeWatchedFiles(params);
      });
}

// A failed build is shown to the user once, until a build validates again;
// a cancelled one is not shown.
void a_failed_build_is_shown_once_until_one_succeeds() {
  struct Failing final : cursiv::LspDocumentBuilder {
    using LspDocumentBuilder::LspDocumentBuilder;
    mutable bool fails = false;
    mutable bool cancels = false;
    void update(std::span<const std::string_view> changed,
                std::span<const std::string_view> deleted,
                const cursiv::CancellationToken& token) override {
      if (fails) throw std::runtime_error("out of room");
      if (cancels) cursiv::OperationCancelled::raise();
      LspDocumentBuilder::update(changed, deleted, token);
    }
  };
  World world;
  auto failing = std::make_unique<Failing>(world.shared);
  Failing& builder = *failing;
  world.shared.documentBuilder = std::move(failing);
  (void)world.handshake();
  world.open("datatype A\n");
  int version = 2;
  const auto change = [&] {
    try {
      const int next = version++;
      world.change(next, "datatype A" + std::to_string(next) + "\n");
    } catch (const std::runtime_error&) {  // NOLINT(bugprone-empty-catch)
    }
  };
  builder.fails = true;
  change();
  CHECK(world.client->shown.size() == 1);
  if (world.client->shown.size() != 1) return;
  const lsp::ShowMessageParams& shown = world.client->shown.front();
  CHECK(shown.type.index() == lsp::MessageType::Error);
  CHECK(shown.message.find("a.ws") != std::string::npos &&
        shown.message.find("out of room") != std::string::npos);
  change();
  CHECK(world.client->shown.size() == 1);
  builder.fails = false;
  change();
  builder.fails = true;
  change();
  CHECK(world.client->shown.size() == 2);
  builder.fails = false;
  change();
  builder.cancels = true;
  change();
  CHECK(world.client->shown.size() == 2);
}

// A failed publication is not dropped: the next build publishes every
// validated document, though it validates none again.
void a_failed_publication_is_retried_by_the_next_build() {
  constexpr std::string_view kA = "file:///w/a.ws";
  constexpr std::string_view kB = "file:///w/b.ws";
  const World world(true);
  // The warning comes from validation alone: with no unresolved name, no
  // later build relinks these documents.
  world.ws->validationRegistry->registerAfterDocument(
      [](const cursiv::Document& document, cursiv::ValidationAcceptor& accept,
         const cursiv::CancellationToken&) {
        if (document.textDocument().getText().starts_with("entity lower"))
          accept.diagnostic(cursiv::TextRange{7, 12},
                            cursiv::DiagnosticSeverity::Warning, "Capitalize.");
      },
      &cursiv::kFast);
  world.disk->addFile(std::string(kA), "entity lower { }\n");
  world.disk->addFile(std::string(kB), "entity lower { }\n");
  world.client->failing = 1;
  try {
    (void)world.handshake(world.folderParams());
  } catch (const std::runtime_error&) {  // NOLINT(bugprone-empty-catch)
  }
  CHECK(world.client->failing == 0);
  support::open(world.server(), "untitled:other", "workspace", "datatype X\n");
  for (const std::string_view uri : {kA, kB}) {
    const auto* const published = lastSnapshotOf(*world.client, uri);
    CHECK(published != nullptr && !published->diagnostics.empty());
  }
}

// A document whose text does not change keeps its diagnostics on the client
// while the workspace relinks it: no empty publication comes before the new
// one.
void a_relinked_document_is_not_cleared_before_its_verdict() {
  const World world;
  (void)world.handshake();
  world.open(kBroken);
  const auto* const shown = lastSnapshot(*world.client);
  CHECK(shown != nullptr && shown->diagnostics.size() == 1);
  const std::size_t before = world.client->published.size();
  // A new declaration elsewhere relinks every document with an unresolved
  // name; this one still names nothing.
  support::open(world.server(), "file:///w/b.ws", "workspace",
                "datatype Other\n");
  std::vector<std::size_t> verdicts;
  for (std::size_t i = before; i < world.client->published.size(); ++i)
    if (world.client->published[i].uri.toString() == kUri)
      verdicts.push_back(world.client->published[i].diagnostics.size());
  CHECK(std::ranges::none_of(verdicts, [](std::size_t n) { return n == 0; }));
  const auto* const kept = lastSnapshotOf(*world.client, kUri);
  CHECK(kept != nullptr && kept->diagnostics.size() == 1);
}

void a_local_edit_does_not_read_unrelated_announcements() {
  struct CountingDocuments final : cursiv::DefaultDocuments {
    using DefaultDocuments::DefaultDocuments;
    using DefaultDocuments::getDocument;
    cursiv::DocumentId watched = cursiv::kNoDocument;
    mutable std::atomic<int> reads = 0;
    std::shared_ptr<cursiv::Document> getDocument(
        cursiv::DocumentId id) const override {
      if (id == watched) ++reads;
      return DefaultDocuments::getDocument(id);
    }
  };
  World world;
  auto store = std::make_unique<CountingDocuments>(world.shared);
  auto& observed = *store;
  world.shared.documents = std::move(store);
  (void)world.handshake();
  constexpr std::string_view other = "file:///w/other.ws";
  support::open(world.server(), other, "workspace", "datatype Independent\n");
  world.open("datatype A\n");
  CHECK(lastSnapshotOf(*world.client, other) != nullptr);
  observed.watched = observed.getDocumentId(other);
  observed.reads = 0;
  world.change(2, "datatype B\n");
  CHECK(observed.reads == 0);
}

// A validated document is published by the build that validated it, even
// when the server fails to allocate its entry.
void a_refused_record_is_still_published() {
  // Makes the next allocation fail on the validating thread, just before the
  // server records the document.
  struct Arm final : cursiv::DocumentPhaseListener {
    std::atomic<bool> armed{true};
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (reached == cursiv::DocumentState::Validated && document.uri == kUri &&
          armed.exchange(false))
        refuse_allocation(0);
    }
  } arm;
  // Runs after the server's listener: records whether the failed allocation
  // was the server's.
  struct Seen final : cursiv::DocumentPhaseListener {
    std::atomic<int> refused{-1};
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (reached == cursiv::DocumentState::Validated && document.uri == kUri &&
          refused.load() < 0)
        refused = refusal_made() ? 1 : 0;
    }
  } seen;
  const World world;
  world.shared.documentBuilder->addDocumentPhaseListener(arm);
  (void)world.handshake();
  world.shared.documentBuilder->addDocumentPhaseListener(seen);
  try {
    world.open(kBroken);
  } catch (const std::bad_alloc&) {  // NOLINT(bugprone-empty-catch)
  }
#ifdef CURSIV_TEST_REFUSES_ALLOCATIONS
  CHECK(seen.refused.load() == 1);
#endif
  const auto* const shown = lastSnapshotOf(*world.client, kUri);
  CHECK(shown != nullptr && shown->diagnostics.size() == 1);
  world.shared.documentBuilder->removeDocumentPhaseListener(seen);
  world.shared.documentBuilder->removeDocumentPhaseListener(arm);
}

// A document's removal counts as told only once the publication succeeds: a
// failed one is sent again by the next build.
void a_failed_removal_is_sent_again() {
  constexpr std::string_view kGone = "untitled:gone";
  const World world;
  (void)world.handshake();
  support::open(world.server(), kGone, "workspace", kBroken);
  const auto* const shown = lastSnapshotOf(*world.client, kGone);
  CHECK(shown != nullptr && !shown->diagnostics.empty());
  world.client->failing = 1;
  try {
    world.close(kGone);
  } catch (const std::runtime_error&) {  // NOLINT(bugprone-empty-catch)
  }
  CHECK(world.client->failing == 0);
  support::open(world.server(), "untitled:other", "workspace", "datatype X\n");
  const auto* const removed = lastSnapshotOf(*world.client, kGone);
  CHECK(removed != nullptr && removed->diagnostics.empty() &&
        !removed->version.has_value());
}

// The server subscribes to the builder fully or not at all: when the second
// subscription fails, the first is removed.
void a_refused_hook_leaves_no_listener() {
  struct RefusingBuilder final : cursiv::LspDocumentBuilder {
    using LspDocumentBuilder::LspDocumentBuilder;
    int buildListeners = 0;
    void addBuildPhaseListener(cursiv::BuildPhaseListener& listener) override {
      LspDocumentBuilder::addBuildPhaseListener(listener);
      ++buildListeners;
    }
    void removeBuildPhaseListener(
        cursiv::BuildPhaseListener& listener) override {
      LspDocumentBuilder::removeBuildPhaseListener(listener);
      --buildListeners;
    }
    void addDocumentPhaseListener(cursiv::DocumentPhaseListener&) override {
      throw std::bad_alloc();
    }
  };
  World world;
  auto refusing = std::make_unique<RefusingBuilder>(world.shared);
  const RefusingBuilder& builder = *refusing;
  world.shared.documentBuilder = std::move(refusing);
  CHECK(support::throws<std::bad_alloc>(
      [&] { (void)world.server().initialize({}); }));
  CHECK(builder.buildListeners == 0);
}

// A broken text is diagnosed, and the edit that repairs it publishes an empty
// list. Every validation publishes, clean or not.
void an_edit_republishes_what_it_repaired() {
  const World world;
  (void)world.handshake();

  world.open(kBroken);
  const lsp::PublishDiagnosticsParams* broken = lastSnapshot(*world.client);
  CHECK(broken != nullptr && !broken->diagnostics.empty());

  world.change(2, kRepaired);
  const lsp::PublishDiagnosticsParams* repaired = lastSnapshot(*world.client);
  CHECK(repaired != nullptr && repaired->diagnostics.empty());
  CHECK(repaired->version.has_value() && *repaired->version == 2);

  const std::size_t before = world.client->published.size();
  world.change(3, "datatype Other\n");
  CHECK(world.client->published.size() == before + 1);
  const lsp::PublishDiagnosticsParams* clean = lastSnapshot(*world.client);
  CHECK(clean != nullptr && clean->diagnostics.empty() && clean->version == 3);
}

void a_failed_export_publishes_diagnostics_until_the_edit_that_repairs_it() {
  struct Exporter final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
        const cursiv::Document& d,
        const cursiv::CancellationToken& token) const override {
      if (d.textDocument().getText() == "datatype Bug")
        throw std::runtime_error("test exporter");
      return DefaultScopeComputation::collectExportedSymbols(d, token);
    }
  };
  for (const bool validate : {true, false}) {
    World world;
    world.ws->scopeComputation = std::make_unique<Exporter>(*world.ws);
    world.shared.documentBuilder->updateBuildOptions().validation = validate;
    (void)world.handshake();
    world.open("datatype Bug");
    const auto failed = [&](int version) {
      const auto* snapshot = lastSnapshotOf(*world.client, kUri);
      CHECK(snapshot && snapshot->version == version &&
            snapshot->diagnostics.size() == 1);
      if (snapshot && !snapshot->diagnostics.empty())
        CHECK(std::get<std::string>(snapshot->diagnostics[0].message) ==
              "Exporting symbols failed: test exporter");
    };
    failed(1);
    const auto doc = world.shared.documents->getDocument(kUri);
    CHECK(doc && doc->state == cursiv::DocumentState::Parsed);
    if (!doc) return;
    CHECK(world.shared.documentBuilder->waitUntil(cursiv::DocumentState::Parsed,
                                                  doc->id, cursiv::kNoCancel) ==
          cursiv::WaitOutcome::Reached);
    CHECK(world.shared.documentBuilder->waitUntil(
              cursiv::DocumentState::IndexedContent, doc->id,
              cursiv::kNoCancel) == cursiv::WaitOutcome::BuildFailed);
    lsp::DocumentSymbolParams symbols;
    symbols.textDocument.uri = lsp::Uri::parse(kUri);
    CHECK(!world.server().documentSymbol(symbols, cursiv::kNoCancel).empty());
    lsp::HoverParams hover;
    hover.textDocument.uri = symbols.textDocument.uri;
    CHECK(!world.server().hover(hover, cursiv::kNoCancel).has_value());
    world.change(2, "datatype Bug");
    failed(2);
    world.change(3, "datatype Fixed");
    const auto* fixed = lastSnapshotOf(*world.client, kUri);
    CHECK(fixed && fixed->version == 3 && fixed->diagnostics.empty());
    CHECK(!doc->buildFailed &&
          doc->state == (validate ? cursiv::DocumentState::Validated
                                  : cursiv::DocumentState::IndexedReferences));
    CHECK(world.client->shown.empty());
  }
}

// A change is the whole text or a ranged edit, and one notification may carry
// both: they apply in order, the edit's range read in the protocol's units.
void a_change_applies_whole_texts_and_ranged_edits_in_order() {
  const World world;
  (void)world.handshake();
  world.open("datatype A\n");
  lsp::DidChangeTextDocumentParams params;
  params.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  params.textDocument.version = 2;
  lsp::TextDocumentContentChangeWholeDocument whole;
  whole.text = "datatype All\ndatatype Two\n";
  params.contentChanges.emplace_back(std::move(whole));
  lsp::TextDocumentContentChangePartial ranged;
  ranged.range = lsp::Range{{0, 9}, {1, 12}};
  ranged.text = "Every";
  params.contentChanges.emplace_back(std::move(ranged));
  world.server().didChange(params);
  const auto document = world.shared.documents->getDocument(kUri);
  CHECK(document != nullptr &&
        document->textDocument().getText() == "datatype Every\n");
  world.change(2, "datatype Replay\n");
  CHECK(document != nullptr &&
        document->textDocument().getText() == "datatype Every\n");
}

using support::CountingParser;

void opening_parses_once_and_unchanged_edits_keep_the_tree() {
  World world;
  auto parser = std::make_unique<CountingParser>(std::move(world.ws->parser));
  const auto* count = parser.get();
  world.ws->parser = std::move(parser);
  (void)world.handshake();
  constexpr std::string_view broken =
      "datatype String\nentity A { x  String }\n";
  world.open(broken);
  CHECK(count->calls == 1);
  const auto document = world.shared.documents->getDocument(kUri);
  const auto* tree = document->parseResult.value;
  lsp::CodeActionParams params;
  params.textDocument.uri = lsp::Uri::parse(kUri);
  params.range = {{0, 0}, {10, 0}};
  CHECK(!world.server().codeAction(params, cursiv::kNoCancel).empty());
  const unsigned calls = count->calls;
  world.change(2, broken);
  CHECK(document->textDocument().version() == 2);
  CHECK(document->parseResult.value == tree);
  CHECK(count->calls == calls);
  CHECK(!world.server().codeAction(params, cursiv::kNoCancel).empty());
  const auto* snapshot = lastSnapshot(*world.client);
  CHECK(snapshot != nullptr && snapshot->version == 2);
  // A delayed notification must not overwrite the newer version, even when
  // the newer notification kept identical bytes.
  world.change(1, kRepaired);
  CHECK(document->textDocument().getText() == broken);
  CHECK(document->textDocument().version() == 2);
}

// One action edits two documents through `changes`. The other supplies a file
// creation and a text edit in its own `documentChanges`.
struct ShapedActions final : cursiv::CodeActionProvider {
  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const cursiv::Document& document, const lsp::CodeActionParams&,
      const cursiv::CancellationToken&) const override {
    const lsp::DocumentUri uri = lsp::Uri::parse(document.uri);
    const lsp::TextEdit x{.range = {}, .newText = std::string("x")};
    std::vector<lsp::CodeAction> actions(2);
    actions[0].title = "plain";
    auto& changes = actions[0].edit.emplace().changes.emplace();
    changes[uri].push_back(x);
    changes[lsp::Uri::parse("file:///w/other.ws")].push_back(x);
    actions[1].title = "written";
    lsp::WorkspaceEdit& written = actions[1].edit.emplace();
    written.changes.emplace()[uri].push_back(x);
    lsp::CreateFile created;
    created.uri = lsp::Uri::parse("file:///w/new.ws");
    lsp::TextDocumentEdit edit;
    edit.textDocument.uri = uri;
    edit.edits.emplace_back(x);
    written.documentChanges.emplace().emplace_back(std::move(created));
    written.documentChanges->emplace_back(std::move(edit));
    return actions;
  }
};

// For a client that reads `documentChanges`, an action's bare `changes` go out
// there with the version they were measured against. An action that wrote its
// own `documentChanges` keeps them as written, and its `changes` with them.
void a_code_action_keeps_the_document_changes_it_wrote() {
  World world(true);
  world.disk->addFile(std::string(kUri), std::string(kRepaired));
  world.ws->codeActionProvider = std::make_unique<const ShapedActions>();
  lsp::InitializeParams params;
  params.capabilities.workspace.emplace()
      .workspaceEdit.emplace()
      .documentChanges = true;
  (void)world.handshake(params);
  world.open(kRepaired);
  support::open(world.server(), "file:///w/other.ws", "workspace",
                "datatype Other");
  support::change(world.server(), "file:///w/other.ws", 7, "datatype Changed");
  lsp::CodeActionParams asked;
  asked.textDocument.uri = lsp::Uri::parse(kUri);
  const std::vector<lsp::CodeAction> actions =
      world.server().codeAction(asked, cursiv::kNoCancel);
  CHECK(actions.size() == 2);
  if (actions.size() != 2) return;

  const lsp::WorkspaceEdit& plain = *actions[0].edit;
  CHECK(!plain.changes.has_value());
  CHECK(plain.documentChanges && plain.documentChanges->size() == 2);
  if (plain.documentChanges)
    for (const auto& change : *plain.documentChanges) {
      const auto& target = std::get<lsp::TextDocumentEdit>(change).textDocument;
      CHECK(!target.version.isNull() &&
            target.version.value() ==
                (target.uri == asked.textDocument.uri ? 1 : 7));
    }

  const lsp::WorkspaceEdit& written = *actions[1].edit;
  CHECK(written.changes.has_value());
  CHECK(written.documentChanges.has_value() &&
        written.documentChanges->size() == 2);
  if (written.documentChanges.has_value() &&
      written.documentChanges->size() == 2)
    CHECK(std::holds_alternative<lsp::CreateFile>(
        written.documentChanges->front()));

  world.close();
  const auto closed = world.server().codeAction(asked, cursiv::kNoCancel);
  CHECK(closed.size() == 2 && closed[0].edit &&
        closed[0].edit->documentChanges &&
        closed[0].edit->documentChanges->size() == 2);
  if (closed.size() == 2 && closed[0].edit && closed[0].edit->documentChanges)
    for (const auto& change : *closed[0].edit->documentChanges) {
      const auto& target = std::get<lsp::TextDocumentEdit>(change).textDocument;
      CHECK(target.version.isNull() == (target.uri == asked.textDocument.uri));
    }
}

// Leaves the edit of its action and the command of its lens to their resolve,
// which fills them with the text of the document they are resolved on, and
// only for an item that brings its own data back.
[[nodiscard]] bool owns(const std::optional<lsp::LSPAny>& data) {
  return data.has_value() && data->isString() && data->string() == "own";
}

struct DeferredActions final : cursiv::CodeActionProvider {
  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const cursiv::Document&, const lsp::CodeActionParams&,
      const cursiv::CancellationToken&) const override {
    lsp::CodeAction action;
    action.title = "deferred";
    action.data = lsp::LSPAny("own");
    lsp::CodeAction disabled = action;
    disabled.title = "disabled";
    disabled.disabled = lsp::CodeActionDisabled{.reason = "not here"};
    return {std::move(action), std::move(disabled)};
  }
  [[nodiscard]] bool resolvesCodeActions() const noexcept override {
    return true;
  }
  [[nodiscard]] lsp::CodeAction resolveCodeAction(
      const cursiv::Document& document, lsp::CodeAction action,
      const cursiv::CancellationToken&) const override {
    if (!owns(action.data)) return action;
    action.edit.emplace()
        .changes.emplace()[lsp::Uri::parse(document.uri)]
        .push_back(lsp::TextEdit{
            .range = {},
            .newText = std::string(document.textDocument().getText())});
    return action;
  }
};

struct DeferredLenses final : cursiv::CodeLensProvider {
  [[nodiscard]] std::vector<lsp::CodeLens> provideCodeLens(
      const cursiv::Document&,
      const cursiv::CancellationToken&) const override {
    lsp::CodeLens lens;
    lens.data = lsp::LSPAny("own");
    return {std::move(lens)};
  }
  [[nodiscard]] bool resolvesCodeLenses() const noexcept override {
    return true;
  }
  [[nodiscard]] lsp::CodeLens resolveCodeLens(
      const cursiv::Document& document, lsp::CodeLens lens,
      const cursiv::CancellationToken&) const override {
    if (!owns(lens.data)) return lens;
    lens.command =
        lsp::Command{.title = std::string(document.textDocument().getText()),
                     .command = "cursiv.show"};
    return lens;
  }
};

[[nodiscard]] std::string edited_text(const lsp::CodeAction& action) {
  if (!action.edit.has_value() || !action.edit->changes.has_value() ||
      action.edit->changes->size() != 1 ||
      action.edit->changes->begin()->second.size() != 1)
    return {};
  return action.edit->changes->begin()->second.front().newText;
}

// A client that resolves gets the action without its edit and the lens
// without its command; each resolve reaches the provider of the document they
// came from, with their own data, until that document changes. A client that
// cannot resolve, or does not give `data` back, gets them filled in at once.
void deferred_actions_and_lenses_resolve_on_their_document() {
  World world;
  world.ws->codeActionProvider = std::make_unique<const DeferredActions>();
  world.ws->codeLensProvider = std::make_unique<const DeferredLenses>();
  lsp::InitializeParams lazy;
  auto& text = lazy.capabilities.textDocument.emplace();
  auto& actionsClient = text.codeAction.emplace();
  actionsClient.codeActionLiteralSupport.emplace();
  actionsClient.dataSupport = true;
  actionsClient.resolveSupport.emplace().properties = {"edit"};
  text.codeLens.emplace().resolveSupport.emplace().properties = {"command"};
  const lsp::InitializeResult announced = world.handshake(lazy);
  const auto& actionsCapability = announced.capabilities.codeActionProvider;
  const auto* actionOptions =
      actionsCapability.has_value()
          ? std::get_if<lsp::CodeActionOptions>(&*actionsCapability)
          : nullptr;
  CHECK(actionOptions != nullptr && actionOptions->resolveProvider == true);
  CHECK(announced.capabilities.codeLensProvider.has_value() &&
        announced.capabilities.codeLensProvider->resolveProvider == true);

  world.open(kRepaired);
  lsp::CodeActionParams actionsAsked;
  actionsAsked.textDocument.uri = lsp::Uri::parse(kUri);
  lsp::CodeLensParams lensesAsked;
  lensesAsked.textDocument.uri = lsp::Uri::parse(kUri);
  const auto actions =
      world.server().codeAction(actionsAsked, cursiv::kNoCancel);
  const auto lenses = world.server().codeLens(lensesAsked, cursiv::kNoCancel);
  CHECK(actions.size() == 2 && !actions.front().edit.has_value());
  CHECK(lenses.size() == 1 && !lenses.front().command.has_value());
  if (actions.size() != 2 || lenses.size() != 1) return;

  const lsp::CodeAction action =
      world.server().codeActionResolve(actions.front(), cursiv::kNoCancel);
  CHECK(edited_text(action) == kRepaired && owns(action.data));
  const lsp::CodeLens lens =
      world.server().codeLensResolve(lenses.front(), cursiv::kNoCancel);
  CHECK(lens.command.has_value() && lens.command->title == kRepaired &&
        owns(lens.data));
  lsp::CodeAction foreign;
  foreign.title = "foreign";
  foreign.data = lsp::LSPAny("own");
  CHECK(!world.server()
             .codeActionResolve(foreign, cursiv::kNoCancel)
             .edit.has_value());

  world.change(2, kBroken);
  CHECK(!world.server()
             .codeActionResolve(actions.front(), cursiv::kNoCancel)
             .edit.has_value());
  CHECK(!world.server()
             .codeLensResolve(lenses.front(), cursiv::kNoCancel)
             .command.has_value());

  lsp::InitializeParams forgetful = lazy;
  forgetful.capabilities.textDocument->codeAction->dataSupport = false;
  (void)world.server().initialize(forgetful);
  const auto kept = world.server().codeAction(actionsAsked, cursiv::kNoCancel);
  CHECK(kept.size() == 2 && edited_text(kept.front()) == kBroken &&
        owns(kept.front().data));

  // Without literal support, only the bare form may be announced.
  const lsp::InitializeResult bare = world.server().initialize({});
  CHECK(
      bare.capabilities.codeActionProvider.has_value() &&
      std::holds_alternative<lsp::Bool>(*bare.capabilities.codeActionProvider));
  const auto eager = world.server().codeAction(actionsAsked, cursiv::kNoCancel);
  CHECK(eager.size() == 2 && edited_text(eager.front()) == kBroken &&
        owns(eager.front().data));
  if (eager.size() == 2) CHECK(!eager.back().edit.has_value());
  const auto shown = world.server().codeLens(lensesAsked, cursiv::kNoCancel);
  CHECK(shown.size() == 1 && shown.front().command.has_value() &&
        shown.front().command->title == kBroken);
}

void a_rename_versions_each_open_document() {
  World world;
  world.shared.fileOperationHandler = std::make_unique<RecordingFiles>();
  lsp::InitializeParams init;
  init.capabilities.workspace.emplace()
      .workspaceEdit.emplace()
      .documentChanges = true;
  (void)world.handshake(init);
  world.open("datatype T");
  const auto other = lsp::Uri::parse("file:///w/b.ws");
  support::open(world.server(), other.toString(), "workspace", "entity E {}");
  support::change(world.server(), other.toString(), 7, "entity E { f : T }");
  lsp::RenameParams rename;
  rename.textDocument.uri = lsp::Uri::parse(kUri);
  rename.position = {0, 9};
  rename.newName = "Text";
  const auto result = world.server().rename(rename, cursiv::kNoCancel);
  CHECK(result && !result->changes && result->documentChanges &&
        result->documentChanges->size() == 2);
  if (result && result->documentChanges)
    for (const auto& change : *result->documentChanges) {
      const auto& edit = std::get<lsp::TextDocumentEdit>(change);
      CHECK(!edit.textDocument.version.isNull() &&
            edit.textDocument.version.value() ==
                (edit.textDocument.uri == other ? 7 : 1));
      CHECK(edit.edits.size() == 1);
    }
  lsp::RenameFilesParams files;
  files.files.push_back({.oldUri = rename.textDocument.uri, .newUri = other});
  const auto beforeMove =
      world.server().willRenameFiles(files, cursiv::kNoCancel);
  CHECK(beforeMove && beforeMove->documentChanges &&
        beforeMove->documentChanges->size() == 1);
  if (beforeMove && beforeMove->documentChanges &&
      beforeMove->documentChanges->size() == 1) {
    const auto& edit =
        std::get<lsp::TextDocumentEdit>(beforeMove->documentChanges->front());
    CHECK(!edit.textDocument.version.isNull() &&
          edit.textDocument.version.value() == 7);
  }
}

void requests_use_the_language_attached_to_an_untitled_document() {
  World world;
  (void)world.handshake();
  lsp::DidOpenTextDocumentParams open;
  open.textDocument.uri = lsp::Uri::parse("untitled:Example");
  open.textDocument.languageId = "workspace";
  open.textDocument.version = 1;
  open.textDocument.text =
      "/** The type. */\ndatatype String\nentity A { x : String }\n";
  world.server().didOpen(open);
  lsp::DocumentSymbolParams symbols;
  symbols.textDocument.uri = open.textDocument.uri;
  CHECK(!world.server().documentSymbol(symbols, cursiv::kNoCancel).empty());
  lsp::DefinitionParams definition;
  definition.textDocument.uri = open.textDocument.uri;
  definition.position = {2, 17};
  const auto links = world.server().definition(definition, cursiv::kNoCancel);
  CHECK(links.size() == 1);
  if (!links.empty()) {
    CHECK(links.front().targetSelectionRange.start.line == 1);
    CHECK(links.front().targetSelectionRange.start.character == 9);
  }
  lsp::HoverParams hover;
  hover.textDocument.uri = open.textDocument.uri;
  hover.position = definition.position;
  CHECK(world.server().hover(hover, cursiv::kNoCancel).has_value());
}

void opening_can_override_the_language_of_an_existing_document() {
  World world;
  auto parser = std::make_unique<CountingParser>(
      ws::generated::Workspace::createParser());
  const auto* counter = parser.get();
  const auto* alternate = &support::add_language<cursiv::LspServices>(
      world.shared, {"alternate", {".alt"}, {}}, std::move(parser),
      ws::generated::Workspace::createAstReflection());
  (void)world.handshake();
  // A file may already have been loaded under its extension's language.
  auto document = world.shared.documentFactory->fromString(
      std::string(kRepaired), kUri, cursiv::kNoCancel);
  world.shared.documents->addDocument(document);
  CHECK(document->language == world.ws);
  support::open(world.server(), kUri, "alternate", kRepaired);
  CHECK(document->language == alternate);
  CHECK(document->textDocument().languageId() == "alternate");
  CHECK(counter->calls == 1);
}

void opening_uses_the_document_factorys_construction_hook() {
  struct CustomDocument final : cursiv::Document {
    using Document::Document;
  };
  struct Factory final : cursiv::DefaultDocumentFactory {
    using DefaultDocumentFactory::DefaultDocumentFactory;
    mutable const cursiv::Document* created = nullptr;
    std::shared_ptr<cursiv::Document> create(
        cursiv::TextDocument text) const override {
      std::string uri = cursiv::normalizeUri(text.uri());
      const cursiv::CoreServices& services =
          servicesFor(uri, text.languageId());
      auto document =
          std::make_shared<CustomDocument>(std::move(text), std::move(uri));
      document->language = &services;
      created = document.get();
      return document;
    }
  };
  World world;
  auto factory = std::make_unique<Factory>(world.shared);
  const auto* observer = factory.get();
  world.shared.documentFactory = std::move(factory);
  (void)world.handshake();
  world.open(kRepaired);
  const auto document = world.shared.documents->getDocument(kUri);
  CHECK(document != nullptr && document.get() == observer->created);
}

void a_query_finds_the_declarations_of_the_workspace() {
  const World world;
  (void)world.handshake();
  world.open(kRepaired);

  lsp::WorkspaceSymbolParams params;
  params.query = "Missing";
  const std::vector<lsp::WorkspaceSymbol> found =
      world.server().workspaceSymbol(params, cursiv::kNoCancel);
  CHECK(found.size() == 1);
  CHECK(!found.empty() && found.front().name == "Missing");
}

void a_ready_outline_needs_only_one_read() {
  const World world;
  (void)world.handshake();
  world.open(kRepaired);
  lsp::DocumentSymbolParams params;
  params.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  const int before = world.lock->reads.load();
  const auto symbols = world.server().documentSymbol(params, cursiv::kNoCancel);
  CHECK(symbols.size() == 2);
  CHECK(world.lock->reads == before + 1);
}

void a_reference_request_does_not_wait_on_a_built_document() {
  const World world;
  (void)world.handshake();
  world.open(kRepaired);

  lsp::ReferenceParams params;
  params.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  params.position = {1, 15};  // the `Missing` written inside the entity
  params.context.includeDeclaration = true;
  const std::vector<lsp::Location> locations =
      world.server().references(params, cursiv::kNoCancel);
  CHECK(!locations.empty());
}

void references_do_not_wait_for_validation() {
  std::latch validating{1};
  std::latch release{1};
  std::atomic<bool> first{true};
  const World world;
  world.ws->validationRegistry->registerAfterDocument(
      [&](const cursiv::Document& document, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken&) {
        if (!document.textDocument().getText().starts_with("\n") ||
            !first.exchange(false))
          return;
        validating.count_down();
        release.wait();
      },
      &cursiv::kFast);
  (void)world.handshake();
  world.open(kRepaired);
  // The edit moves every line down, so an answer read from the old text would
  // show it.
  auto edit = std::async(std::launch::async, [&] {
    world.change(2, "\n" + std::string(kRepaired));
  });
  validating.wait();

  lsp::ReferenceParams params;
  params.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  params.position = {2, 15};  // the `Missing` written inside the entity
  params.context.includeDeclaration = true;
  auto asked = std::async(std::launch::async, [&] {
    return world.server().references(params, cursiv::kNoCancel);
  });
  const bool answered =
      asked.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  CHECK(answered);
  release.count_down();
  edit.get();
  std::vector<std::pair<std::uint32_t, std::uint32_t>> starts;
  for (const lsp::Location& location : asked.get())
    starts.emplace_back(location.range.start.line,
                        location.range.start.character);
  std::ranges::sort(starts);
  CHECK((starts == std::vector<std::pair<std::uint32_t, std::uint32_t>>{
                       {1, 9}, {2, 15}}));
}

// A host chooses what a request waits for: a server built to answer hovers at
// `Parsed` answers while the build is held short of `Linked`; the default
// server still waits.
void a_host_chooses_the_state_a_request_waits_for() {
  struct Hovers final : cursiv::HoverProvider {
    [[nodiscard]] std::optional<lsp::Hover> getHoverContent(
        const cursiv::Document&, lsp::Position,
        const cursiv::CancellationToken&) const override {
      return lsp::Hover{};
    }
  };
  // Holds the next build once its documents are indexed, short of `Linked`.
  struct Hold final : cursiv::BuildPhaseListener {
    std::atomic<bool> armed{false};
    std::latch reached{1};
    std::latch release{1};
    void onBuildPhase(cursiv::DocumentState state,
                      std::span<cursiv::Document* const>,
                      const cursiv::CancellationToken&) override {
      if (state != cursiv::DocumentState::IndexedContent ||
          !armed.exchange(false))
        return;
      reached.count_down();
      release.wait();
    }
  } hold;
  World world;
  world.shared.languageServer = std::make_unique<cursiv::DefaultLanguageServer>(
      world.shared,
      cursiv::RequestStates{.hover = cursiv::DocumentState::Parsed});
  const cursiv::DefaultLanguageServer standard(world.shared);
  world.ws->hoverProvider = std::make_unique<Hovers>();
  (void)world.handshake();
  world.open(kRepaired);
  world.shared.documentBuilder->addBuildPhaseListener(hold);
  hold.armed = true;
  auto edit = std::async(std::launch::async, [&] {
    world.change(2, "\n" + std::string(kRepaired));
  });
  hold.reached.wait();

  lsp::HoverParams params;
  params.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  auto parsed = std::async(std::launch::async, [&] {
    return world.server().hover(params, cursiv::kNoCancel);
  });
  CHECK(parsed.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
  auto linked = std::async(std::launch::async, [&] {
    return standard.hover(params, cursiv::kNoCancel);
  });
  CHECK(linked.wait_for(std::chrono::milliseconds(100)) ==
        std::future_status::timeout);
  hold.release.count_down();
  edit.get();
  CHECK(parsed.get().has_value());
  CHECK(linked.get().has_value());
  world.shared.documentBuilder->removeBuildPhaseListener(hold);
}

// A URI no language claims answers empty instead of waiting for a build that
// will never come.
void a_request_on_an_unknown_document_answers_empty() {
  const World world;
  (void)world.handshake();

  lsp::DocumentSymbolParams params;
  params.textDocument.uri = lsp::Uri::parse("file:///w/nobody.ws");
  CHECK(world.server().documentSymbol(params, cursiv::kNoCancel).empty());
}

// The command names are read from the handler at the handshake; without a
// handler, nothing is announced or answered.
void a_command_is_promised_and_answered_only_with_its_handler() {
  World world;
  world.shared.executeCommandHandler = std::make_unique<EchoCommands>();
  const lsp::InitializeResult result = world.handshake();
  CHECK(result.capabilities.executeCommandProvider.has_value());
  CHECK(result.capabilities.executeCommandProvider->commands ==
        std::vector<std::string>{"cursiv.echo"});

  lsp::ExecuteCommandParams params;
  params.command = "cursiv.echo";
  lsp::LSPArray arguments;
  arguments.emplace_back(std::string("hello"));
  params.arguments = std::move(arguments);
  const std::optional<lsp::LSPAny> answer =
      world.server().executeCommand(params, cursiv::kNoCancel);
  CHECK(answer.has_value() && answer->isString() &&
        answer->string() == "hello");

  // An unknown name is the caller's mistake, and it answers the same null.
  params.command = "cursiv.nothing";
  CHECK(!world.server().executeCommand(params, cursiv::kNoCancel).has_value());

  const World bare;
  CHECK(!bare.handshake().capabilities.executeCommandProvider.has_value());
  lsp::ExecuteCommandParams asked;
  asked.command = "cursiv.echo";
  CHECK(!bare.server().executeCommand(asked, cursiv::kNoCancel).has_value());
}

// A scanned file that was never opened still publishes its diagnostics: that
// is how they reach the client's problems view.
void a_scanned_document_publishes_without_a_tab() {
  // The last case interrupts indexing before the configuration arrives.
  struct CutScan final : cursiv::BuildPhaseListener {
    cursiv::WorkspaceLock& lock;
    bool cut = false;
    explicit CutScan(cursiv::WorkspaceLock& value) : lock(value) {}
    void onBuildPhase(cursiv::DocumentState reached,
                      std::span<cursiv::Document* const>,
                      const cursiv::CancellationToken&) override {
      if (reached == cursiv::DocumentState::IndexedContent && !cut) {
        cut = true;
        lock.cancelWrite();
      }
    }
  };
  for (unsigned root = 0; root != 6; ++root) {
    // `rootPath` is a local path: Windows reads "/w" on the current drive.
    if (std::filesystem::path::preferred_separator == '\\' && root == 2)
      continue;
    const World world(true);
    const bool configuration = root == 0 || root == 5;
    if (configuration)
      world.ws->validationRegistry->registerAfterDocument(
          [](const cursiv::Document& document,
             cursiv::ValidationAcceptor& accept,
             const cursiv::CancellationToken&) {
            if (document.textDocument().getText().starts_with("entity lower"))
              accept.diagnostic(cursiv::TextRange{7, 12},
                                cursiv::DiagnosticSeverity::Warning,
                                "Type name should start with a capital.");
          },
          &cursiv::kFast);
    world.disk->addFile("file:///w/b.ws", configuration ? "entity lower { }\n"
                                                        : std::string(kBroken));
    lsp::InitializeParams params = world.folderParams();
    if (configuration)
      params.capabilities.workspace.emplace().configuration = true;
    params.rootUri =
        lsp::Uri::parse(root == 0 ? "file:///elsewhere" : "file:///w");
    params.rootPath = root == 2 ? "/w" : "/elsewhere";
    if (root == 1 || root == 2) params.workspaceFolders.reset();
    if (root == 2) params.rootUri = nullptr;
    if (root == 3) params.workspaceFolders = lsp::Array<lsp::WorkspaceFolder>{};
    if (root == 4) params.workspaceFolders = nullptr;
    CutScan cut(*world.shared.workspaceLock);
    if (root == 5) world.shared.documentBuilder->addBuildPhaseListener(cut);
    (void)world.handshake(params);
    if (root == 5) {
      world.shared.documentBuilder->removeBuildPhaseListener(cut);
      CHECK(cut.cut);
      CHECK(
          world.shared.documents->getDocument("file:///w/b.ws")->state.load() ==
          cursiv::DocumentState::IndexedContent);
    }

    const lsp::PublishDiagnosticsParams* b =
        lastSnapshotOf(*world.client, "file:///w/b.ws");
    if (root < 3)
      CHECK(b != nullptr && !b->diagnostics.empty());
    else
      CHECK(b == nullptr);  // Empty folders or a scan not yet validated.
    if (configuration) {
      const auto* tree = world.shared.documents->getDocument("file:///w/b.ws")
                             ->parseResult.value;
      CHECK(static_cast<bool>(world.client->configurationAnswer));
      if (!world.client->configurationAnswer) continue;
      world.client->configurationAnswer(
          {lsp::json::parse(R"({"validation":{"categories":["built-in"]}})")});
      b = lastSnapshotOf(*world.client, "file:///w/b.ws");
      CHECK(b != nullptr && b->diagnostics.empty());

      lsp::DidChangeConfigurationParams removed;
      removed.settings = lsp::LSPAny(lsp::json::Object{});
      world.server().didChangeConfiguration(removed);
      world.client->configurationAnswer({lsp::LSPAny(nullptr)});
      b = lastSnapshotOf(*world.client, "file:///w/b.ws");
      CHECK(b != nullptr && !b->diagnostics.empty());
      CHECK(world.shared.documents->getDocument("file:///w/b.ws")
                ->parseResult.value == tree);
    }
  }
}

// Closing a tab returns the document to its file: a clean buffer over a broken
// file leaves the file's diagnostics, and a buffer with no file leaves the
// workspace with an empty, unversioned publication.
void a_closed_tab_keeps_the_verdict_of_its_file() {
  const World world(true);
  world.disk->addFile(std::string(kUri), std::string(kBroken));
  (void)world.handshake(world.folderParams());
  world.open(kRepaired);
  const lsp::PublishDiagnosticsParams* repaired =
      lastSnapshotOf(*world.client, kUri);
  CHECK(repaired != nullptr && repaired->diagnostics.empty());

  world.close();
  const lsp::PublishDiagnosticsParams* onDisk =
      lastSnapshotOf(*world.client, kUri);
  CHECK(onDisk != nullptr && !onDisk->diagnostics.empty());
  CHECK(world.shared.documents->getDocument(kUri) != nullptr);

  const World bare;
  (void)bare.handshake();
  bare.open(kBroken);
  bare.close();
  const lsp::PublishDiagnosticsParams* gone =
      lastSnapshotOf(*bare.client, kUri);
  CHECK(gone != nullptr && gone->diagnostics.empty() &&
        !gone->version.has_value());
  CHECK(bare.shared.documents->getDocument(kUri) == nullptr);
}

// A file created outside the editor joins the workspace through the watcher,
// and its diagnostics reach the client.
void a_watched_file_joins_the_workspace() {
  const World world(true);
  (void)world.handshake(world.folderParams());
  world.disk->addFile("file:///w/c.ws", std::string(kBroken));

  lsp::DidChangeWatchedFilesParams params;
  params.changes.push_back(
      lsp::FileEvent{.uri = lsp::Uri::parse("file:///w/c.ws"),
                     .type = lsp::FileChangeType::Created});
  world.server().didChangeWatchedFiles(params);

  CHECK(world.shared.documents->getDocument("file:///w/c.ws") != nullptr);
  const lsp::PublishDiagnosticsParams* c =
      lastSnapshotOf(*world.client, "file:///w/c.ws");
  CHECK(c != nullptr && !c->diagnostics.empty());
}

// The names a workspace query answers.
std::vector<std::string> symbol_names(const World& world,
                                      std::string_view query) {
  lsp::WorkspaceSymbolParams params;
  params.query = std::string(query);
  std::vector<std::string> names;
  for (const lsp::WorkspaceSymbol& symbol :
       world.server().workspaceSymbol(params, cursiv::kNoCancel))
    names.push_back(symbol.name);
  return names;
}

void a_replaced_folder_keeps_only_live_files_and_open_buffers() {
  const World world(true);
  constexpr std::string_view folder = "file:///w/lib";
  constexpr std::string_view old = "file:///w/lib/old.ws";
  constexpr std::string_view open = "file:///w/lib/open.ws";
  world.disk->addFile(old, "datatype Old\n");
  world.disk->addFile(open, "datatype Saved\n");
  (void)world.handshake(world.folderParams());
  support::open(world.server(), open, "workspace", "datatype Buffered\n");
  world.open("entity E { f : Old }\n");
  CHECK(symbol_names(world, "Old").size() == 1);

  world.disk->erase(folder);
  world.disk->addFile("file:///w/lib/new.ws", "datatype New\n");
  lsp::DidChangeWatchedFilesParams params;
  for (const auto type :
       {lsp::FileChangeType::Deleted, lsp::FileChangeType::Created})
    params.changes.push_back({.uri = lsp::Uri::parse(folder), .type = type});
  world.server().didChangeWatchedFiles(params);

  CHECK(!world.shared.documents->hasDocument(old));
  CHECK(symbol_names(world, "Old").empty());
  CHECK(symbol_names(world, "New").size() == 1);
  CHECK(symbol_names(world, "Buffered").size() == 1);
  const auto* removed = lastSnapshotOf(*world.client, old);
  CHECK(removed && !removed->version && removed->diagnostics.empty());
  const auto* broken = lastSnapshotOf(*world.client, kUri);
  CHECK(broken && !broken->diagnostics.empty());
}

// A watched event brings in only what the scan would: not a file under a
// hidden, `node_modules` or `out` folder below the root. The folders above a
// root are not asked.
void a_watched_file_in_an_excluded_folder_stays_out() {
  const World world(true);
  (void)world.handshake(world.folderParams());
  const std::string_view evented[] = {
      "file:///w/node_modules/v.ws", "file:///w/src/node_modules/pkg/v.ws",
      "file:///w/out/o.ws", "file:///w/.cache/h.ws"};
  constexpr std::string_view kUnderFolder = "file:///w/node_modules/lib/x.ws";
  constexpr std::string_view kKept = "file:///w/src/k.ws";
  lsp::DidChangeWatchedFilesParams params;
  for (const std::string_view uri : evented) {
    world.disk->addFile(std::string(uri), "datatype Vendor\n");
    params.changes.push_back(
        lsp::FileEvent{.uri = lsp::Uri::parse(std::string(uri)),
                       .type = lsp::FileChangeType::Changed});
  }
  world.disk->addFile(std::string(kUnderFolder), "datatype Vendor\n");
  params.changes.push_back(
      lsp::FileEvent{.uri = lsp::Uri::parse("file:///w/node_modules"),
                     .type = lsp::FileChangeType::Created});
  world.disk->addFile(std::string(kKept), "datatype Kept\n");
  params.changes.push_back(
      lsp::FileEvent{.uri = lsp::Uri::parse(std::string(kKept)),
                     .type = lsp::FileChangeType::Created});
  world.server().didChangeWatchedFiles(params);

  for (const std::string_view uri : evented)
    CHECK(world.shared.documents->getDocument(uri) == nullptr);
  CHECK(world.shared.documents->getDocument(kUnderFolder) == nullptr);
  CHECK(world.shared.documents->getDocument(kKept) != nullptr);
  CHECK(symbol_names(world, "Vendor").empty());

  const World hidden(true);
  lsp::InitializeParams folders;
  folders.workspaceFolders =
      lsp::Array<lsp::WorkspaceFolder>{lsp::WorkspaceFolder{
          .uri = lsp::Uri::parse("file:///.config/w"), .name = "w"}};
  (void)hidden.handshake(folders);
  constexpr std::string_view kInside = "file:///.config/w/k.ws";
  hidden.disk->addFile(std::string(kInside), "datatype Kept\n");
  lsp::DidChangeWatchedFilesParams created;
  created.changes.push_back(
      lsp::FileEvent{.uri = lsp::Uri::parse(std::string(kInside)),
                     .type = lsp::FileChangeType::Created});
  hidden.server().didChangeWatchedFiles(created);
  CHECK(hidden.shared.documents->getDocument(kInside) != nullptr);
}

// A file outside the workspace folders closes like one inside: its saved
// content replaces the buffer, and the document stays indexed.
void a_closed_file_outside_the_folders_keeps_its_saved_content() {
  const World world(true);
  constexpr std::string_view kOutside = "file:///elsewhere/b.ws";
  world.disk->addFile(std::string(kUri), "datatype Main\n");
  world.disk->addFile(std::string(kOutside), "datatype Saved\n");
  (void)world.handshake(world.folderParams());
  CHECK(world.shared.documents->getDocument(kOutside) == nullptr);

  support::open(world.server(), kOutside, "workspace", "datatype Buffered\n");
  CHECK(symbol_names(world, "Buffered").size() == 1);
  world.close(kOutside);

  const std::shared_ptr<cursiv::Document> closed =
      world.shared.documents->getDocument(kOutside);
  CHECK(closed != nullptr && !closed->isOpen);
  CHECK(closed != nullptr &&
        closed->textDocument().getText() == "datatype Saved\n");
  CHECK(symbol_names(world, "Saved").size() == 1);
  CHECK(symbol_names(world, "Buffered").empty());
  support::change(world.server(), kOutside, 7, "datatype Saved\n");
  CHECK(closed != nullptr && closed->textDocument().version() == 0);
}

// A tab closed with nothing left unsaved keeps the document as it is built.
void a_closed_tab_with_nothing_unsaved_keeps_its_build() {
  const World world(true);
  world.disk->addFile(std::string(kUri), "datatype Saved\n");
  (void)world.handshake(world.folderParams());
  world.open("datatype Saved\n");
  const std::shared_ptr<cursiv::Document> document =
      world.shared.documents->getDocument(kUri);
  CHECK(document != nullptr && document->isOpen);
  const auto* const tree =
      document != nullptr ? document->parseResult.value : nullptr;

  world.close();
  const std::shared_ptr<cursiv::Document> closed =
      world.shared.documents->getDocument(kUri);
  CHECK(closed == document && closed != nullptr && !closed->isOpen);
  CHECK(closed != nullptr && tree != nullptr &&
        closed->parseResult.value == tree);
  CHECK(symbol_names(world, "Saved").size() == 1);
}

// A tab closed over a file that cannot be read, or that the file system
// cannot tell of, keeps the document with its buffer: only a file known to
// be gone takes its document with it.
void a_closed_tab_whose_file_cannot_be_read_stays() {
  struct Failing final : cursiv::MemoryFileSystemProvider {
    bool unreadable = false;
    bool untold = false;
    [[nodiscard]] bool exists(std::string_view uri) const override {
      if (untold) throw cursiv::FileSystemError("cannot tell");
      return MemoryFileSystemProvider::exists(uri);
    }
    [[nodiscard]] std::string readFile(std::string_view uri) const override {
      if (unreadable) throw cursiv::FileSystemError("cannot read");
      return MemoryFileSystemProvider::readFile(uri);
    }
  };
  for (const bool untold : {false, true}) {
    World world;
    auto disk = std::make_unique<Failing>();
    Failing* const files = disk.get();
    files->addFile(std::string(kUri), "datatype Saved\n");
    world.shared.fileSystemProvider = std::move(disk);
    (void)world.handshake(world.folderParams());
    world.open("datatype Buffered\n");
    CHECK(symbol_names(world, "Buffered").size() == 1);

    (untold ? files->untold : files->unreadable) = true;
    world.close();
    const std::shared_ptr<cursiv::Document> closed =
        world.shared.documents->getDocument(kUri);
    CHECK(closed != nullptr && !closed->isOpen);
    CHECK(closed != nullptr &&
          closed->textDocument().getText() == "datatype Buffered\n");
    CHECK(symbol_names(world, "Buffered").size() == 1);
  }
}

// A buffer the file system cannot name (`untitled:` with the local provider)
// still closes, and with no saved file it leaves the workspace: its symbols
// go, and references to it break.
void a_closed_untitled_buffer_leaves_the_workspace() {
  World world;
  world.shared.fileSystemProvider =
      std::make_unique<cursiv::LocalFileSystemProvider>();
  (void)world.handshake();
  constexpr std::string_view kUntitled = "untitled:Unsaved-1";
  support::open(world.server(), kUntitled, "workspace", "datatype Ghost\n");
  world.open("entity A { x : Ghost }\n");
  lsp::DefinitionParams definition;
  definition.textDocument.uri = lsp::Uri::parse(std::string(kUri));
  definition.position = {0, 16};
  const auto before = world.server().definition(definition, cursiv::kNoCancel);
  CHECK(before.size() == 1 && before.front().targetUri.toString() == kUntitled);

  bool closed = true;
  try {
    world.close(kUntitled);
  } catch (const cursiv::FileSystemError&) {
    closed = false;
  }
  CHECK(closed);
  CHECK(world.shared.documents->getDocument(kUntitled) == nullptr);
  CHECK(symbol_names(world, "Ghost").empty());
  CHECK(world.server().definition(definition, cursiv::kNoCancel).empty());
  const lsp::PublishDiagnosticsParams* gone =
      lastSnapshotOf(*world.client, kUntitled);
  CHECK(gone != nullptr && gone->diagnostics.empty());
  const lsp::PublishDiagnosticsParams* broken =
      lastSnapshotOf(*world.client, kUri);
  CHECK(broken != nullptr && !broken->diagnostics.empty());
}

// Answers a keystroke on its one trigger character with an edit holding the
// typed character.
struct KeystrokeFormatter final : cursiv::Formatter {
  std::string trigger;
  explicit KeystrokeFormatter(std::string ch) : trigger(std::move(ch)) {}

  [[nodiscard]] std::vector<lsp::TextEdit> formatDocument(
      const cursiv::Document&, const lsp::DocumentFormattingParams&,
      const cursiv::CancellationToken&) const override {
    return {};
  }
  [[nodiscard]] std::vector<lsp::TextEdit> formatDocumentRange(
      const cursiv::Document&, const lsp::DocumentRangeFormattingParams&,
      const cursiv::CancellationToken&) const override {
    return {};
  }
  [[nodiscard]] std::vector<lsp::TextEdit> formatDocumentOnType(
      const cursiv::Document&,
      const lsp::DocumentOnTypeFormattingParams& params,
      const cursiv::CancellationToken&) const override {
    return {lsp::TextEdit{.range = {}, .newText = params.ch}};
  }
  [[nodiscard]] std::optional<lsp::DocumentOnTypeFormattingOptions>
  formatOnTypeOptions() const noexcept override {
    return lsp::DocumentOnTypeFormattingOptions{.firstTriggerCharacter =
                                                    trigger};
  }
};

// The on-type characters are a union over the languages, like the completion
// and signature ones, since the session announces one set. Each language
// still answers only the characters it named.
void the_on_type_triggers_are_a_union_over_the_languages() {
  World world;
  world.ws->formatter = std::make_unique<KeystrokeFormatter>("}");
  (void)support::add_language<cursiv::LspServices>(
      world.shared, {"second", {".second"}, {}},
      ws::generated::Workspace::createParser(),
      ws::generated::Workspace::createAstReflection(),
      [](cursiv::LspServices& second) {
        second.formatter = std::make_unique<KeystrokeFormatter>(";");
      });

  const lsp::InitializeResult result = world.handshake();
  const auto& announced = result.capabilities.documentOnTypeFormattingProvider;
  CHECK(announced.has_value() && announced->firstTriggerCharacter == "}" &&
        announced->moreTriggerCharacter ==
            std::optional<lsp::Array<lsp::String>>{{";"}});

  constexpr std::string_view kSecond = "file:///w/b.second";
  world.open("entity A { }\n");
  support::open(world.server(), kSecond, "second", "entity B { }\n");
  const auto typed = [&](std::string_view uri, std::string ch) {
    lsp::DocumentOnTypeFormattingParams params;
    params.textDocument.uri = lsp::Uri::parse(std::string(uri));
    params.ch = std::move(ch);
    return world.server().onTypeFormatting(params, cursiv::kNoCancel).size();
  };
  CHECK(typed(kUri, "}") == 1);
  CHECK(typed(kUri, ";") == 0);
  CHECK(typed(kSecond, ";") == 1);
  CHECK(typed(kSecond, "}") == 0);
}

// The scan is a protected write. A document update installs its text
// whatever arrives behind it, and leaves its build to the next one.
void only_the_scan_is_a_protected_write() {
  const World world(true);
  (void)world.handshake(world.folderParams());
  world.open(kBroken);
  world.change(2, kRepaired);
  world.close();
  lsp::DidChangeWatchedFilesParams params;
  params.changes.push_back(
      lsp::FileEvent{.uri = lsp::Uri::parse(std::string(kUri)),
                     .type = lsp::FileChangeType::Changed});
  world.server().didChangeWatchedFiles(params);

  using enum cursiv::WorkspaceLock::WriteMode;
  CHECK(world.lock->modes.size() >= 5);
  for (std::size_t i = 0; i < world.lock->modes.size(); ++i)
    CHECK(world.lock->modes[i] == (i == 0 ? Protected : Supersedable));
}

// Opening a file with the text the scan already read installs nothing but
// still builds, so the client gets diagnostics after the open, clean or not.
void an_open_on_known_bytes_still_builds() {
  const World world(true);
  world.disk->addFile(std::string(kUri), std::string(kRepaired));
  (void)world.handshake(world.folderParams());
  const std::shared_ptr<cursiv::Document> document =
      world.shared.documents->getDocument(kUri);
  CHECK(document != nullptr);
  world.shared.workspaceLock->write([&](const cursiv::CancellationToken&) {
    world.shared.documentBuilder->resetToState(*document,
                                               cursiv::DocumentState::Changed);
  });
  CHECK(document->state.load() == cursiv::DocumentState::Changed);

  std::size_t before = world.client->published.size();
  world.open(kRepaired);
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
  CHECK(world.client->published.size() == before + 1);
  const lsp::PublishDiagnosticsParams* opened = lastSnapshot(*world.client);
  CHECK(opened != nullptr && opened->diagnostics.empty() &&
        opened->version == 1);

  // Same text, new version: nothing is rebuilt, and the clean result is
  // published with the client's latest version.
  before = world.client->published.size();
  world.change(2, kRepaired);
  CHECK(world.client->published.size() == before + 1);
  const lsp::PublishDiagnosticsParams* republished =
      lastSnapshot(*world.client);
  CHECK(republished != nullptr && republished->diagnostics.empty() &&
        republished->version == 2);

  struct CutValidation final : cursiv::DocumentPhaseListener {
    cursiv::WorkspaceLock& lock;
    bool cut = false;
    explicit CutValidation(cursiv::WorkspaceLock& value) : lock(value) {}
    void onDocumentPhase(cursiv::Document&, cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (reached == cursiv::DocumentState::Validated && !cut) {
        cut = true;
        lock.cancelWrite();
      }
    }
  };
  const World cutWorld(true);
  constexpr std::string_view kScanned = "file:///w/b.ws";
  cutWorld.disk->addFile(std::string(kScanned), "datatype Other\n");
  CutValidation cut(*cutWorld.shared.workspaceLock);
  cutWorld.shared.documentBuilder->addDocumentPhaseListener(cut);
  (void)cutWorld.handshake(cutWorld.folderParams());
  cutWorld.shared.documentBuilder->removeDocumentPhaseListener(cut);
  CHECK(cut.cut);
  CHECK(cutWorld.shared.documents->getDocument(kScanned)->state.load() ==
        cursiv::DocumentState::Validated);
  CHECK(lastSnapshotOf(*cutWorld.client, kScanned) == nullptr);
  cutWorld.open(kRepaired);
  const lsp::PublishDiagnosticsParams* cleanSnapshot =
      lastSnapshotOf(*cutWorld.client, kScanned);
  CHECK(cleanSnapshot != nullptr && cleanSnapshot->diagnostics.empty());
}

// A command runs with no lock held, so one that writes to the workspace
// returns instead of waiting on itself.
struct WritingCommands final : cursiv::AbstractExecuteCommandHandler {
  cursiv::SharedLspServices& shared;
  explicit WritingCommands(cursiv::SharedLspServices& s) : shared(s) {}

 protected:
  void registerCommands(
      const cursiv::ExecuteCommandAcceptor& acceptor) const override {
    acceptor(
        "cursiv.write",
        [this](const lsp::LSPArray&,
               const cursiv::CancellationToken&) -> std::optional<lsp::LSPAny> {
          bool ran = false;
          shared.workspaceLock->write(
              [&](const cursiv::CancellationToken&) { ran = true; });
          return lsp::LSPAny(ran);
        });
  }
};

void a_command_may_write_to_the_workspace() {
  World world;
  world.shared.executeCommandHandler =
      std::make_unique<WritingCommands>(world.shared);
  (void)world.handshake();
  lsp::ExecuteCommandParams params;
  params.command = "cursiv.write";
  const std::optional<lsp::LSPAny> answer =
      world.server().executeCommand(params, cursiv::kNoCancel);
  CHECK(answer.has_value() && answer->isBoolean() && answer->boolean());
}

// The watcher is registered only with a client that said it accepts one.
void the_watcher_follows_the_clients_capability() {
  const World silent;
  (void)silent.handshake();
  CHECK(silent.client->registered.empty());

  const World world;
  lsp::InitializeParams params;
  lsp::WorkspaceClientCapabilities workspace;
  lsp::DidChangeWatchedFilesClientCapabilities watched;
  watched.dynamicRegistration = true;
  workspace.didChangeWatchedFiles = std::move(watched);
  params.capabilities.workspace = std::move(workspace);
  (void)world.handshake(params);
  CHECK(world.client->registered.size() == 1);
  CHECK(!world.client->registered.empty() &&
        world.client->registered.front().registrations.front().method ==
            "workspace/didChangeWatchedFiles");
}

}  // namespace

void run() {
  the_installed_defaults_leave_no_slot_missing();
  the_handshake_promises_only_what_is_installed();
  the_handshake_announces_the_colours_a_language_installs();
  the_colour_legends_merge_over_the_languages();
  the_completion_triggers_are_the_providers_own();
  the_completion_context_reaches_the_hooks();
  each_declaration_of_a_name_reaches_the_item_hook();
  completion_edits_follow_insert_replace_support();
  hover_and_completion_follow_their_own_format_preferences();
  virtual_content_waits_for_the_workspace_scan(false);
  virtual_content_waits_for_the_workspace_scan(true);
  a_closed_virtual_document_stays();
  the_file_operations_are_the_handlers_own();
  an_edit_republishes_what_it_repaired();
  a_failed_export_publishes_diagnostics_until_the_edit_that_repairs_it();
  a_change_applies_whole_texts_and_ranged_edits_in_order();
  opening_parses_once_and_unchanged_edits_keep_the_tree();
  a_code_action_keeps_the_document_changes_it_wrote();
  deferred_actions_and_lenses_resolve_on_their_document();
  a_rename_versions_each_open_document();
  requests_use_the_language_attached_to_an_untitled_document();
  opening_can_override_the_language_of_an_existing_document();
  opening_uses_the_document_factorys_construction_hook();
  a_query_finds_the_declarations_of_the_workspace();
  a_ready_outline_needs_only_one_read();
  a_reference_request_does_not_wait_on_a_built_document();
  references_do_not_wait_for_validation();
  a_host_chooses_the_state_a_request_waits_for();
  a_request_on_an_unknown_document_answers_empty();
  a_command_is_promised_and_answered_only_with_its_handler();
  a_scanned_document_publishes_without_a_tab();
  a_closed_tab_keeps_the_verdict_of_its_file();
  a_watched_file_joins_the_workspace();
  a_replaced_folder_keeps_only_live_files_and_open_buffers();
  a_watched_file_in_an_excluded_folder_stays_out();
  a_closed_file_outside_the_folders_keeps_its_saved_content();
  a_closed_tab_with_nothing_unsaved_keeps_its_build();
  a_closed_tab_whose_file_cannot_be_read_stays();
  a_closed_untitled_buffer_leaves_the_workspace();
  the_on_type_triggers_are_a_union_over_the_languages();
  only_the_scan_is_a_protected_write();
  an_open_on_known_bytes_still_builds();
  a_command_may_write_to_the_workspace();
  the_watcher_follows_the_clients_capability();
  the_save_notifications_reach_the_handler();
  a_notebook_syncs_its_cells_as_documents();
  a_failing_notebook_still_moves_its_cells();
  replacing_every_cell_is_linear_in_the_cells();
  a_refused_allocation_leaves_the_notebook_index_whole();
  an_update_always_reaches_a_build();
  a_failed_build_is_shown_once_until_one_succeeds();
  a_failed_publication_is_retried_by_the_next_build();
  a_failed_removal_is_sent_again();
  a_relinked_document_is_not_cleared_before_its_verdict();
  a_local_edit_does_not_read_unrelated_announcements();
  a_refused_record_is_still_published();
  a_refused_hook_leaves_no_listener();
}

}  // namespace language_server

namespace language_server_runtime {

namespace {
using namespace std::chrono_literals;
struct Channel {
  std::mutex mutex;
  std::condition_variable ready;
  std::string bytes;
  bool closed = false;
  void close() {
    const std::lock_guard lock(mutex);
    closed = true;
    ready.notify_all();
  }
};
struct Stream final : lsp::io::Stream {
  Channel& input;
  Channel& output;
  Stream(Channel& in, Channel& out) : input(in), output(out) {}
  void read(char* buffer, std::size_t size) override {
    std::unique_lock lock(input.mutex);
    input.ready.wait(
        lock, [&] { return input.closed || input.bytes.size() >= size; });
    if (input.bytes.size() < size) throw lsp::io::Error("closed test stream");
    std::memcpy(buffer, input.bytes.data(), size);
    input.bytes.erase(0, size);
  }
  void write(const char* buffer, std::size_t size) override {
    const std::lock_guard lock(output.mutex);
    if (output.closed) throw lsp::io::Error("closed test stream");
    output.bytes.append(buffer, size);
    output.ready.notify_all();
  }
};
struct StopLock final : cursiv::DefaultWorkspaceLock {
  std::latch stopped{1};
  std::atomic<bool> notified{false};
  std::atomic<int> cancels{0};
  std::function<void()> beforeCancel;
  void cancelWrite() noexcept override {
    if (beforeCancel) beforeCancel();
    cursiv::DefaultWorkspaceLock::cancelWrite();
    ++cancels;
    cancels.notify_all();
    if (!notified.exchange(true)) stopped.count_down();
  }
  void awaitCancels(int count) {
    for (int seen = cancels.load(); seen < count; seen = cancels.load())
      cancels.wait(seen);
  }
};
struct Server final : cursiv::DefaultLanguageServer {
  cursiv::SharedLspServices& shared;
  explicit Server(cursiv::SharedLspServices& services)
      : DefaultLanguageServer(services), shared(services) {}
  std::latch entered{1};
  std::latch release{1};
  std::promise<void> writeStarted;
  bool writeOnOpen = false;
  std::atomic<bool> openCancelled{false};
  mutable std::atomic<unsigned> symbols{0};
  std::promise<std::string> foldersAdded;
  bool refuseFirstInitialize = false;
  lsp::InitializeResult initialize(const lsp::InitializeParams&) override {
    if (std::exchange(refuseFirstInitialize, false))
      throw std::runtime_error("not now");
    return {};
  }
  void didChangeWorkspaceFolders(
      const lsp::DidChangeWorkspaceFoldersParams& params) override {
    foldersAdded.set_value(params.event.added.front().name);
  }
  void didOpen(const lsp::DidOpenTextDocumentParams&) override {
    if (writeOnOpen) {
      shared.workspaceLock->write(
          [&](const cursiv::CancellationToken& token) {
            shared.workspaceLock->allowImmediateReads();
            entered.count_down();
            writeStarted.set_value();
            release.wait();
            openCancelled = token.stop_requested();
          },
          cursiv::WorkspaceLock::WriteMode::Protected);
      return;
    }
    entered.count_down();
    release.wait();
  }
  // When set, the outline runs it before answering.
  std::function<void()> holdSymbols;
  mutable std::latch symbolHeld{1};
  std::vector<lsp::DocumentSymbol> documentSymbol(
      const lsp::DocumentSymbolParams&,
      const cursiv::CancellationToken&) const override {
    if (holdSymbols) {
      symbolHeld.count_down();
      holdSymbols();
    }
    ++symbols;
    return outline();
  }
  // `Outer` holds `Inner`, which holds `Deep`; `Next` stands beside `Outer`.
  static std::vector<lsp::DocumentSymbol> outline() {
    const auto symbol = [](std::string name, lsp::Range range) {
      lsp::DocumentSymbol out;
      out.name = std::move(name);
      out.kind = lsp::SymbolKindEnum(lsp::SymbolKind::Class);
      out.range = range;
      out.selectionRange = {range.start, range.start};
      return out;
    };
    lsp::DocumentSymbol inner = symbol("Inner", {{1, 2}, {2, 3}});
    inner.children.emplace().push_back(symbol("Deep", {{2, 4}, {2, 8}}));
    lsp::DocumentSymbol outer = symbol("Outer", {{0, 0}, {3, 1}});
    outer.children.emplace().push_back(std::move(inner));
    std::vector<lsp::DocumentSymbol> top;
    top.push_back(std::move(outer));
    top.push_back(symbol("Next", {{4, 0}, {4, 9}}));
    return top;
  }
  // A quick fix with an edit, a bare command, and a disabled command. Asked
  // on line 1, only the quick fix.
  std::vector<lsp::CodeAction> codeAction(
      const lsp::CodeActionParams& params,
      const cursiv::CancellationToken&) const override {
    lsp::CodeAction fix;
    fix.title = "Fix";
    fix.kind = lsp::CodeActionKindEnum(lsp::CodeActionKind::QuickFix);
    fix.edit = lsp::WorkspaceEdit{};
    if (params.range.start.line == 1) return {fix};
    lsp::CodeAction run;
    run.title = "Run";
    run.command = lsp::Command{.title = "Run it", .command = "cursiv.run"};
    lsp::CodeAction disabled = run;
    disabled.title = "Not now";
    disabled.disabled = lsp::CodeActionDisabled{.reason = "busy"};
    return {fix, run, disabled};
  }
  static std::vector<lsp::LocationLink> navigation() {
    return {{.targetUri = lsp::Uri::parse("file:///target.ws"),
             .targetRange = {{3, 0}, {3, 20}},
             .targetSelectionRange = {{3, 5}, {3, 9}},
             .originSelectionRange = lsp::Range{{1, 2}, {1, 4}}}};
  }
  std::vector<lsp::LocationLink> definition(
      const lsp::DefinitionParams&,
      const cursiv::CancellationToken&) const override {
    return navigation();
  }
  std::vector<lsp::LocationLink> declaration(
      const lsp::DeclarationParams&,
      const cursiv::CancellationToken&) const override {
    return navigation();
  }
  std::vector<lsp::LocationLink> typeDefinition(
      const lsp::TypeDefinitionParams&,
      const cursiv::CancellationToken&) const override {
    return navigation();
  }
  std::vector<lsp::LocationLink> implementation(
      const lsp::ImplementationParams&,
      const cursiv::CancellationToken&) const override {
    return navigation();
  }
};
struct Session {
  cursiv::SharedLspServices shared;
  Channel requests, responses;
  Stream serverStream{requests, responses};
  Stream clientStream{responses, requests};
  lsp::Connection client{clientStream};
  Server* server;
  StopLock* lock;
  std::future<int> running;
  explicit Session(const std::function<void(Server&)>& before = {}) {
    cursiv::installDefaultSharedLspServices(shared);
    auto heldLock = std::make_unique<StopLock>();
    lock = heldLock.get();
    shared.workspaceLock = std::move(heldLock);
    auto held = std::make_unique<Server>(shared);
    server = held.get();
    if (before) before(*server);
    shared.languageServer = std::move(held);
    running = std::async(std::launch::async, [&] {
      return cursiv::startLanguageServer(shared, serverStream);
    });
  }
  void request(int id, std::string_view method,
               std::string_view params = "{}") {
    auto sender = client.request(method, lsp::json::Integer(id));
    sender.writeParams(lsp::json::parse(params));
    sender.submit();
  }
  void notify(std::string_view method, std::string_view params = "{}") {
    auto sender = client.notification(method);
    sender.writeParams(lsp::json::parse(params));
    sender.submit();
  }
  auto answer() {
    return std::async(std::launch::async, [&] {
      auto message = client.readMessage();
      return std::get<lsp::jsonrpc::Response>(
          std::get<lsp::jsonrpc::Message>(std::move(message)));
    });
  }
  void initialize(std::string_view capabilities = "{}") {
    request(1, "initialize",
            std::string(R"({"processId":null,"rootUri":null,"capabilities":)") +
                std::string(capabilities) + "}");
    CHECK(!answer().get().error.has_value());
  }
  void open() {
    notify(
        "textDocument/didOpen",
        R"({"textDocument":{"uri":"untitled:one","languageId":"test","version":1,"text":"x"}})");
    server->entered.wait();
  }
  void prepareEditWorkspace(bool neighbour) {
    // Scanned: an edit queued from here cancels the write in flight.
    shared.workspaceManager->initializeWorkspace({}, cursiv::kNoCancel);
    shared.workspaceLock->write([&](const cursiv::CancellationToken& token) {
      const auto open = shared.documentFactory->create(
          cursiv::TextDocument::create("untitled:one", "workspace", 1, "x"));
      open->isOpen = true;
      shared.documents->addDocument(open);
      if (!neighbour) return;
      const auto built =
          shared.documentFactory->create(cursiv::TextDocument::create(
              "untitled:two", "workspace", 1, "datatype T\n"));
      shared.documents->addDocument(built);
      cursiv::Document* const documents[] = {built.get()};
      shared.documentBuilder->build(documents, token);
    });
  }
  ~Session() {
    requests.close();
    if (running.valid()) running.wait();
    responses.close();
  }
};

// A document's text need not be UTF-8, but a message must be: quoted text is
// sent with invalid bytes replaced, and the header counts the bytes sent.
void a_message_on_the_wire_is_well_formed() {
  Session s([](Server& server) {
    server.onRequest("x/echo",
                     [](const lsp::LSPAny& value,
                        const cursiv::CancellationToken&) { return value; });
  });
  s.initialize();
  int id = 2;
  for (const auto& [sent, read] :
       {std::pair<std::string_view, std::string_view>{"[\"Mod\xE8le\"]",
                                                      "\"Mod\xEF\xBF\xBDle\""},
        {"[\"\xE2\x82 x\"]", "\"\xEF\xBF\xBD x\""},
        {"[\"caf\xC3\xA9\"]", "\"caf\xC3\xA9\""}}) {
    s.request(id++, "x/echo", sent);
    const auto reply = s.answer().get();
    CHECK(lsp::json::stringify(reply.result.value_or(nullptr)) == read);
  }
}

// A handler may settle its options from the client's capabilities: what the
// handshake announces is what the session answers.
void file_operations_announced_at_the_handshake_are_routed() {
  struct Files final : cursiv::FileOperationHandler {
    lsp::FileOperationOptions options;
    [[nodiscard]] const lsp::FileOperationOptions& fileOperationOptions()
        const noexcept override {
      return options;
    }
  };
  Files* files = nullptr;
  Session s([&](Server& server) {
    auto held = std::make_unique<Files>();
    files = held.get();
    server.shared.fileOperationHandler = std::move(held);
    server.onInitialize([&](const lsp::InitializeParams&) {
      files->options.willRename = lsp::FileOperationRegistrationOptions{};
    });
  });
  s.initialize();
  s.request(2, "workspace/willRenameFiles", R"({"files":[]})");
  const auto reply = s.answer().get();
  CHECK(!reply.error.has_value());
}

// Methods the protocol does not define reach the language like standard ones:
// refused or dropped outside the session, including after a failed
// `initialize`, and given the value the client sent.
void custom_methods_reach_the_language() {
  // A throwing notification is reported to the sink; the session goes on.
  struct FailedNotes final : cursiv::ObservabilitySink {
    std::mutex m;
    std::condition_variable told;
    std::vector<std::string> said;
    void publish(const cursiv::Observation& observation) noexcept override {
      if (observation.code != cursiv::ObservationCode::NotificationThrew)
        return;
      try {
        const std::scoped_lock lock(m);
        said.push_back(observation.message);
        told.notify_all();
      } catch (...) {  // NOLINT(bugprone-empty-catch): the check reads `said`
      }
    }
  };
  FailedNotes* failed = nullptr;
  std::promise<std::string> received;
  Session s([&](Server& server) {
    auto sink = std::make_unique<FailedNotes>();
    failed = sink.get();
    server.shared.observabilitySink = std::move(sink);
    server.refuseFirstInitialize = true;
    server.onRequest("x/echo",
                     [](const lsp::LSPAny& value,
                        const cursiv::CancellationToken&) { return value; });
    server.onNotification("x/note", [&](const lsp::LSPAny& value) {
      received.set_value(lsp::json::stringify(value));
    });
    server.onNotification("x/fail", [](const lsp::LSPAny&) {
      throw std::runtime_error("note failed");
    });
  });
  s.request(2, "x/echo", "[1]");
  const auto refused = s.answer().get();
  CHECK(refused.error.has_value() && refused.error->code == -32002);
  s.notify("x/note", "[0]");
  s.request(1, "initialize",
            R"({"processId":null,"rootUri":null,"capabilities":{}})");
  CHECK(s.answer().get().error.has_value());
  s.notify("x/note", "[1]");
  s.request(2, "x/echo", "[1]");
  const auto stillRefused = s.answer().get();
  CHECK(stillRefused.error.has_value() && stillRefused.error->code == -32002);
  s.initialize();

  const auto read = [&] {
    const auto reply = s.answer().get();
    CHECK(!reply.error.has_value());
    return lsp::json::stringify(reply.result.value_or(nullptr));
  };
  s.request(3, "x/echo", R"(["a"])");
  CHECK(read() == R"("a")");
  s.request(4, "x/echo", R"([["a"]])");
  CHECK(read() == R"(["a"])");
  s.request(5, "x/echo", R"([1,2])");
  CHECK(read() == R"([1,2])");
  s.request(6, "x/echo", R"({"k":1})");
  CHECK(read() == R"({"k":1})");
  {
    auto sender = s.client.request("x/echo", lsp::json::Integer(7));
    sender.submit();
  }
  CHECK(read() == "null");
  s.request(8, "x/unknown");
  const auto unknown = s.answer().get();
  CHECK(unknown.error.has_value() && unknown.error->code == -32601);

  s.notify("x/fail", "[0]");
  s.notify("x/note", R"(["b"])");
  CHECK(received.get_future().get() == R"("b")");
  {
    const std::scoped_lock lock(failed->m);
    CHECK(failed->said ==
          std::vector<std::string>{"x/fail threw: note failed"});
  }
  s.notify(
      "workspace/didChangeWorkspaceFolders",
      R"({"event":{"added":[{"uri":"file:///a","name":"a"}],"removed":[]}})");
  CHECK(s.server->foldersAdded.get_future().get() == "a");
  // A second one finds its promise set and throws: the sink names the method.
  s.notify(
      "workspace/didChangeWorkspaceFolders",
      R"({"event":{"added":[{"uri":"file:///b","name":"b"}],"removed":[]}})");
  {
    std::unique_lock lock(failed->m);
    failed->told.wait_for(lock, std::chrono::seconds(30),
                          [&] { return failed->said.size() == 2; });
    CHECK(failed->said.size() == 2 &&
          failed->said.back().starts_with(
              "workspace/didChangeWorkspaceFolders threw: "));
  }

  // What the language sends is what a client of its own reads.
  const auto next = [&] {
    return std::async(std::launch::async, [&] {
      auto message = s.client.readMessage();
      return std::get<lsp::jsonrpc::Request>(
          std::get<lsp::jsonrpc::Message>(std::move(message)));
    });
  };
  s.shared.languageClient->sendNotification("x/out", std::string("v"));
  const auto out = next().get();
  CHECK(out.method == "x/out" && out.params.has_value() &&
        lsp::json::stringify(*out.params) == R"(["v"])");
  s.shared.languageClient->sendNotification("x/none");
  const auto none = next().get();
  CHECK(none.method == "x/none" && !none.params.has_value());

  std::promise<std::string> replied;
  s.shared.languageClient->sendRequest(
      "x/ask", lsp::json::Object{}, [&](lsp::LSPAny value) {
        replied.set_value(lsp::json::stringify(value));
      });
  const auto asked = next().get();
  CHECK(asked.method == "x/ask" && asked.id.has_value());
  {
    auto sender = s.client.response(*asked.id);
    sender.writeData(std::string("yes"));
    sender.submit();
  }
  // The reply is read on the session's loop, which runs on the client's next
  // message.
  s.notify("x/idle");
  CHECK(replied.get_future().get() == R"("yes")");

  // A throwing reply handler is reported to the sink, as a notification is.
  s.shared.languageClient->sendRequest(
      "x/ask", lsp::json::Object{},
      [](lsp::LSPAny) { throw std::runtime_error("reply failed"); });
  const auto failing = next().get();
  CHECK(failing.id.has_value());
  if (!failing.id.has_value()) return;
  {
    auto sender = s.client.response(*failing.id);
    sender.writeData(std::string("no"));
    sender.submit();
  }
  // The next message reads the reply; its handler runs on the writer, which
  // no request waits for, so the sink is waited on.
  s.request(9, "x/echo", "[1]");
  CHECK(read() == "1");
  {
    std::unique_lock lock(failed->m);
    const auto reported = [&] {
      return std::ranges::find(failed->said,
                               "the client's reply threw: reply failed") !=
             failed->said.end();
    };
    failed->told.wait_for(lock, std::chrono::seconds(30), reported);
    CHECK(reported());
  }
}

// A message the language sends on its own waits for the session, like the
// protocol's own: it is dropped before `initialize` is answered and after
// `shutdown`.
void custom_messages_wait_for_the_session() {
  Session s;
  // How many messages come before the next response.
  const auto messages_before_a_response = [&] {
    for (int messages = 0;; ++messages) {
      auto message = s.client.readMessage();
      const auto* const one = std::get_if<lsp::jsonrpc::Message>(&message);
      if (one != nullptr &&
          std::holds_alternative<lsp::jsonrpc::Response>(*one))
        return messages;
    }
  };
  // Refused, but read: the client is installed by then.
  s.request(2, "x/echo");
  CHECK(messages_before_a_response() == 0);
  s.shared.languageClient->sendNotification("x/early");
  s.shared.languageClient->sendRequest("x/early", lsp::json::Object{}, {});
  s.request(1, "initialize",
            R"({"processId":null,"rootUri":null,"capabilities":{}})");
  CHECK(messages_before_a_response() == 0);
  s.request(3, "shutdown");
  CHECK(messages_before_a_response() == 0);
  s.shared.languageClient->sendNotification("x/late");
  s.request(4, "x/echo");
  CHECK(messages_before_a_response() == 0);
  s.notify("exit");
  CHECK(s.running.get() == 0);
}

// A handler's failure of any kind is answered as an internal error, and the
// session goes on.
void a_failure_of_any_kind_is_answered() {
  Session s([](Server& server) {
    server.onRequest("x/odd",
                     [](const lsp::LSPAny&,
                        const cursiv::CancellationToken&) -> lsp::LSPAny {
                       throw 42;  // NOLINT(hicpp-exception-baseclass)
                     });
  });
  s.initialize();
  s.request(2, "x/odd");
  const auto reply = s.answer().get();
  CHECK(reply.error.has_value() && reply.error->code == -32603);
  s.request(3, "shutdown");
  CHECK(!s.answer().get().error.has_value());
  s.notify("exit");
  CHECK(s.running.get() == 0);
}

// Answer shapes follow the accepted `initialize`: a failed attempt that asked
// for a symbol tree does not affect a retry that did not.
void a_retried_initialize_keeps_only_its_own_shapes() {
  Session s([](Server& server) { server.refuseFirstInitialize = true; });
  s.request(
      1, "initialize",
      R"({"processId":null,"rootUri":null,"capabilities":{"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":true}}}})");
  CHECK(s.answer().get().error.has_value());
  s.initialize();
  s.request(2, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":"file:///source.ws"}})");
  const auto outline = s.answer().get();
  CHECK(outline.result.has_value() && outline.result->isArray() &&
        outline.result->array().size() == 4);
  s.request(3, "shutdown");
  CHECK(!s.answer().get().error.has_value());
  s.notify("exit");
  CHECK(s.running.get() == 0);
}

void an_answer_computing_as_the_stream_dies_reads_a_live_session() {
  Session s;
  // Answered once the session is coming down: its writer stopped, the
  // endpoint's threads not joined yet.
  s.server->holdSymbols = [lock = s.lock] {
    lock->stopped.wait();
    std::this_thread::sleep_for(50ms);
  };
  s.initialize(
      R"({"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":true}}})");
  s.request(2, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":"file:///source.ws"}})");
  s.server->symbolHeld.wait();
  s.requests.close();
  CHECK(s.running.get() == 1);
  CHECK(s.server->symbols == 1);
}

void shutdown_obeys_the_handshake() {
  for (unsigned mode = 0; mode != 4; ++mode) {
    Session s;
    s.request(1, "shutdown");
    auto reply = s.answer().get();
    CHECK(reply.error.has_value() && reply.error->code == -32002);
    const std::string_view capabilities[] = {
        "{}",
        R"({"textDocument":{"definition":{"linkSupport":false},"declaration":{"linkSupport":false},"typeDefinition":{"linkSupport":false},"implementation":{"linkSupport":false}}})",
        R"({"textDocument":{"definition":{"linkSupport":true},"declaration":{"linkSupport":false},"typeDefinition":{"linkSupport":false},"implementation":{"linkSupport":true}}})",
        R"({"textDocument":{"definition":{"linkSupport":false},"declaration":{"linkSupport":true},"typeDefinition":{"linkSupport":true},"implementation":{"linkSupport":false}}})"};
    s.initialize(capabilities[mode]);
    const std::string_view methods[] = {
        "textDocument/definition", "textDocument/declaration",
        "textDocument/typeDefinition", "textDocument/implementation"};
    for (unsigned method = 0; method != 4; ++method) {
      s.request(
          10 + method, methods[method],
          R"({"textDocument":{"uri":"file:///source.ws"},"position":{"line":1,"character":2}})");
      const auto answer = s.answer().get();
      CHECK(answer.result.has_value() && answer.result->isArray() &&
            answer.result->array().size() == 1);
      if (!answer.result.has_value() || !answer.result->isArray() ||
          answer.result->array().size() != 1)
        continue;
      const auto& target = answer.result->array().front().object();
      const bool links = (mode == 2 && (method == 0 || method == 3)) ||
                         (mode == 3 && (method == 1 || method == 2));
      CHECK(target.contains(links ? "targetUri" : "uri"));
      CHECK(target.contains("originSelectionRange") == links);
      const auto range = target.find(links ? "targetSelectionRange" : "range");
      CHECK(range != nullptr);
      if (range != nullptr)
        CHECK(
            range->object().get("start").object().get("character").integer() ==
            5);
    }
    s.request(2, "shutdown");
    CHECK(!s.answer().get().error.has_value());
    s.request(3, "shutdown");
    reply = s.answer().get();
    CHECK(reply.error.has_value() && reply.error->code == -32600);
    s.notify("exit");
    CHECK(s.running.get() == 0);
  }
}

// The outline and code actions take the shapes the client reads: the symbol
// tree and action literals, or the flat list with parent names and bare
// commands.
void answers_take_the_shapes_the_client_reads() {
  const std::string_view capabilities[] = {
      "{}",
      R"({"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":false},"codeAction":{"dynamicRegistration":true}}})",
      R"({"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":true},"codeAction":{"codeActionLiteralSupport":{"codeActionKind":{"valueSet":["quickfix"]}}}}})"};
  for (unsigned mode = 0; mode != 3; ++mode) {
    const bool rich = mode == 2;
    Session s;
    s.initialize(capabilities[mode]);

    s.request(2, "textDocument/documentSymbol",
              R"({"textDocument":{"uri":"file:///source.ws"}})");
    const auto outline = s.answer().get();
    CHECK(outline.result.has_value() && outline.result->isArray());
    if (outline.result.has_value() && outline.result->isArray()) {
      const auto& symbols = outline.result->array();
      const auto name = [&](std::size_t i) {
        return symbols[i].object().get("name").string();
      };
      if (rich) {
        CHECK(symbols.size() == 2 && name(0) == "Outer" && name(1) == "Next");
        CHECK(symbols.front().object().contains("children"));
      } else {
        CHECK(symbols.size() == 4);
        const char* const names[] = {"Outer", "Inner", "Deep", "Next"};
        const char* const containers[] = {nullptr, "Outer", "Inner", nullptr};
        for (std::size_t i = 0; i != symbols.size() && i != 4; ++i) {
          const auto& symbol = symbols[i].object();
          CHECK(name(i) == names[i]);
          CHECK(!symbol.contains("children"));
          const auto* container = symbol.find("containerName");
          CHECK((container != nullptr) == (containers[i] != nullptr));
          if (container != nullptr && containers[i] != nullptr)
            CHECK(container->string() == containers[i]);
          const auto* location = symbol.find("location");
          CHECK(location != nullptr);
          if (location == nullptr || i != 2) continue;
          CHECK(location->object().get("uri").string() == "file:///source.ws");
          const auto& range = location->object().get("range").object();
          CHECK(range.get("end").object().get("character").integer() == 8);
        }
      }
    }

    s.request(
        3, "textDocument/codeAction",
        R"({"textDocument":{"uri":"file:///source.ws"},"range":{"start":{"line":0,"character":0},"end":{"line":0,"character":0}},"context":{"diagnostics":[]}})");
    const auto actions = s.answer().get();
    CHECK(actions.result.has_value() && actions.result->isArray());
    if (actions.result.has_value() && actions.result->isArray()) {
      const auto& offered = actions.result->array();
      if (rich) {
        CHECK(offered.size() == 3 && offered.front().object().contains("edit"));
        for (const auto& action : offered) {
          const auto* command = action.object().find("command");
          CHECK(command == nullptr || command->isObject());
        }
      } else {
        CHECK(offered.size() == 1);
        if (offered.size() == 1) {
          CHECK(offered.front().object().get("title").string() == "Run it");
          CHECK(offered.front().object().get("command").string() ==
                "cursiv.run");
        }
      }
    }

    // Line 1 offers only the quick fix with an edit, which a bare command
    // cannot carry: such a client gets null.
    s.request(
        4, "textDocument/codeAction",
        R"({"textDocument":{"uri":"file:///source.ws"},"range":{"start":{"line":1,"character":0},"end":{"line":1,"character":0}},"context":{"diagnostics":[]}})");
    const auto editsOnly = s.answer().get();
    CHECK(editsOnly.result.has_value());
    if (editsOnly.result.has_value())
      CHECK(rich ? editsOnly.result->isArray() &&
                       editsOnly.result->array().size() == 1
                 : editsOnly.result->isNull());

    // Both resolves are routed; an item no provider deferred comes back as
    // it went.
    s.request(5, "codeAction/resolve", R"({"title":"Fix"})");
    const auto action = s.answer().get();
    CHECK(action.result.has_value() && action.result->isObject() &&
          action.result->object().get("title").string() == "Fix");
    s.request(
        6, "codeLens/resolve",
        R"({"range":{"start":{"line":2,"character":0},"end":{"line":2,"character":1}}})");
    const auto lens = s.answer().get();
    CHECK(lens.result.has_value() && lens.result->isObject() &&
          lens.result->object().contains("range") &&
          !lens.result->object().contains("command"));

    s.request(7, "shutdown");
    CHECK(!s.answer().get().error.has_value());
    s.notify("exit");
    CHECK(s.running.get() == 0);
  }
}

// Sets `CURSIV_WORKERS` for the sessions started in its scope, then gives the
// host's value back.
class WorkersSetting {
 public:
  explicit WorkersSetting(const char* value) {
    if (const char* const host = std::getenv(kName); host != nullptr)
      _host = host;
    set(value);
  }
  WorkersSetting(const WorkersSetting&) = delete;
  WorkersSetting& operator=(const WorkersSetting&) = delete;
  ~WorkersSetting() { set(_host ? _host->c_str() : nullptr); }

 private:
  static constexpr const char* kName = "CURSIV_WORKERS";
  static void set(const char* value) {
#ifdef _WIN32
    (void)_putenv_s(kName, value != nullptr ? value : "");
#else
    if (value != nullptr)
      (void)setenv(kName, value, 1);
    else
      (void)unsetenv(kName);
#endif
  }
  std::optional<std::string> _host;
};

// With no worker thread too, the read loop still reads the cancellation of a
// request that waits behind an earlier notification.
void cancellation_does_not_wait_for_an_earlier_notification() {
  for (const char* workers : {"1", "0"}) {
    const WorkersSetting setting(workers);
    Session s;
    s.initialize();
    s.open();
    s.request(2, "textDocument/documentSymbol",
              R"({"textDocument":{"uri":"untitled:one"}})");
    s.notify("$/cancelRequest", R"({"id":2})");
    auto pending = s.answer();
    const bool cancelled = pending.wait_for(2s) == std::future_status::ready;
    CHECK(cancelled);
    // Release even on failure, so a broken server reports instead of hanging
    // the test.
    s.server->release.count_down();
    const auto reply = pending.get();
    CHECK(reply.error.has_value() && reply.error->code == -32800);
    CHECK(s.server->symbols == 0);
    s.notify("exit");
    CHECK(s.running.get() == 1);
  }
}

void exit_cancels_a_request_behind_a_dropped_notification() {
  Session s;
  s.initialize();
  s.open();
  s.request(2, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":"untitled:one"}})");
  s.notify("exit");
  // Stop has marked the notification queue before the held notification
  // finishes. Its waiter must leave as cancelled, without calling a provider.
  s.lock->stopped.wait();
  s.server->release.count_down();
  CHECK(s.running.get() == 1);
  CHECK(s.server->symbols == 0);
  CHECK(s.shared.languageClient == nullptr);
}

// Answers still in flight when the client goes away fail to write; the
// session ends on the read side, without the endpoint answering them twice.
void a_client_gone_mid_request_ends_the_session() {
  Session s;
  s.initialize();
  s.open();
  for (int id = 2; id < 10; ++id)
    s.request(id, "textDocument/documentSymbol",
              R"({"textDocument":{"uri":"untitled:one"}})");
  s.responses.close();
  s.requests.close();
  s.server->release.count_down();
  CHECK(s.running.get() == 1);
}

void a_notification_does_not_cancel_its_own_write() {
  Session s;
  s.initialize();
  s.shared.workspaceManager->initializeWorkspace({}, cursiv::kNoCancel);
  s.server->writeOnOpen = true;
  auto started = s.server->writeStarted.get_future();
  std::atomic<bool> first{true};
  s.lock->beforeCancel = [&] {
    // Give a wrongly published task time to begin its write before
    // cancellation. With the correct order the task is still unpublished and
    // cannot begin.
    if (first.exchange(false)) (void)started.wait_for(100ms);
  };
  s.open();
  s.lock->stopped.wait();
  s.server->release.count_down();
  s.request(2, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":"untitled:one"}})");
  CHECK(!s.answer().get().error.has_value());
  CHECK(!s.server->openCancelled);
  s.notify("exit");
  CHECK(s.running.get() == 1);
}

constexpr std::string_view kEdit =
    R"({"textDocument":{"uri":"untitled:one","version":2},"contentChanges":[{"text":"y"}]})";
constexpr std::string_view kOutline =
    R"({"textDocument":{"uri":"untitled:one"}})";

// Holds the first validation until released.
struct HeldValidation final : cursiv::BuildPhaseListener {
  std::latch validating{1};
  std::latch release{1};
  std::atomic<bool> first{true};
  void onBuildPhase(cursiv::DocumentState reached,
                    std::span<cursiv::Document* const>,
                    const cursiv::CancellationToken&) override {
    if (reached != cursiv::DocumentState::Validated || !first.exchange(false))
      return;
    validating.count_down();
    release.wait();
  }
};

// A request waits for the change sent before it, not for its build: the
// outline is answered while the validation of an edit, or of the scan's
// initial build, is still running.
void a_request_does_not_wait_for_the_validation_before_it() {
  for (const auto& [method, params] :
       {std::pair<std::string_view, std::string_view>{"textDocument/didChange",
                                                      kEdit},
        {"initialized", "{}"}}) {
    HeldValidation held;
    Session s([&](Server& server) {
      server.shared.documentBuilder->addBuildPhaseListener(held);
    });
    s.initialize();
    s.notify(method, params);
    s.request(2, "textDocument/documentSymbol", kOutline);
    held.validating.wait();
    auto pending = s.answer();
    const bool answered = pending.wait_for(2s) == std::future_status::ready;
    CHECK(answered);
    held.release.count_down();
    CHECK(!pending.get().error.has_value());
    CHECK(s.server->symbols == 1);
    s.notify("exit");
    CHECK(s.running.get() == 1);
  }
}

// A request does not wait for a client's reply read before it: the reply's
// handler runs behind the edit's validation, the outline before it ends.
void a_request_does_not_wait_for_a_client_reply_before_it() {
  HeldValidation held;
  Session s([&](Server& server) {
    server.shared.documentBuilder->addBuildPhaseListener(held);
  });
  s.initialize();
  s.notify("textDocument/didChange", kEdit);
  held.validating.wait();
  std::atomic<bool> replied{false};
  s.shared.languageClient->sendRequest(
      "x/ask", lsp::json::Object{},
      [&replied](lsp::LSPAny) { replied = true; });
  const auto asked = std::get<lsp::jsonrpc::Request>(
      std::get<lsp::jsonrpc::Message>(s.client.readMessage()));
  CHECK(asked.id.has_value());
  if (!asked.id.has_value()) return;
  {
    auto sender = s.client.response(*asked.id);
    sender.writeData(std::string("yes"));
    sender.submit();
  }
  s.request(2, "textDocument/documentSymbol", kOutline);
  auto pending = s.answer();
  const bool answered = pending.wait_for(2s) == std::future_status::ready;
  CHECK(answered);
  CHECK(!replied);
  held.release.count_down();
  CHECK(!pending.get().error.has_value());
  // `shutdown` is answered once every queued task has run.
  s.request(3, "shutdown");
  CHECK(!s.answer().get().error.has_value());
  CHECK(replied);
  s.notify("exit");
  CHECK(s.running.get() == 0);
}

// A request sent during the scan waits for it. An edit sent during the scan
// cuts the initial build, as one sent after it does: a request behind the edit
// does not wait for the initial validation.
void an_edit_during_the_scan_cuts_the_initial_build() {
  struct HeldScan final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
    std::latch scanning{1};
    std::latch release{1};
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder>,
        cursiv::FunctionRef<void(std::string_view, std::string)>) override {
      scanning.count_down();
      release.wait();
    }
  };
  HeldValidation held;
  HeldScan* scan = nullptr;
  Session s([&](Server& server) {
    auto manager = std::make_unique<HeldScan>(server.shared);
    scan = manager.get();
    server.shared.workspaceManager = std::move(manager);
    server.shared.documentBuilder->addBuildPhaseListener(held);
  });
  s.server->release.count_down();
  s.initialize();
  s.notify("initialized");
  scan->scanning.wait();
  s.request(4, "textDocument/documentSymbol", kOutline);
  s.notify(
      "textDocument/didOpen",
      R"({"textDocument":{"uri":"untitled:one","languageId":"test","version":1,"text":"x"}})");
  // The read loop refuses a second `initialize` itself: once refused, the
  // request and the edit before it are queued, during the scan.
  s.request(3, "initialize",
            R"({"processId":null,"rootUri":null,"capabilities":{}})");
  CHECK(s.answer().get().error.has_value());
  s.request(2, "textDocument/documentSymbol", kOutline);
  auto first = s.answer();
  CHECK(first.wait_for(100ms) == std::future_status::timeout);
  scan->release.count_down();
  const bool answered = first.wait_for(2s) == std::future_status::ready;
  CHECK(answered);
  auto second = s.answer();
  const bool both = second.wait_for(2s) == std::future_status::ready;
  CHECK(both);
  held.release.count_down();
  CHECK(!first.get().error.has_value());
  CHECK(!second.get().error.has_value());
  s.notify("exit");
  CHECK(s.running.get() == 1);
}

// Any other notification may write more than once: a request behind it waits
// for all of it, even once its first build allows immediate reads.
void a_custom_notification_holds_the_requests_behind_it() {
  std::latch building{1};
  std::latch release{1};
  Session s([&](Server& server) {
    server.onNotification("x/rebuild", [&](const lsp::LSPAny&) {
      server.shared.workspaceLock->write(
          [&](const cursiv::CancellationToken& token) {
            server.shared.documentBuilder->build({}, token);
          });
      building.count_down();
      release.wait();
    });
  });
  s.initialize();
  s.notify("x/rebuild", "[0]");
  s.request(2, "textDocument/documentSymbol", kOutline);
  building.wait();
  auto pending = s.answer();
  const bool held = pending.wait_for(200ms) == std::future_status::timeout;
  CHECK(held);
  release.count_down();
  CHECK(!pending.get().error.has_value());
  s.notify("exit");
  CHECK(s.running.get() == 1);
}

// An edit cut short by the next one before its build announced anything
// releases the requests behind it when it ends, not at the next edit's build.
void a_cut_edit_releases_the_requests_behind_it() {
  struct HeldUpdates final : cursiv::DocumentUpdateListener {
    std::latch first{1};
    std::latch second{1};
    std::latch releaseFirst{1};
    std::latch releaseSecond{1};
    std::atomic<int> seen{0};
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      const int update = seen++;
      if (update == 0) {
        first.count_down();
        releaseFirst.wait();
      } else if (update == 1) {
        second.count_down();
        releaseSecond.wait();
      }
    }
  } held;
  Session s;
  s.initialize();
  // Scanned: an edit queued from here cancels the write in flight.
  s.shared.workspaceManager->initializeWorkspace({}, cursiv::kNoCancel);
  s.shared.documentBuilder->addDocumentUpdateListener(held);
  s.notify("textDocument/didChange", kEdit);
  held.first.wait();
  s.request(2, "textDocument/documentSymbol", kOutline);
  s.notify(
      "textDocument/didChange",
      R"({"textDocument":{"uri":"untitled:one","version":3},"contentChanges":[{"text":"z"}]})");
  // Each edit cancels the write in flight as it is queued: the second one
  // cancels the first, which stops after its changes, before any build phase.
  s.lock->awaitCancels(2);
  held.releaseFirst.count_down();
  held.second.wait();
  auto pending = s.answer();
  const bool answered = pending.wait_for(2s) == std::future_status::ready;
  CHECK(answered);
  held.releaseSecond.count_down();
  CHECK(!pending.get().error.has_value());
  s.notify("exit");
  CHECK(s.running.get() == 1);
}
// Requests are answered by half as many threads as the installed scheduler
// has build workers, rounded up, and by one at least.
void the_answers_follow_the_installed_scheduler() {
  for (const auto& [workers, answering] :
       {std::pair<std::size_t, int>{0, 1}, {3, 2}}) {
    std::atomic<int> entered{0};
    std::latch release{1};
    Session s([&, workers = workers](Server& server) {
      server.shared.taskScheduler =
          std::make_unique<cursiv::TaskScheduler>(workers);
      server.onRequest("x/hold", [&](const lsp::LSPAny& value,
                                     const cursiv::CancellationToken&) {
        entered.fetch_add(1);
        entered.notify_all();
        release.wait();
        return value;
      });
    });
    s.initialize();
    for (int id = 2; id != 3 + answering; ++id) s.request(id, "x/hold", "[0]");
    for (int seen = entered.load(); seen < answering; seen = entered.load())
      entered.wait(seen);
    // Long enough for a thread beyond the limit to take the last one.
    std::this_thread::sleep_for(100ms);
    CHECK(entered.load() == answering);
    release.count_down();
    for (int i = 0; i != answering + 1; ++i)
      CHECK(!s.answer().get().error.has_value());
    s.request(20, "shutdown");
    CHECK(!s.answer().get().error.has_value());
    s.notify("exit");
    CHECK(s.running.get() == 0);
  }
}

// Edits queued behind a build leave their builds to the last of them, as a
// newer write supersedes an older one: each text is installed, then one parse
// and one build follow them all, whatever else the workspace holds.
void queued_edits_leave_their_builds_to_the_last() {
  struct Counted final : cursiv::DocumentUpdateListener,
                         cursiv::DocumentPhaseListener,
                         cursiv::BuildPhaseListener {
    std::latch held{1};
    std::latch release{1};
    std::atomic<int> updates{0};
    std::atomic<int> parsed{0};
    std::atomic<int> validated{0};
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {
      if (updates++ != 0) return;
      held.count_down();
      release.wait();
    }
    void onDocumentPhase(cursiv::Document&, cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (reached == cursiv::DocumentState::Parsed) ++parsed;
    }
    void onBuildPhase(cursiv::DocumentState reached,
                      std::span<cursiv::Document* const>,
                      const cursiv::CancellationToken&) override {
      if (reached == cursiv::DocumentState::Validated) ++validated;
    }
  };
  for (const bool neighbour : {false, true}) {
    Counted counted;
    Session s([](Server& server) {
      (void)support::add_workspace<cursiv::LspServices>(server.shared);
    });
    s.initialize();
    s.prepareEditWorkspace(neighbour);
    s.shared.documentBuilder->addDocumentUpdateListener(counted);
    s.shared.documentBuilder->addDocumentPhaseListener(counted);
    s.shared.documentBuilder->addBuildPhaseListener(counted);
    const auto edit = [&](int version) {
      s.notify("textDocument/didChange",
               R"({"textDocument":{"uri":"untitled:one","version":)" +
                   std::to_string(version) +
                   R"(},"contentChanges":[{"text":"e)" +
                   std::to_string(version) + R"("}]})");
    };
    edit(2);
    counted.held.wait();
    for (int version = 3; version != 8; ++version) edit(version);
    // Every edit queued, each cancelling the write in flight as it came.
    s.lock->awaitCancels(6);
    counted.release.count_down();
    // Drained: every edit and the last build are over; the shutdown builds
    // once.
    s.request(2, "shutdown");
    CHECK(!s.answer().get().error.has_value());
    CHECK(counted.parsed == 1);
    CHECK(counted.validated == 2);
    const auto document = s.shared.documents->getDocument("untitled:one");
    CHECK(document != nullptr && document->textDocument().getText() == "e7" &&
          document->state.load() == cursiv::DocumentState::Validated &&
          !document->diagnostics.empty());
    s.notify("exit");
    CHECK(s.running.get() == 0);
    s.shared.documentBuilder->removeBuildPhaseListener(counted);
    s.shared.documentBuilder->removeDocumentPhaseListener(counted);
    s.shared.documentBuilder->removeDocumentUpdateListener(counted);
  }
}

// An edit cuts the build in flight inside its content phase, whatever else
// the workspace holds, with or without worker threads.
void an_edit_cuts_the_content_phase_in_flight() {
  struct HeldIndex final : cursiv::DefaultIndexManager {
    using DefaultIndexManager::DefaultIndexManager;
    std::latch indexing{1};
    std::atomic<bool> armed{false};
    std::atomic<bool> cut{false};
    void updateContent(const cursiv::Document& document,
                       const cursiv::CancellationToken& token) override {
      if (armed.exchange(false)) {
        indexing.count_down();
        // A build that cannot be cut reports it instead of hanging the test.
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!token.stop_requested() &&
               std::chrono::steady_clock::now() < deadline)
          std::this_thread::yield();
        cut = token.stop_requested();
      }
      DefaultIndexManager::updateContent(document, token);
    }
  };
  for (const auto& [workers, neighbour] :
       {std::pair{"1", false}, {"1", true}, {"0", true}}) {
    const WorkersSetting setting(workers);
    HeldIndex* index = nullptr;
    Session s([&](Server& server) {
      (void)support::add_workspace<cursiv::LspServices>(server.shared);
      auto held = std::make_unique<HeldIndex>(server.shared);
      index = held.get();
      server.shared.indexManager = std::move(held);
    });
    s.initialize();
    s.prepareEditWorkspace(neighbour);
    index->armed = true;
    s.notify("textDocument/didChange", kEdit);
    index->indexing.wait();
    s.notify(
        "textDocument/didChange",
        R"({"textDocument":{"uri":"untitled:one","version":3},"contentChanges":[{"text":"z"}]})");
    s.request(2, "shutdown");
    CHECK(!s.answer().get().error.has_value());
    CHECK(index->cut);
    const auto document = s.shared.documents->getDocument("untitled:one");
    CHECK(document != nullptr && document->textDocument().getText() == "z" &&
          document->state.load() == cursiv::DocumentState::Validated &&
          !document->diagnostics.empty());
    if (neighbour) {
      const auto other = s.shared.documents->getDocument("untitled:two");
      CHECK(other != nullptr &&
            other->state.load() == cursiv::DocumentState::Validated &&
            other->diagnostics.empty());
    }
    s.notify("exit");
    CHECK(s.running.get() == 0);
  }
}

}  // namespace

void run() {
  custom_methods_reach_the_language();
  custom_messages_wait_for_the_session();
  queued_edits_leave_their_builds_to_the_last();
  an_edit_cuts_the_content_phase_in_flight();
  the_answers_follow_the_installed_scheduler();
  a_failure_of_any_kind_is_answered();
  a_retried_initialize_keeps_only_its_own_shapes();
  an_answer_computing_as_the_stream_dies_reads_a_live_session();
  a_message_on_the_wire_is_well_formed();
  file_operations_announced_at_the_handshake_are_routed();
  shutdown_obeys_the_handshake();
  answers_take_the_shapes_the_client_reads();
  cancellation_does_not_wait_for_an_earlier_notification();
  exit_cancels_a_request_behind_a_dropped_notification();
  a_client_gone_mid_request_ends_the_session();
  a_notification_does_not_cancel_its_own_write();
  a_request_does_not_wait_for_the_validation_before_it();
  a_request_does_not_wait_for_a_client_reply_before_it();
  an_edit_during_the_scan_cuts_the_initial_build();
  a_custom_notification_holds_the_requests_behind_it();
  a_cut_edit_releases_the_requests_behind_it();
}

}  // namespace language_server_runtime

// The server binary's `main`, driven with `--complete-at`: the workspace
// scanned is the `--folder` given, else the file's own directory, and a
// name declared one folder up is offered only through the former.
namespace language_server_main {

namespace {

void register_workspace(cursiv::SharedLspServices& shared) {
  (void)support::add_workspace<cursiv::LspServices>(shared);
}

#ifndef __wasi__
// `a.ws` declares a type; `sub/b.ws` asks for one at its caret.
[[nodiscard]] std::filesystem::path scratch() {
  const std::filesystem::path root =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv main # % lane";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "sub");
  std::ofstream(root / "a.ws") << "datatype Alpha\n";
  std::ofstream(root / "sub" / "b.ws") << "entity E { f : \n}\n";
  return root;
}
#endif

// What the binary prints for one command line. Capturing stdout needs
// dup/dup2, which WASI does not provide: there it comes back empty.
[[nodiscard]] std::string ran(std::vector<std::string> args,
                              int expectedStatus = 0) {
  std::vector<char*> argv;
  argv.push_back(const_cast<char*>("srv"));
  for (std::string& arg : args) argv.push_back(arg.data());
  std::fflush(stdout);
#ifndef __wasi__
  const int saved = dup(fileno(stdout));
  std::FILE* const capture = std::tmpfile();
  dup2(fileno(capture), fileno(stdout));
#endif
  cursiv::SharedLspServices shared;
  const int status = cursiv::detail::run_language_server_main_on(
      static_cast<int>(argv.size()), argv.data(), "srv", &register_workspace,
      shared);
  std::fflush(stdout);
  std::string printed;
#ifndef __wasi__
  dup2(saved, fileno(stdout));
  close(saved);
  std::rewind(capture);
  for (int c; (c = std::getc(capture)) != EOF;)
    printed.push_back(static_cast<char>(c));
  std::fclose(capture);
#endif
  CHECK(status == expectedStatus);
  return printed;
}

#ifndef __wasi__
void the_folder_given_is_the_workspace_scanned() {
  const std::filesystem::path root = scratch();
  const std::string caret = (root / "sub" / "b.ws").string() + ":0:15";

  const std::string wide =
      ran({"--folder=" + root.string(), "--complete-at=" + caret});
  CHECK(wide.find("Alpha") != std::string::npos);

  // Without it, the file's own directory: the type one folder up is unseen.
  const std::string narrow = ran({"--complete-at=" + caret});
  CHECK(narrow.find("Alpha") == std::string::npos);
  CHECK(narrow.find("item(s)") != std::string::npos);
}
#endif

void invalid_completion_coordinates_are_rejected() {
  for (const std::string_view suffix :
       {"4294967296:15", "0:4294967296", "-1:15", "0:15x", "0:"})
    (void)ran({"--complete-at=file.ws:" + std::string(suffix)}, 2);
}

}  // namespace

void run() {
#ifndef __wasi__
  the_folder_given_is_the_workspace_scanned();
#endif
  invalid_completion_coordinates_are_rejected();
}

}  // namespace language_server_main

namespace execute_command_handler {

namespace {

[[nodiscard]] cursiv::ExecuteCommandFunction answering(std::string what) {
  return [what = std::move(what)](
             const lsp::LSPArray&,
             const cursiv::CancellationToken&) -> std::optional<lsp::LSPAny> {
    return lsp::LSPAny(std::string(what));
  };
}

// Three names out of alphabetical order, the first one registered twice.
struct ThreeCommands final : cursiv::AbstractExecuteCommandHandler {
 protected:
  void registerCommands(
      const cursiv::ExecuteCommandAcceptor& acceptor) const override {
    acceptor("zeta", answering("z1"));
    acceptor("alpha", answering("a"));
    acceptor("mid", answering("m"));
    acceptor("zeta", answering("z2"));
  }
};

void the_names_keep_their_registration_order() {
  const ThreeCommands handler;
  const std::vector<std::string> expected = {"zeta", "alpha", "mid"};
  CHECK(handler.commands() == expected);
}

void the_last_registration_of_a_name_wins_in_place() {
  const ThreeCommands handler;
  const std::optional<lsp::LSPAny> answer =
      handler.executeCommand("zeta", {}, cursiv::kNoCancel);
  CHECK(answer.has_value() && answer->isString() && answer->string() == "z2");
  CHECK(!handler.executeCommand("none", {}, cursiv::kNoCancel).has_value());
}

}  // namespace

void run() {
  the_names_keep_their_registration_order();
  the_last_registration_of_a_name_wins_in_place();
}

}  // namespace execute_command_handler

// Semantic tokens and completion on the DocG language: two worlds built the
// same way give the same answers.
namespace lsp_services {

namespace {

// The DocG language with the default services and the grammar's semantic
// tokens.
struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* doc = &support::add_language<cursiv::LspServices>(
      shared, {"doc", {".doc"}, {}}, fdoc::generated::DocG::createParser(),
      fdoc::generated::DocG::createAstReflection(),
      [](cursiv::LspServices& language) {
        language.semanticTokenProvider =
            std::make_unique<const cursiv::GrammarSemanticTokenProvider>(
                language);
      });

  mutable unsigned nextUri = 0;

  cursiv::Document* built(std::string text) const {
    return support::built(shared,
                          "file:///w/a" + std::to_string(nextUri++) + ".doc",
                          std::move(text));
  }
};

const std::string kDocs[] = {
    R"({"name":"cursiv","tags":["peg",true,null],"n":{"deep":[[1.5]]}})",
    R"([1,2,3,{"a":"b"},false])",
    R"({"empty":{},"list":[],"neg":-2.5e3})",
};

[[nodiscard]] std::vector<std::string> labels(const lsp::CompletionList& list) {
  std::vector<std::string> out;
  for (const lsp::CompletionItem& item : list.items) out.push_back(item.label);
  std::sort(out.begin(), out.end());
  return out;
}

// A completion request at `offset`.
[[nodiscard]] lsp::CompletionParams at(const cursiv::Document& document,
                                       cursiv::TextOffset offset) {
  lsp::CompletionParams params;
  params.textDocument.uri = lsp::Uri::parse(document.uri);
  params.position = cursiv::toLsp(
      document.textDocument().positionAt(offset, cursiv::kNoCancel));
  return params;
}

void the_colours_are_the_same_colours() {
  const World one, two;
  for (const std::string& text : kDocs) {
    const cursiv::Document* const a = one.built(text);
    const cursiv::Document* const b = two.built(text);
    CHECK(a->hasAst());
    CHECK(b->hasAst());
    const lsp::SemanticTokens x =
        one.doc->semanticTokenProvider->semanticHighlight(*a, {},
                                                          cursiv::kNoCancel);
    const lsp::SemanticTokens y =
        two.doc->semanticTokenProvider->semanticHighlight(*b, {},
                                                          cursiv::kNoCancel);
    CHECK(!x.data.empty());
    CHECK(x.data == y.data);
  }
}

// Two worlds built the same way answer every caret identically.
void the_two_answers_never_cross() {
  const World one, two;
  std::size_t asked = 0;
  for (const std::string& text : kDocs) {
    const cursiv::Document* const a = one.built(text);
    const cursiv::Document* const b = two.built(text);
    for (cursiv::TextOffset off = 1; off < text.size(); ++off) {
      const std::vector<std::string> x =
          labels(one.doc->completionProvider->getCompletion(*a, at(*a, off),
                                                            cursiv::kNoCancel));
      const std::vector<std::string> y =
          labels(two.doc->completionProvider->getCompletion(*b, at(*b, off),
                                                            cursiv::kNoCancel));
      ++asked;
      CHECK(x == y);
    }
  }
  CHECK(asked > 100);
}

// What a state names is what may be written there: an opened object offers
// its closer and not the value openers, which belong one position further in.
void the_state_names_exactly_what_may_be_written() {
  const World world;
  world.doc->completionProvider =
      std::make_unique<support::OffersEveryKeyword>(*world.doc);
  const std::string object = R"({"a":1})";
  const cursiv::Document* const o = world.built(object);
  const std::vector<std::string> opened =
      labels(world.doc->completionProvider->getCompletion(*o, at(*o, 1),
                                                          cursiv::kNoCancel));
  CHECK(std::find(opened.begin(), opened.end(), "}") != opened.end());
  CHECK(std::find(opened.begin(), opened.end(), "{") == opened.end());
  CHECK(std::find(opened.begin(), opened.end(), "[") == opened.end());

  const std::string array = R"([1,2,3,{"a":"b"},false])";
  const cursiv::Document* const t = world.built(array);
  const std::vector<std::string> closed =
      labels(world.doc->completionProvider->getCompletion(*t, at(*t, 16),
                                                          cursiv::kNoCancel));
  // The object is closed at this caret and the array is open: `}` is not
  // offered.
  CHECK(std::find(closed.begin(), closed.end(), "}") == closed.end());
  CHECK(std::find(closed.begin(), closed.end(), "]") != closed.end());
}

// A CST the engine wrote gets an answer.
void a_cst_the_engine_wrote_gets_an_answer() {
  const std::string text = R"({"a":1})";
  const std::unique_ptr<cursiv::Parser> engine =
      fdoc::generated::DocG::createParser();
  const cursiv::ParseResult parsed = engine->parse(text, cursiv::kNoCancel);
  std::vector<cursiv::NextFeature> out;
  engine->nextFeaturesAt(parsed.cst(), 5, 5, out, cursiv::kNoCancel);
  CHECK(!out.empty());
}

// A language with no optional provider still has every required service.
void a_language_with_no_provider_misses_no_slot() {
  cursiv::SharedLspServices shared;
  cursiv::installDefaultSharedLspServices(shared);
  cursiv::LspServices language(shared);
  language.languageMetaData = {"doc", {".doc"}, {}};
  language.parser = fdoc::generated::DocG::createParser();
  language.astReflection = fdoc::generated::DocG::createAstReflection();
  cursiv::installDefaultCoreServices(language);
  CHECK(language.hoverProvider == nullptr);
  CHECK(language.firstMissingService().empty());
}

// A grammar that declares no reference keeps no reference tables: every
// member answers as no reference, and no lookup finds one.
void a_grammar_without_references_answers_none() {
  const std::unique_ptr<cursiv::AstReflection> made =
      fdoc::generated::DocG::createAstReflection();
  std::size_t fields = 0;
  for (const auto* type : made->getAllTypes()) {
    for (const auto& property : made->getTypeMetaData(type).properties) {
      ++fields;
      CHECK(!property->isReference());
      CHECK(made->referenceProperty(type, property->name) == nullptr);
    }
  }
  CHECK(fields != 0);
}

void a_declaration_in_a_reference_free_grammar_has_a_definition() {
  const World world;
  const auto* document = world.built(R"({"member":1})");
  CHECK(document->parseResult.references == nullptr);
  lsp::DefinitionParams params;
  params.textDocument.uri = lsp::Uri::parse(document->uri);
  params.position = {0, 4};
  const auto links =
      world.shared.languageServer->definition(params, cursiv::kNoCancel);
  CHECK(links.size() == 1 &&
        links.front().targetUri == params.textDocument.uri &&
        links.front().targetSelectionRange.start.character == 1 &&
        links.front().targetSelectionRange.end.character == 9);
}

}  // namespace

void run() {
  a_language_with_no_provider_misses_no_slot();
  a_grammar_without_references_answers_none();
  a_declaration_in_a_reference_free_grammar_has_a_definition();
  the_colours_are_the_same_colours();
  the_two_answers_never_cross();
  the_state_names_exactly_what_may_be_written();
  a_cst_the_engine_wrote_gets_an_answer();
}

}  // namespace lsp_services

namespace position {

namespace {

void a_position_round_trips() {
  const cursiv::Position zero{0, 0};
  const cursiv::Position big{UINT32_MAX, UINT32_MAX};
  for (const cursiv::Position p : {zero, big}) {
    const cursiv::Position back = cursiv::fromLsp(cursiv::toLsp(p));
    CHECK(back == p);
  }
  const cursiv::Range r{{1, 2}, {3, 4}};
  const cursiv::Range back = cursiv::fromLsp(cursiv::toLsp(r));
  CHECK(back == r);
}

}  // namespace

void run() { a_position_round_trips(); }

}  // namespace position

namespace configuration_provider {

namespace {

struct World : support::CoreWorkspace {
  cursiv::ValidationRegistry* registry = ws->validationRegistry.get();
};

// Records what it is asked; the test calls `answer` to reply.
struct RecordingClient final : cursiv::LanguageClient {
  std::vector<std::string> calls;
  std::function<void(std::vector<lsp::LSPAny>)> answer;
  std::vector<std::string> asked;

  void publishDiagnostics(lsp::PublishDiagnosticsParams) override {}
  void registerCapability(lsp::RegistrationParams) override {
    calls.emplace_back("register");
  }
  void configuration(
      lsp::ConfigurationParams params,
      std::function<void(std::vector<lsp::LSPAny>)> then) override {
    calls.emplace_back("fetch");
    for (const lsp::ConfigurationItem& item : params.items)
      if (item.section.has_value()) asked.push_back(*item.section);
    answer = std::move(then);
  }
};

struct CountingListener final : cursiv::ConfigurationSectionListener {
  std::vector<std::string> sections;
  void onConfigurationSectionUpdate(std::string_view section,
                                    const lsp::LSPAny&) override {
    sections.emplace_back(section);
  }
};

// A section holding one named value.
[[nodiscard]] lsp::LSPAny section_with(std::string_view name,
                                       std::string value) {
  lsp::json::Object section;
  section[name] = lsp::LSPAny(std::move(value));
  return lsp::LSPAny(std::move(section));
}

// A client that pulls `configuration` when told, and accepts the
// `didChangeConfiguration` registration unless told otherwise.
lsp::InitializeParams supporting(
    bool configuration, std::optional<bool> dynamicRegistration = true) {
  lsp::InitializeParams params;
  lsp::WorkspaceClientCapabilities workspace;
  workspace.configuration = configuration;
  if (dynamicRegistration.has_value())
    workspace.didChangeConfiguration.emplace().dynamicRegistration =
        *dynamicRegistration;
  params.capabilities.workspace = std::move(workspace);
  return params;
}

// Subscribe first, fetch second; ready only once the answer arrives, and the
// section is then readable.
void the_pull_subscribes_before_it_fetches() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);
  provider.initialize(supporting(true));
  RecordingClient client;
  provider.initialized(&client);

  const std::vector<std::string> expected = {"register", "fetch"};
  CHECK(client.calls == expected);
  CHECK(client.asked == std::vector<std::string>{"workspace"});
  CHECK(!provider.isReady());  // the client has not answered yet
  CHECK(!provider.getConfiguration("workspace", "greeting").has_value());

  std::vector<lsp::LSPAny> values;
  values.emplace_back(section_with("greeting", "hello"));
  client.answer(std::move(values));
  CHECK(provider.isReady());
  const auto greeting = provider.getConfiguration("workspace", "greeting");
  CHECK(greeting.has_value() && greeting->isString() &&
        greeting->string() == "hello");
}

// The pull follows `configuration` and the registration follows its own
// capability: a client that refuses dynamic registration, or never mentions
// it, is still asked for its settings but is never sent the registration.
void the_registration_follows_its_own_capability() {
  for (const std::optional<bool> dynamicRegistration :
       {std::optional<bool>{false}, std::optional<bool>{}}) {
    World world;
    cursiv::DefaultConfigurationProvider provider(world.shared);
    provider.initialize(supporting(true, dynamicRegistration));
    RecordingClient client;
    provider.initialized(&client);
    CHECK(client.calls == std::vector<std::string>{"fetch"});
    CHECK(client.asked == std::vector<std::string>{"workspace"});
    CHECK(!provider.isReady());
    if (client.answer) client.answer({section_with("greeting", "hello")});
    CHECK(provider.isReady());
    const auto greeting = provider.getConfiguration("workspace", "greeting");
    CHECK(greeting.has_value() && greeting->isString() &&
          greeting->string() == "hello");
  }
}

// A client that does not support `configuration`, and no client at all.
void nothing_to_pull_is_ready_at_once() {
  World world;
  for (const bool dynamic : {false, true}) {
    cursiv::DefaultConfigurationProvider provider(world.shared);
    provider.initialize(supporting(false, dynamic));
    RecordingClient client;
    provider.initialized(&client);
    CHECK(provider.isReady());
    CHECK(client.asked.empty());
    if (dynamic)
      CHECK(client.calls == std::vector<std::string>{"register"});
    else
      CHECK(client.calls.empty());

    lsp::DidChangeConfigurationParams change;
    change.settings = lsp::json::parse(R"({"workspace":{"state":"pushed"}})");
    provider.updateConfiguration(change);
    CHECK(provider.getConfiguration("workspace", "state")->string() ==
          "pushed");
  }

  cursiv::DefaultConfigurationProvider sessionless(world.shared);
  sessionless.initialize(supporting(true));
  sessionless.initialized(nullptr);
  CHECK(sessionless.isReady());
}

void a_short_answer_is_clamped() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);
  provider.initialize(supporting(true));
  RecordingClient client;
  provider.initialized(&client);
  client.answer({});  // the client answered nothing at all
  CHECK(provider.isReady());
  CHECK(!provider.getConfiguration("workspace", "greeting").has_value());
}

void empty_changes_pull_fresh_configuration() {
  for (const std::string_view settings : {"null", "{}"}) {
    World world;
    cursiv::DefaultConfigurationProvider provider(world.shared);
    provider.initialize(supporting(true));
    RecordingClient client;
    provider.initialized(&client);
    client.answer({section_with("state", "initial")});

    lsp::DidChangeConfigurationParams change;
    change.settings = lsp::json::parse(settings);
    provider.updateConfiguration(change);

    const std::vector<std::string> expected = {"register", "fetch", "fetch"};
    CHECK(client.calls == expected);
    CHECK(!provider.isReady());
    CHECK(provider.getConfiguration("workspace", "state")->string() ==
          "initial");

    client.answer({section_with("state", "refreshed")});
    CHECK(provider.isReady());
    CHECK(provider.getConfiguration("workspace", "state")->string() ==
          "refreshed");

    provider.updateConfiguration(change);
    auto stale = client.answer;
    provider.updateConfiguration(change);
    stale({section_with("state", "superseded")});
    CHECK(!provider.isReady());
    CHECK(provider.getConfiguration("workspace", "state")->string() ==
          "refreshed");
    client.answer({lsp::LSPAny(nullptr)});
    CHECK(provider.isReady());
    CHECK(!provider.getConfiguration("workspace", "state").has_value());

    provider.updateConfiguration(change);
    auto detached = client.answer;
    provider.initialized(nullptr);
    detached({section_with("state", "detached")});
    CHECK(!provider.getConfiguration("workspace", "state").has_value());
  }
}

void a_late_pull_preserves_a_newer_change() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);
  provider.initialize(supporting(true));
  RecordingClient client;
  provider.initialized(&client);

  lsp::DidChangeConfigurationParams change;
  lsp::json::Object settings;
  settings["workspace"] = section_with("state", "changed");
  change.settings = lsp::LSPAny(std::move(settings));
  provider.updateConfiguration(change);
  client.answer({section_with("state", "old")});
  CHECK(provider.isReady());
  CHECK(provider.getConfiguration("workspace", "state")->string() == "changed");
}

void readers_can_observe_configuration_updates() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);
  const std::string first(512, 'a');
  const std::string second(512, 'b');
  const auto update = [&](const std::string& value) {
    lsp::DidChangeConfigurationParams change;
    lsp::json::Object settings;
    settings["workspace"] = section_with("state", value);
    change.settings = lsp::LSPAny(std::move(settings));
    provider.updateConfiguration(change);
  };
  update(first);
  std::barrier start(2);
  std::atomic<bool> coherent{true};
  std::jthread reader([&] {
    start.arrive_and_wait();
    for (int i = 0; i < 1000; ++i) {
      const auto value = provider.getConfiguration("workspace", "state");
      if (!value || !value->isString() ||
          (value->string() != first && value->string() != second))
        coherent = false;
    }
  });
  start.arrive_and_wait();
  for (int i = 0; i < 1000; ++i) update(i % 2 == 0 ? first : second);
  reader.join();
  CHECK(coherent);
}

void listeners_can_read_the_updated_configuration() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);
  struct Listener final : cursiv::ConfigurationSectionListener {
    cursiv::ConfigurationProvider& provider;
    bool called = false;
    explicit Listener(cursiv::ConfigurationProvider& value) : provider(value) {}
    void onConfigurationSectionUpdate(std::string_view section,
                                      const lsp::LSPAny&) override {
      called = true;
      CHECK(provider.getConfiguration(section, "state")->string() == "changed");
    }
  } listener(provider);
  provider.addConfigurationListener(listener);
  lsp::DidChangeConfigurationParams change;
  lsp::json::Object settings;
  settings["workspace"] = section_with("state", "changed");
  change.settings = lsp::LSPAny(std::move(settings));
  provider.updateConfiguration(change);
  CHECK(listener.called);
  provider.removeConfigurationListener(listener);
}

// A change replaces the section whole; a non-object `settings` changes
// nothing; a name the section lacks, or a section that is no object, answers
// nothing.
void a_change_replaces_the_section_whole() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);

  lsp::DidChangeConfigurationParams change;
  lsp::json::Object settings;
  settings["workspace"] = section_with("v", "v1");
  change.settings = lsp::LSPAny(std::move(settings));
  provider.updateConfiguration(change);
  CHECK(provider.getConfiguration("workspace", "v")->string() == "v1");
  CHECK(!provider.getConfiguration("workspace", "w").has_value());

  lsp::DidChangeConfigurationParams noise;
  noise.settings = lsp::LSPAny(nullptr);
  provider.updateConfiguration(noise);
  CHECK(provider.getConfiguration("workspace", "v")->string() == "v1");

  lsp::DidChangeConfigurationParams flat;
  lsp::json::Object scalar;
  scalar["workspace"] = lsp::LSPAny(std::string("v2"));
  flat.settings = lsp::LSPAny(std::move(scalar));
  provider.updateConfiguration(flat);
  CHECK(!provider.getConfiguration("workspace", "v").has_value());
}

void pulled_and_pushed_values_reach_the_listeners() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);
  CountingListener listener;
  provider.addConfigurationListener(listener);
  provider.initialize(supporting(true));
  RecordingClient client;
  provider.initialized(&client);
  std::vector<lsp::LSPAny> values;
  values.emplace_back(section_with("state", "pulled"));
  client.answer(std::move(values));
  CHECK(provider.isReady());
  CHECK(provider.getConfiguration("workspace", "state").has_value());
  CHECK(listener.sections == std::vector<std::string>{"workspace"});

  lsp::DidChangeConfigurationParams change;
  lsp::json::Object settings;
  settings["workspace"] = lsp::LSPAny(std::string("changed"));
  change.settings = lsp::LSPAny(std::move(settings));
  provider.updateConfiguration(change);
  CHECK(listener.sections ==
        (std::vector<std::string>{"workspace", "workspace"}));
  // Pushing the same value again notifies no one.
  provider.updateConfiguration(change);
  CHECK(listener.sections ==
        (std::vector<std::string>{"workspace", "workspace"}));
  provider.removeConfigurationListener(listener);
}

// A value a listener failed to receive is sent again, to every listener, when
// it comes back, pushed or pulled. Once all have it, a repeat changes nothing.
void a_value_a_listener_missed_is_received_again() {
  struct Failing final : cursiv::ConfigurationSectionListener {
    int failing = 1;
    int received = 0;
    void onConfigurationSectionUpdate(std::string_view,
                                      const lsp::LSPAny&) override {
      ++received;
      if (failing > 0) {
        --failing;
        throw std::runtime_error("listener refused");
      }
    }
  };
  World world;
  {
    cursiv::DefaultConfigurationProvider provider(world.shared);
    Failing failing;
    CountingListener after;
    provider.addConfigurationListener(failing);
    provider.addConfigurationListener(after);
    lsp::DidChangeConfigurationParams change;
    lsp::json::Object settings;
    settings["workspace"] = section_with("state", "changed");
    change.settings = lsp::LSPAny(std::move(settings));
    CHECK(support::throws<std::runtime_error>(
        [&] { provider.updateConfiguration(change); }));
    CHECK(failing.received == 1 && after.sections.size() == 1);
    provider.updateConfiguration(change);
    CHECK(failing.received == 2 && after.sections.size() == 2);
    provider.updateConfiguration(change);
    CHECK(failing.received == 2 && after.sections.size() == 2);
    provider.removeConfigurationListener(after);
    provider.removeConfigurationListener(failing);
  }
  {
    cursiv::DefaultConfigurationProvider provider(world.shared);
    Failing failing;
    provider.addConfigurationListener(failing);
    provider.initialize(supporting(true));
    RecordingClient client;
    provider.initialized(&client);
    CHECK(support::throws<std::runtime_error>(
        [&] { client.answer({section_with("state", "pulled")}); }));
    lsp::DidChangeConfigurationParams pull;
    pull.settings = lsp::LSPAny(nullptr);
    provider.updateConfiguration(pull);
    client.answer({section_with("state", "pulled")});
    CHECK(failing.received == 2);
    provider.updateConfiguration(pull);
    client.answer({section_with("state", "pulled")});
    CHECK(failing.received == 2);
    provider.removeConfigurationListener(failing);
  }
}

// A detach runs as a session ends, so it must not allocate.
void a_detach_asks_for_no_memory() {
  World world;
  cursiv::DefaultConfigurationProvider provider(world.shared);
  provider.initialize(supporting(true));
  RecordingClient client;
  provider.initialized(&client);
  refuse_allocation(0);
  const bool threw =
      support::throws<std::bad_alloc>([&] { provider.initialized(nullptr); });
  CHECK(!refusal_made() && !threw);
  CHECK(provider.isReady());
}

// The typed view: both spellings, built-ins and registry names resolved by
// identity, unknown names dropped, duplicates folded, garbage empty.
void validation_categories_reads_both_spellings() {
  World world;
  const cursiv::ValidationRegistry& registry = *world.registry;

  const auto parse = [&](std::string_view json) {
    return cursiv::detail::validation_categories(
        lsp::json::parse(std::string(json)), registry);
  };

  const auto flat = parse(R"(["fast", "slow", "fast"])");
  CHECK(flat.size() == 2);
  CHECK(flat[0] == &cursiv::kFast && flat[1] == &cursiv::kSlow);

  const auto nested = parse(R"({"categories": ["built-in"]})");
  CHECK(nested.size() == 1 && nested[0] == &cursiv::kBuiltIn);

  CHECK(parse(R"(["no-such-category"])").empty());
  CHECK(parse(R"({"other": 1})").empty());
  CHECK(parse(R"("not a list")").empty());
}

}  // namespace

void run() {
  the_pull_subscribes_before_it_fetches();
  the_registration_follows_its_own_capability();
  nothing_to_pull_is_ready_at_once();
  a_short_answer_is_clamped();
  empty_changes_pull_fresh_configuration();
  a_late_pull_preserves_a_newer_change();
  readers_can_observe_configuration_updates();
  listeners_can_read_the_updated_configuration();
  a_change_replaces_the_section_whole();
  pulled_and_pushed_values_reach_the_listeners();
  a_value_a_listener_missed_is_received_again();
  a_detach_asks_for_no_memory();
  validation_categories_reads_both_spellings();
}

}  // namespace configuration_provider

// Two languages configured differently: a keystroke in one relinks a document
// of the other, which is revalidated with its own language's categories.
namespace lsp_document_builder {

namespace {

constexpr std::string_view kA = "file:///w/a.wsa";
constexpr std::string_view kB = "file:///w/b.wsb";

struct World : support::World<cursiv::SharedLspServices> {
  // How many times language b's slow pass ran.
  std::atomic<int> slowRuns{0};

  World() {
    add("wsa", ".wsa");
    add("wsb", ".wsb", [this](cursiv::ValidationRegistry& registry) {
      registry.registerAfterDocument(
          [this](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
                 const cursiv::CancellationToken&) {
            ++slowRuns;
            accept.diagnostic(cursiv::TextRange{0, 0},
                              cursiv::DiagnosticSeverity::Warning,
                              "slow check");
          },
          &cursiv::kSlow);
    });
    lsp::DidChangeConfigurationParams settings;
    settings.settings = lsp::json::parse(
        R"({"wsa": {"validation": {"categories": ["built-in", "fast"]}},
            "wsb": {"validation": {"categories": ["built-in", "fast", "slow"]}}})");
    shared.configurationProvider->updateConfiguration(settings);
    (void)shared.languageServer->initialize({});
    shared.languageServer->initialized();
  }

  void add(
      std::string id, std::string extension,
      const std::function<void(cursiv::ValidationRegistry&)>& checks = {}) {
    (void)support::add_language<cursiv::LspServices>(
        shared, {id, {extension}, {}}, ws::generated::Workspace::createParser(),
        ws::generated::Workspace::createAstReflection(),
        [&](cursiv::LspServices& language) {
          if (checks) checks(*language.validationRegistry);
        });
  }

  [[nodiscard]] bool warned(std::string_view uri) const {
    for (const cursiv::Diagnostic& d :
         shared.documents->getDocument(uri)->diagnostics)
      if (d.message == "slow check") return true;
    return false;
  }
};

void a_relinked_document_keeps_its_own_languages_validation() {
  World world;
  support::open(*world.shared.languageServer, kA, "wsa", "datatype T\n");
  support::open(*world.shared.languageServer, kB, "wsb",
                "entity B { x : T }\n");
  CHECK(world.warned(kB));
  const int before = world.slowRuns;
  support::change(*world.shared.languageServer, kA, 2,
                  "datatype T\ndatatype U\n");
  CHECK(world.slowRuns > before);
  CHECK(world.warned(kB));
  CHECK(!world.warned(kA));
}

}  // namespace

void run() { a_relinked_document_keeps_its_own_languages_validation(); }

}  // namespace lsp_document_builder

int main() {
  cursiv::test::countExpectations();
  language_server::run();
  language_server_runtime::run();
  language_server_main::run();
  execute_command_handler::run();
  lsp_services::run();
  position::run();
  configuration_provider::run();
  lsp_document_builder::run();
  return cursiv::test::report("server");
}
