// The language server without a transport: a recording client keeps what it
// is sent.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/actions/CodeLensProvider.hpp"
#include "cursiv/actions/DocumentColorProvider.hpp"
#include "cursiv/actions/DocumentLinkProvider.hpp"
#include "cursiv/completion/CompletionContext.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/completion/DefaultCompletionProvider.hpp"
#include "cursiv/content/DefaultTextDocumentContentProvider.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/hierarchy/CallHierarchyProvider.hpp"
#include "cursiv/hierarchy/TypeHierarchyProvider.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/navigation/DeclarationProvider.hpp"
#include "cursiv/navigation/ImplementationProvider.hpp"
#include "cursiv/navigation/LinkedEditingRangeProvider.hpp"
#include "cursiv/navigation/TypeDefinitionProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"
#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"
#include "cursiv/semantic/InlayHintProvider.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/services/AbstractExecuteCommandHandler.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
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
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "support/Editor.hpp"
#include "support/RecordingClient.hpp"
#include "support/RefusedAllocation.hpp"
#include "support/SessionClient.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Module.hpp"

namespace lsp = cursiv::lsp;
namespace {

using namespace std::chrono_literals;

using support::HeldBuild;
using support::locations;
using support::on;
using support::refusal_made;
using support::refuse_allocation;

constexpr std::string_view kUri = "file:///w/a.ws";
// A reference to an undeclared type: the document parses, so its diagnostic
// comes from validation, not from the parser's recovery.
constexpr std::string_view kBroken = "entity A { x : Missing }\n";
constexpr std::string_view kRepaired =
    "datatype Missing\nentity A { x : Missing }\n";

// Counts reads and writes under the default locking rules.
struct RecordingLock final : cursiv::DefaultWorkspaceLock {
  using DefaultWorkspaceLock::DefaultWorkspaceLock;
  std::size_t writes = 0;
  std::atomic<int> reads{0};
  void readDocument(std::string_view uri,
                    cursiv::ServiceRequirement requirement,
                    DocumentReadAction action,
                    const cursiv::CancellationToken& token) override {
    ++reads;
    DefaultWorkspaceLock::readDocument(uri, requirement, action, token);
  }
  void readWorkspace(cursiv::DocumentState state, ReadAction action,
                     const cursiv::CancellationToken& token) override {
    ++reads;
    DefaultWorkspaceLock::readWorkspace(state, action, token);
  }
  void write(WriteAction action) override {
    ++writes;
    cursiv::DefaultWorkspaceLock::write(action);
  }
};

// A language that claims two trigger characters and one commit character. The
// answer itself is empty: what is under test is the handshake, not the list.
struct TriggeringCompletion final : cursiv::CompletionProvider {
  [[nodiscard]] lsp::CompletionOptions completionOptions() const override {
    lsp::CompletionOptions options;
    options.triggerCharacters = {".", ":"};
    options.allCommitCharacters = {";"};
    return options;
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
    acceptor("cursiv.echo",
             [](const cursiv::JsonValue::Array& arguments,
                const cursiv::CancellationToken&) -> cursiv::JsonValue {
               return arguments.empty() ? nullptr : arguments.front();
             });
  }
};

// Declares only the two rename operations: `didRenameFiles` records its files,
// `willRenameFiles` returns an edit on the new URI. The other operations
// record their name.
struct RecordingFiles final : cursiv::FileOperationHandler {
  std::vector<lsp::FileRename> renamed;
  mutable std::vector<std::string> told;
  mutable bool cancellable = false;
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
  void didCreateFiles(const lsp::CreateFilesParams&) override {
    told.emplace_back("didCreate");
  }
  void didDeleteFiles(const lsp::DeleteFilesParams&) override {
    told.emplace_back("didDelete");
  }
  std::optional<lsp::WorkspaceEdit> willCreateFiles(
      const lsp::CreateFilesParams&,
      const cursiv::CancellationToken&) const override {
    told.emplace_back("willCreate");
    return lsp::WorkspaceEdit{};
  }
  std::optional<lsp::WorkspaceEdit> willDeleteFiles(
      const lsp::DeleteFilesParams&,
      const cursiv::CancellationToken&) const override {
    told.emplace_back("willDelete");
    return lsp::WorkspaceEdit{};
  }

  std::optional<lsp::WorkspaceEdit> willRenameFiles(
      const lsp::RenameFilesParams& params,
      const cursiv::CancellationToken& token) const override {
    cancellable = token.stop_possible();
    if (params.files.empty()) return std::nullopt;
    lsp::WorkspaceEdit edit;
    std::unordered_map<std::string, std::vector<cursiv::TextEdit>> changes;
    changes[params.files.front().newUri].push_back(
        cursiv::TextEdit{.range = {}, .newText = std::string("renamed")});
    edit.changes = std::move(changes);
    return edit;
  }
};

// Records the two save notifications, and asks for a final line break before
// a save: the edit is measured on the document the request names.
struct RecordingSaves final : cursiv::DocumentSaveHandler {
  lsp::TextDocumentSyncOptions options;
  std::vector<lsp::TextDocumentSaveReason> willSaved;
  std::vector<std::string> saved;

  [[nodiscard]] lsp::TextDocumentSyncOptions saveOptions() const override {
    return options;
  }
  void willSaveDocument(
      const lsp::WillSaveTextDocumentParams& params) override {
    willSaved.push_back(params.reason);
  }
  void didSaveDocument(const lsp::DidSaveTextDocumentParams& params) override {
    saved.push_back(params.textDocument.uri);
  }
  [[nodiscard]] std::vector<cursiv::TextEdit> willSaveDocumentWaitUntil(
      const cursiv::Document& document, const lsp::WillSaveTextDocumentParams&,
      const cursiv::CancellationToken&) const override {
    const std::string_view text = document.textDocument().getText();
    if (text.ends_with('\n')) return {};
    const cursiv::Position end = document.textDocument().positionAt(
        static_cast<cursiv::TextOffset>(text.size()), cursiv::kNoCancel);
    return {cursiv::TextEdit{.range = {end, end}, .newText = "\n"}};
  }
};

// Records notebook saves after the base updates its state.
struct RecordingNotebooks final : cursiv::DefaultNotebookDocuments {
  using DefaultNotebookDocuments::DefaultNotebookDocuments;
  std::vector<std::string> saved;

  void didSave(const lsp::DidSaveNotebookDocumentParams& params) override {
    DefaultNotebookDocuments::didSave(params);
    saved.push_back(params.notebookDocument.uri);
  }
};

// The default services installed as a host would, on the workspace language,
// whose references give linking diagnostics and find-references answers.
struct World {
  cursiv::SharedLspServices shared;
  cursiv::LspServices* ws = nullptr;
  std::unique_ptr<support::RecordingClient> client =
      std::make_unique<support::RecordingClient>();
  cursiv::MemoryFileSystemProvider* disk = nullptr;
  RecordingLock* lock = nullptr;
  // Sends the requests. The notifications of `LanguageServer` are made on
  // `server()`.
  std::unique_ptr<support::SessionClient> session =
      std::make_unique<support::SessionClient>(shared);

  // `disk`: the files the scan finds, and what a closed tab falls back to.
  explicit World(bool withDisk = false) {
    if (withDisk) {
      auto memory = std::make_unique<cursiv::MemoryFileSystemProvider>();
      disk = memory.get();
      shared.fileSystemProvider = std::move(memory);
    }
    auto recordingLock = std::make_unique<RecordingLock>(shared);
    lock = recordingLock.get();
    shared.workspaceLock = std::move(recordingLock);
    cursiv::installDefaultSharedLspServices(shared);
    ws = &support::add_workspace<cursiv::LspServices>(shared);
    shared.languageClient = client.get();
  }

  [[nodiscard]] cursiv::LanguageServer& server() const {
    return *shared.languageServer;
  }

  // The handshake and its acknowledgement: the first subscribes the server
  // to the builder, the second scans the folders the params carried.
  lsp::InitializeResult handshake(
      const lsp::InitializeParams& params = {}) const {
    lsp::InitializeResult result = session->initialize(params);
    server().initialized();
    return result;
  }

  // The server's answer to the request `M`.
  template <class M>
  [[nodiscard]] typename M::Result ask(const typename M::Params& params) const {
    return session->ask<M>(params);
  }

  // Sends the notification `M`, and waits for its end as any request does.
  template <class M>
  void tell(const typename M::Params& params) const {
    session->notify<M>(params);
    (void)symbols("");
  }

  [[nodiscard]] lsp::CompletionList completion(
      const lsp::CompletionParams& params) const {
    return std::get<lsp::CompletionList>(
        ask<lsp::CompletionRequest>(params).value());
  }

  [[nodiscard]] std::vector<lsp::Location> definition(
      std::string_view uri, cursiv::Position at) const {
    return locations(
        ask<lsp::DefinitionRequest>(on<lsp::DefinitionParams>(uri, at)));
  }

  // How many symbols stand at the top of the outline.
  [[nodiscard]] std::size_t outlined(std::string_view uri = kUri) const {
    return std::visit(
        [](const auto& symbols) { return symbols.size(); },
        ask<lsp::DocumentSymbolRequest>(on<lsp::DocumentSymbolParams>(uri))
            .value());
  }

  // The actions, none where the server answers null.
  [[nodiscard]] std::vector<lsp::CodeAction> actions(
      const lsp::CodeActionParams& params) const {
    std::vector<lsp::CodeAction> actions;
    const auto answer = ask<lsp::CodeActionRequest>(params);
    if (answer)
      for (const auto& action : *answer)
        actions.push_back(std::get<lsp::CodeAction>(action));
    return actions;
  }

  // The names a workspace query answers.
  [[nodiscard]] std::vector<std::string> symbols(std::string_view query) const {
    lsp::WorkspaceSymbolParams params;
    params.query = std::string(query);
    std::vector<std::string> names;
    std::visit(
        [&](const auto& found) {
          for (const auto& symbol : found) names.push_back(symbol.name);
        },
        ask<lsp::WorkspaceSymbolRequest>(params).value());
    return names;
  }

  void open(std::string_view text) const {
    support::open(server(), kUri, "workspace", text);
  }

  void change(int version, std::string_view text) const {
    support::change(server(), kUri, version, text);
  }

  void close(std::string_view uri = kUri) const {
    server().didClose(on<lsp::DidCloseTextDocumentParams>(uri));
  }

  // Tells the server what became of these files.
  void watched(
      const std::vector<std::pair<std::string_view, lsp::FileChangeType>>&
          files) const {
    lsp::DidChangeWatchedFilesParams params;
    for (const auto& [uri, type] : files)
      params.changes.push_back({std::string(uri), type});
    server().didChangeWatchedFiles(params);
  }

  // The last publication about `uri`, if any.
  [[nodiscard]] const lsp::PublishDiagnosticsParams* published(
      std::string_view uri = kUri) const {
    for (const auto& params : std::views::reverse(client->published))
      if (params.uri == uri) return &params;
    return nullptr;
  }

  // How many diagnostics that publication holds.
  [[nodiscard]] std::optional<std::size_t> diagnosed(
      std::string_view uri = kUri) const {
    const auto* const last = published(uri);
    if (last == nullptr) return std::nullopt;
    return last->diagnostics.size();
  }

  [[nodiscard]] lsp::InitializeParams folderParams() const {
    lsp::InitializeParams params;
    std::vector<cursiv::WorkspaceFolder> folders;
    folders.push_back(cursiv::WorkspaceFolder{.uri = "file:///w", .name = "w"});
    params.workspaceFolders = std::move(folders);
    return params;
  }
};

void the_installed_defaults_leave_no_slot_missing() {
  const World world;
  CHECK(world.shared.firstMissingService().empty());
  CHECK(world.ws->firstMissingService().empty());
}

// A client reads a capability set to `false` as an absent one.
template <class Options>
[[nodiscard]] bool announces(const std::optional<Options>& capability) {
  return capability.has_value();
}
template <class... Forms>
[[nodiscard]] bool announces(
    const std::optional<std::variant<Forms...>>& capability) {
  const bool* const plain =
      capability.has_value() ? std::get_if<bool>(&*capability) : nullptr;
  return plain != nullptr ? *plain : capability.has_value();
}

// The handshake announces only what is installed; an absent capability means
// unsupported.
void the_handshake_promises_only_what_is_installed() {
  const World world;
  const lsp::InitializeResult result = world.handshake();

  CHECK(announces(result.capabilities.documentSymbolProvider));
  CHECK(announces(result.capabilities.definitionProvider));
  CHECK(announces(result.capabilities.referencesProvider));
  CHECK(announces(result.capabilities.workspaceSymbolProvider));
  CHECK(announces(result.capabilities.renameProvider));
  CHECK(announces(result.capabilities.hoverProvider));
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
  CHECK(!result.capabilities.colorProvider.has_value());
  CHECK(!result.capabilities.linkedEditingRangeProvider.has_value());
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
        _types(lsp::SemanticTokenTypes::kValues.begin(),
               lsp::SemanticTokenTypes::kValues.end()),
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
// the protocol's own legend, `full`, `delta` and `range`.
void the_handshake_announces_the_colours_a_language_installs() {
  World world;
  world.ws->semanticTokenProvider =
      std::make_unique<const cursiv::GrammarSemanticTokenProvider>(*world.ws);
  const lsp::InitializeResult result = world.handshake();
  const lsp::SemanticTokensOptions* const options = colour_options(result);
  CHECK(options != nullptr);
  if (options == nullptr) return;
  CHECK(std::ranges::equal(options->legend.tokenTypes,
                           lsp::SemanticTokenTypes::kValues));
  CHECK(std::ranges::equal(options->legend.tokenModifiers,
                           lsp::SemanticTokenModifiers::kValues));
  CHECK(announces_delta(*options));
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
              lsp::SemanticTokenTypes::kValues.size() + 1 &&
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
  auto query = on<lsp::CompletionParams>(kUri);
  const auto offered = [&] {
    return cursiv::test::offers(world.completion(query), "entity");
  };
  CHECK(offered());
  query.context = {.triggerKind = lsp::CompletionTriggerKind::Invoked};
  CHECK(offered());
  query.context = {.triggerKind = lsp::CompletionTriggerKind::TriggerCharacter,
                   .triggerCharacter = "."};
  CHECK(!offered());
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
  const auto query = on<lsp::CompletionParams>(kUri, {1, 17});
  std::vector<std::string> details;
  const lsp::CompletionList list = world.completion(query);
  for (const lsp::CompletionItem& item : list.items)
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
    const lsp::CompletionList list =
        world.completion(on<lsp::CompletionParams>(kUri, {1, 17}));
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
      const auto* edit = std::get_if<cursiv::TextEdit>(&*at->textEdit);
      CHECK(edit != nullptr && edit->range.start.character == 15 &&
            edit->range.end.character == 17 && edit->newText == "Missing");
    }
  }
}

void hover_and_completion_follow_their_own_format_preferences() {
  using Formats = std::optional<std::vector<std::string>>;
  const std::string markdown = lsp::MarkupKind::Markdown;
  const std::string plain = lsp::MarkupKind::PlainText;
  const Formats none;
  const Formats plainOnly{{plain}};
  const Formats plainFirst{{plain, markdown}};
  const Formats markdownFirst{{markdown, plain}};
  const Formats markdownOnly{{markdown}};
  const Formats unknownFirst{{std::string("custom"), markdown}};
  struct Case {
    Formats hover;
    Formats completion;
    std::string hoverKind;
    std::string completionKind;
  };
  const Case cases[] = {{none, none, plain, plain},
                        {plainOnly, plainOnly, plain, plain},
                        {plainFirst, plainFirst, plain, plain},
                        {markdownFirst, markdownFirst, markdown, markdown},
                        {markdownOnly, none, markdown, plain},
                        {none, markdownOnly, plain, markdown},
                        {plainFirst, unknownFirst, plain, markdown}};
  for (const Case& each : cases) {
    World world;
    lsp::InitializeParams params;
    auto& text = params.capabilities.textDocument.emplace();
    text.hover.emplace().contentFormat = each.hover;
    text.completion.emplace().completionItem.emplace().documentationFormat =
        each.completion;
    (void)world.handshake(params);
    world.open("");

    const lsp::CompletionList list =
        world.completion(on<lsp::CompletionParams>(kUri));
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
    const auto hover =
        world.ask<lsp::HoverRequest>(on<lsp::HoverParams>(kUri, {0, 1}));
    CHECK(hover.has_value());
    if (!hover) continue;
    const auto* content = std::get_if<lsp::MarkupContent>(&hover->contents);
    CHECK(content != nullptr && content->kind == each.hoverKind &&
          content->value.starts_with("Declares an entity"));
  }
}

// A library the scan loads is served by a request sent while the scan runs,
// once it is loaded.
void virtual_content_waits_for_the_workspace_scan() {
  struct HeldLibrary final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
    std::latch release{1};

   protected:
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder>,
        cursiv::FunctionRef<void(std::string_view, std::string)> add) override {
      release.wait();
      add("builtin:/library.ws", "datatype Library");
    }
  };
  struct Content final : cursiv::DefaultTextDocumentContentProvider {
    using DefaultTextDocumentContentProvider::
        DefaultTextDocumentContentProvider;
    mutable bool cancellable = false;
    std::optional<lsp::TextDocumentContentResult> provideTextDocumentContent(
        const lsp::TextDocumentContentParams& params,
        const cursiv::CancellationToken& token) const override {
      cancellable = token.stop_possible();
      return DefaultTextDocumentContentProvider::provideTextDocumentContent(
          params, token);
    }
  };
  World world;
  auto held = std::make_unique<HeldLibrary>(world.shared);
  HeldLibrary& library = *held;
  world.shared.workspaceManager = std::move(held);
  auto provider = std::make_unique<Content>(
      world.shared, std::vector<std::string>{"builtin"});
  const Content& content = *provider;
  world.shared.textDocumentContentProvider = std::move(provider);
  (void)world.session->initialize();
  world.session->notify<lsp::InitializedNotification>({});
  lsp::TextDocumentContentParams params;
  params.uri = "builtin:/library.ws";
  auto answer = world.session->send<lsp::TextDocumentContentRequest>(params);
  CHECK(answer.wait_for(30ms) == std::future_status::timeout);
  library.release.count_down();
  CHECK(answer.get().text == "datatype Library");
  CHECK(content.cancellable);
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
  const auto found = world.definition(kUri, {0, 16});
  CHECK(found.size() == 1 && found.front().uri == kLibrary);
  lsp::TextDocumentContentParams content;
  content.uri = kLibrary;
  CHECK(world.ask<lsp::TextDocumentContentRequest>(content).text ==
        "datatype Library\n");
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
      lsp::FileRename{.oldUri = std::string(kUri), .newUri = "file:///w/b.ws"});

  const auto edit = world.ask<lsp::WillRenameFilesRequest>(params);
  CHECK(handler->cancellable);
  CHECK(edit.has_value() && edit->changes.has_value() &&
        edit->changes->size() == 1);

  world.tell<lsp::DidRenameFilesNotification>(params);
  CHECK(handler->renamed.size() == 1);
  CHECK(!handler->renamed.empty() &&
        handler->renamed.front().newUri == "file:///w/b.ws");

  CHECK(world.ask<lsp::WillCreateFilesRequest>({}).has_value());
  world.tell<lsp::DidCreateFilesNotification>({});
  CHECK(world.ask<lsp::WillDeleteFilesRequest>({}).has_value());
  world.tell<lsp::DidDeleteFilesNotification>({});
  CHECK((handler->told == std::vector<std::string>{"willCreate", "didCreate",
                                                   "willDelete", "didDelete"}));

  // Without a handler, the requests are not served and the notifications reach
  // nobody.
  const World bare;
  (void)bare.handshake();
  CHECK(support::throws<cursiv::RequestError>(
      [&] { (void)bare.ask<lsp::WillRenameFilesRequest>(params); }));
  CHECK(support::throws<cursiv::RequestError>(
      [&] { (void)bare.ask<lsp::WillCreateFilesRequest>({}); }));
  CHECK(support::throws<cursiv::RequestError>(
      [&] { (void)bare.ask<lsp::WillDeleteFilesRequest>({}); }));
  bare.tell<lsp::DidRenameFilesNotification>(params);
  bare.tell<lsp::DidCreateFilesNotification>({});
  bare.tell<lsp::DidDeleteFilesNotification>({});
}

// The optional providers, each method answering its own name.
struct Named final : cursiv::DeclarationProvider,
                     cursiv::TypeDefinitionProvider,
                     cursiv::ImplementationProvider,
                     cursiv::DocumentLinkProvider,
                     cursiv::DocumentColorProvider,
                     cursiv::LinkedEditingRangeProvider,
                     cursiv::CallHierarchyProvider,
                     cursiv::TypeHierarchyProvider,
                     cursiv::InlayHintProvider,
                     cursiv::Formatter {
  using Document = cursiv::Document;
  using Token = cursiv::CancellationToken;
  using Links = std::vector<lsp::LocationLink>;

  static Links link(const std::string& name) {
    return {{.targetUri = "file:///" + name}};
  }
  template <class Item>
  static Item item(std::string name) {
    Item named;
    named.name = std::move(name);
    named.uri = kUri;
    return named;
  }
  Links getDeclaration(const Document&, cursiv::Position,
                       const Token&) const override {
    return link("declaration");
  }
  Links getTypeDefinition(const Document&, cursiv::Position,
                          const Token&) const override {
    return link("typeDefinition");
  }
  Links getImplementation(const Document&, cursiv::Position,
                          const Token&) const override {
    return link("implementation");
  }
  std::vector<lsp::DocumentLink> getDocumentLinks(const Document&,
                                                  const Token&) const override {
    return {{.tooltip = "link"}};
  }
  std::vector<lsp::ColorInformation> getDocumentColors(
      const Document&, const Token&) const override {
    return {{.range = {{0, 0}, {0, 8}}, .color = {.red = 0.5, .alpha = 1}}};
  }
  std::vector<lsp::ColorPresentation> getColorPresentations(
      const Document&, const lsp::Color& color, cursiv::Range range,
      const Token&) const override {
    return {{.label = std::to_string(color.red) + " at " +
                      std::to_string(range.end.character)}};
  }
  std::optional<lsp::LinkedEditingRanges> getLinkedEditingRanges(
      const Document&, cursiv::Position position, const Token&) const override {
    if (position.line != 0) return std::nullopt;
    return lsp::LinkedEditingRanges{.ranges = {{{0, 1}, position}}};
  }
  std::vector<lsp::CallHierarchyItem> prepareCallHierarchy(
      const Document&, cursiv::Position, const Token&) const override {
    return {item<lsp::CallHierarchyItem>("call")};
  }
  std::vector<lsp::CallHierarchyIncomingCall> incomingCalls(
      const lsp::CallHierarchyItem&, const Token&) const override {
    return {{.from = item<lsp::CallHierarchyItem>("incoming")}};
  }
  std::vector<lsp::CallHierarchyOutgoingCall> outgoingCalls(
      const lsp::CallHierarchyItem&, const Token&) const override {
    return {{.to = item<lsp::CallHierarchyItem>("outgoing")}};
  }
  std::vector<lsp::TypeHierarchyItem> prepareTypeHierarchy(
      const Document&, cursiv::Position, const Token&) const override {
    return {item<lsp::TypeHierarchyItem>("type")};
  }
  std::vector<lsp::TypeHierarchyItem> supertypes(const lsp::TypeHierarchyItem&,
                                                 const Token&) const override {
    return {item<lsp::TypeHierarchyItem>("super")};
  }
  std::vector<lsp::TypeHierarchyItem> subtypes(const lsp::TypeHierarchyItem&,
                                               const Token&) const override {
    return {item<lsp::TypeHierarchyItem>("sub")};
  }
  std::vector<lsp::InlayHint> getInlayHints(const Document&, cursiv::Range,
                                            const Token&) const override {
    return {{.label = "hint"}};
  }
  std::vector<cursiv::TextEdit> formatDocument(
      const Document&, const lsp::DocumentFormattingParams&,
      const Token&) const override {
    return {{.range = {}, .newText = "document"}};
  }
  std::vector<cursiv::TextEdit> formatDocumentRange(
      const Document&, const lsp::DocumentRangeFormattingParams&,
      const Token&) const override {
    return {{.range = {}, .newText = "range"}};
  }
};

// A provider a language installs is announced at the handshake, and its
// request reaches it and no other.
void every_optional_provider_is_announced_and_routed() {
  const World world;
  auto& language = *world.ws;
  language.declarationProvider = std::make_unique<Named>();
  language.typeDefinitionProvider = std::make_unique<Named>();
  language.implementationProvider = std::make_unique<Named>();
  language.documentLinkProvider = std::make_unique<Named>();
  language.documentColorProvider = std::make_unique<Named>();
  language.linkedEditingRangeProvider = std::make_unique<Named>();
  language.callHierarchyProvider = std::make_unique<Named>();
  language.typeHierarchyProvider = std::make_unique<Named>();
  language.inlayHintProvider = std::make_unique<Named>();
  language.formatter = std::make_unique<Named>();
  const lsp::ServerCapabilities announced = world.handshake().capabilities;
  CHECK(announces(announced.declarationProvider));
  CHECK(announces(announced.typeDefinitionProvider));
  CHECK(announces(announced.implementationProvider));
  CHECK(announces(announced.documentLinkProvider));
  CHECK(announces(announced.colorProvider));
  CHECK(announces(announced.linkedEditingRangeProvider));
  CHECK(announces(announced.callHierarchyProvider));
  CHECK(announces(announced.typeHierarchyProvider));
  CHECK(announces(announced.inlayHintProvider));
  CHECK(announces(announced.documentFormattingProvider));
  CHECK(announces(announced.documentRangeFormattingProvider));

  world.open("datatype A\n");
  const auto of = [](auto params) {
    params.item.uri = kUri;
    return params;
  };
  const auto leads = [](const lsp::DefinitionRequest::Result& answer,
                        std::string_view name) {
    const std::vector<lsp::Location> found = locations(answer);
    return found.size() == 1 &&
           found.front().uri == "file:///" + std::string(name);
  };
  const auto named = [](const auto& items, std::string_view name) {
    return items.value().size() == 1 && items->front().name == name;
  };
  CHECK(leads(
      world.ask<lsp::DeclarationRequest>(on<lsp::DeclarationParams>(kUri)),
      "declaration"));
  CHECK(leads(world.ask<lsp::TypeDefinitionRequest>(
                  on<lsp::TypeDefinitionParams>(kUri)),
              "typeDefinition"));
  CHECK(leads(world.ask<lsp::ImplementationRequest>(
                  on<lsp::ImplementationParams>(kUri)),
              "implementation"));
  const auto links =
      world.ask<lsp::DocumentLinkRequest>(on<lsp::DocumentLinkParams>(kUri));
  CHECK(links.value().size() == 1 && links->front().tooltip == "link");
  const auto colors =
      world.ask<lsp::DocumentColorRequest>(on<lsp::DocumentColorParams>(kUri));
  CHECK(colors.size() == 1 && colors.front().color.red == 0.5);
  auto picked = on<lsp::ColorPresentationParams>(kUri);
  picked.color.red = 0.25;
  picked.range = {{0, 0}, {0, 8}};
  const auto written =
      world.ask<lsp::ColorPresentationRequest>(std::move(picked));
  CHECK(written.size() == 1 && written.front().label == "0.250000 at 8");
  auto typed = on<lsp::LinkedEditingRangeParams>(kUri);
  typed.position = {0, 5};
  const auto linked = world.ask<lsp::LinkedEditingRangeRequest>(
      lsp::LinkedEditingRangeParams(typed));
  CHECK(linked.value().ranges.size() == 1 &&
        linked->ranges.front().end.character == 5);
  typed.position.line = 1;
  CHECK(!world.ask<lsp::LinkedEditingRangeRequest>(typed).has_value());
  CHECK(named(world.ask<lsp::CallHierarchyPrepareRequest>(
                  on<lsp::CallHierarchyPrepareParams>(kUri)),
              "call"));
  const auto incoming = world.ask<lsp::CallHierarchyIncomingCallsRequest>(
      of(lsp::CallHierarchyIncomingCallsParams{}));
  CHECK(incoming.value().size() == 1 &&
        incoming->front().from.name == "incoming");
  const auto outgoing = world.ask<lsp::CallHierarchyOutgoingCallsRequest>(
      of(lsp::CallHierarchyOutgoingCallsParams{}));
  CHECK(outgoing.value().size() == 1 &&
        outgoing->front().to.name == "outgoing");
  CHECK(named(world.ask<lsp::TypeHierarchyPrepareRequest>(
                  on<lsp::TypeHierarchyPrepareParams>(kUri)),
              "type"));
  CHECK(named(world.ask<lsp::TypeHierarchySupertypesRequest>(
                  of(lsp::TypeHierarchySupertypesParams{})),
              "super"));
  CHECK(named(world.ask<lsp::TypeHierarchySubtypesRequest>(
                  of(lsp::TypeHierarchySubtypesParams{})),
              "sub"));
  CHECK(world.ask<lsp::InlayHintRequest>(on<lsp::InlayHintParams>(kUri))
            .value()
            .size() == 1);
  const auto whole = world.ask<lsp::DocumentFormattingRequest>(
      on<lsp::DocumentFormattingParams>(kUri));
  CHECK(whole.value().size() == 1 && whole->front().newText == "document");
  const auto range = world.ask<lsp::DocumentRangeFormattingRequest>(
      on<lsp::DocumentRangeFormattingParams>(kUri));
  CHECK(range.value().size() == 1 && range->front().newText == "range");
}

// The requests of the providers every language has.
void the_default_providers_answer_their_requests() {
  const World world;
  const auto announced = world.handshake().capabilities;
  CHECK(announces(announced.documentHighlightProvider));
  CHECK(announces(announced.foldingRangeProvider));
  CHECK(announces(announced.selectionRangeProvider));
  world.open("entity E {\n  f: E\n}\n");
  CHECK(world
            .ask<lsp::DocumentHighlightRequest>(
                on<lsp::DocumentHighlightParams>(kUri, {0, 7}))
            .value()
            .size() == 2);
  CHECK(world.ask<lsp::FoldingRangeRequest>(on<lsp::FoldingRangeParams>(kUri))
            .value()
            .size() == 1);
  auto selection = on<lsp::SelectionRangeParams>(kUri);
  selection.positions.push_back({0, 7});
  CHECK(world.ask<lsp::SelectionRangeRequest>(selection).value().size() == 1);
  const auto box = std::get<cursiv::Range>(
      world
          .ask<lsp::PrepareRenameRequest>(
              on<lsp::PrepareRenameParams>(kUri, {0, 7}))
          .value());
  CHECK(box.start.character == 7 && box.end.character == 8);
}

// The server announces the save notifications the handler names and sends
// each to it. The edits before a save are measured on the open document; an
// unopened document gets none.
void the_save_notifications_reach_the_handler() {
  World world;
  auto saves = std::make_unique<RecordingSaves>();
  RecordingSaves& handler = *saves;
  handler.options = {.willSave = true, .willSaveWaitUntil = true, .save = true};
  world.shared.documentSaveHandler = std::move(saves);
  const lsp::InitializeResult result = world.handshake();
  const auto* const sync = std::get_if<lsp::TextDocumentSyncOptions>(
      &*result.capabilities.textDocumentSync);
  CHECK(sync != nullptr && sync->willSave == true &&
        sync->willSaveWaitUntil == true && sync->save.has_value());

  world.open("datatype String");
  auto will = on<lsp::WillSaveTextDocumentParams>(kUri);
  will.reason = lsp::TextDocumentSaveReason::Manual;
  world.tell<lsp::WillSaveTextDocumentNotification>(will);
  CHECK(handler.willSaved.size() == 1 &&
        handler.willSaved.front() == lsp::TextDocumentSaveReason::Manual);
  const std::vector<cursiv::TextEdit> edits =
      world.ask<lsp::WillSaveTextDocumentWaitUntilRequest>(will).value();
  CHECK(edits.size() == 1 && edits.front().newText == "\n" &&
        edits.front().range.start.line == 0 &&
        edits.front().range.start.character == 15);
  will.textDocument.uri = "file:///w/unopened.ws";
  CHECK(world.ask<lsp::WillSaveTextDocumentWaitUntilRequest>(will)
            .value()
            .empty());

  world.tell<lsp::DidSaveTextDocumentNotification>(
      on<lsp::DidSaveTextDocumentParams>(kUri));
  CHECK(handler.saved == std::vector<std::string>{std::string(kUri)});

  // Only the notifications the options name are promised.
  World other;
  auto only = std::make_unique<RecordingSaves>();
  only->options = {.save = true};
  other.shared.documentSaveHandler = std::move(only);
  const lsp::InitializeResult announced = other.handshake();
  const auto* const saveOnly = std::get_if<lsp::TextDocumentSyncOptions>(
      &*announced.capabilities.textDocumentSync);
  CHECK(saveOnly != nullptr && saveOnly->save.has_value() &&
        !saveOnly->willSave.has_value() &&
        !saveOnly->willSaveWaitUntil.has_value());
}

[[nodiscard]] lsp::NotebookCell code_cell(std::string_view uri) {
  return {.kind = lsp::NotebookCellKind::Code, .document = std::string(uri)};
}

[[nodiscard]] lsp::TextDocumentItem cell_text(std::string_view uri,
                                              std::string_view text) {
  lsp::TextDocumentItem item;
  item.uri = uri;
  item.languageId = std::string("workspace");
  item.version = 1;
  item.text = std::string(text);
  return item;
}

[[nodiscard]] std::vector<lsp::NotebookCell> code_cells(
    const std::vector<lsp::TextDocumentItem>& texts) {
  std::vector<lsp::NotebookCell> cells;
  for (const lsp::TextDocumentItem& text : texts)
    cells.push_back(code_cell(text.uri));
  return cells;
}

// The opening, at version 1, of a notebook with one code cell per text.
[[nodiscard]] lsp::DidOpenNotebookDocumentParams opening(
    std::string_view uri, std::vector<lsp::TextDocumentItem> texts) {
  lsp::DidOpenNotebookDocumentParams open;
  open.notebookDocument.uri = uri;
  open.notebookDocument.notebookType = "workspace-notebook";
  open.notebookDocument.version = 1;
  open.notebookDocument.cells = code_cells(texts);
  open.cellTextDocuments = std::move(texts);
  return open;
}

// Its change to version 2, which puts one code cell per text in the place of
// the cells `closed`, `start` being the first of them.
[[nodiscard]] lsp::DidChangeNotebookDocumentParams replacing(
    std::string_view uri, std::uint32_t start,
    const std::vector<std::string_view>& closed,
    std::vector<lsp::TextDocumentItem> texts) {
  lsp::DidChangeNotebookDocumentParams change;
  change.notebookDocument = {.version = 2, .uri = std::string(uri)};
  auto& structure = change.change.cells.emplace().structure.emplace();
  structure.array = {.start = start,
                     .deleteCount = static_cast<std::uint32_t>(closed.size()),
                     .cells = code_cells(texts)};
  structure.didOpen = std::move(texts);
  auto& gone = structure.didClose.emplace();
  for (const std::string_view cell : closed)
    gone.push_back({std::string(cell)});
  return change;
}

// The change of a cell to version 2, with that text.
[[nodiscard]] lsp::NotebookDocumentCellContentChanges cell_change(
    std::string_view uri, std::string_view text) {
  lsp::NotebookDocumentCellContentChanges change;
  change.document.uri = uri;
  change.document.version = 2;
  change.changes.emplace_back(std::nullopt, std::string(text));
  return change;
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
      std::vector<lsp::NotebookCellLanguage>{{.language = "workspace"}};
  options.notebookSelector.emplace_back(std::move(filter));
  options.save = true;
  auto notebooks = std::make_unique<RecordingNotebooks>(options);
  RecordingNotebooks& model = *notebooks;
  world.shared.notebookDocuments = std::move(notebooks);
  const lsp::InitializeResult result = world.handshake();
  CHECK(std::visit(
      [](const auto& announced) {
        return announced.save == true && announced.notebookSelector.size() == 1;
      },
      result.capabilities.notebookDocumentSync.value()));
  const cursiv::Documents& documents = *world.shared.documents;

  const std::size_t writes = world.lock->writes;
  world.server().didOpenNotebookDocument(
      opening(kNotebook,
              {cell_text(kFirst, "datatype String\n"),
               cell_text(kSecond, "entity Person {\n  name : String\n}\n")}));
  CHECK(world.lock->writes == writes + 1);
  const std::shared_ptr<cursiv::Document> second =
      documents.getDocument(kSecond);
  CHECK(second != nullptr && second->isOpen && second->language == world.ws);
  CHECK(documents.getDocument(kFirst) != nullptr);
  CHECK(world.diagnosed(kFirst) == 0 && world.diagnosed(kSecond) == 0);
  const auto holder = model.findNotebookDocumentForCell(kSecond);
  CHECK(holder.has_value() && holder->uri == kNotebook);
  CHECK(model.getNotebookCell(kFirst).has_value());

  // The first cell replaced by a third, and the second edited to name what
  // the third declares.
  auto change =
      replacing(kNotebook, 0, {kFirst}, {cell_text(kThird, "datatype Text\n")});
  change.change.cells->textContent = {
      cell_change(kSecond, "entity Person {\n  name : Text\n}\n")};
  world.server().didChangeNotebookDocument(change);
  CHECK(world.lock->writes == writes + 2);
  CHECK(documents.getDocument(kFirst) == nullptr);
  CHECK(documents.getDocument(kThird) != nullptr);
  CHECK(second->textDocument().getText() ==
        "entity Person {\n  name : Text\n}\n");
  CHECK(world.diagnosed(kSecond) == 0);
  const auto changed = model.getNotebookDocument(kNotebook);
  CHECK(changed.has_value() && changed->version == 2 &&
        changed->cells.size() == 2 &&
        changed->cells.front().document == kThird);
  CHECK(!model.getNotebookCell(kFirst).has_value());

  // A metadata change moves no cell, yet still builds: as a document update,
  // it cancels the build in progress.
  lsp::DidChangeNotebookDocumentParams relabel;
  relabel.notebookDocument = {.version = 3, .uri = std::string(kNotebook)};
  relabel.change.metadata = cursiv::JsonValue::Object{};
  world.server().didChangeNotebookDocument(relabel);
  CHECK(world.lock->writes == writes + 3);
  const auto relabelled = model.getNotebookDocument(kNotebook);
  CHECK(relabelled.has_value() && relabelled->version == 3 &&
        relabelled->metadata.has_value() && relabelled->cells.size() == 2);

  // Editors send changes under the version already held: each is applied. A
  // cell's own version still refuses an older text.
  for (const std::string_view text : {"datatype Word\n", "datatype Late\n"}) {
    lsp::DidChangeNotebookDocumentParams typed;
    typed.notebookDocument = relabel.notebookDocument;
    typed.change.cells.emplace().textContent = {cell_change(kThird, text)};
    world.server().didChangeNotebookDocument(typed);
    CHECK(documents.getDocument(kThird)->textDocument().getText() ==
          "datatype Word\n");
  }
  auto closed = replacing(kNotebook, 0, {kThird}, {});
  auto reopened =
      replacing(kNotebook, 0, {}, {cell_text(kThird, "datatype Text\n")});
  for (auto* const step : {&closed, &reopened}) {
    step->notebookDocument = relabel.notebookDocument;
    world.server().didChangeNotebookDocument(*step);
    CHECK((documents.getDocument(kThird) != nullptr) == (step == &reopened));
    CHECK(model.getNotebookCell(kThird).has_value() == (step == &reopened));
  }

  world.tell<lsp::DidSaveNotebookDocumentNotification>(
      {.notebookDocument = {std::string(kNotebook)}});
  CHECK(model.saved == std::vector<std::string>{std::string(kNotebook)});

  const auto beforeClose = world.lock->writes;
  world.server().didCloseNotebookDocument(
      {.notebookDocument = {std::string(kNotebook)},
       .cellTextDocuments = {{std::string(kThird)}, {std::string(kSecond)}}});
  CHECK(world.lock->writes == beforeClose + 1);
  CHECK(documents.getDocument(kSecond) == nullptr &&
        documents.getDocument(kThird) == nullptr);
  CHECK(!model.getNotebookDocument(kNotebook).has_value() &&
        !model.findNotebookDocumentForCell(kSecond).has_value());
}

// When the notebook store throws on a change, the cells still get their new
// text and are built; the error is then rethrown.
void a_failing_notebook_still_moves_its_cells() {
  constexpr std::string_view kNotebook = "file:///w/book.wsnb";
  constexpr std::string_view kCell = "vscode-notebook-cell:/w/book.wsnb#a";
  struct Deaf final : cursiv::DefaultNotebookDocuments {
    using DefaultNotebookDocuments::DefaultNotebookDocuments;
    void didChange(const lsp::DidChangeNotebookDocumentParams&) override {
      throw std::runtime_error("deaf");
    }
  };
  World world;
  world.shared.notebookDocuments =
      std::make_unique<Deaf>(lsp::NotebookDocumentSyncOptions{});
  (void)world.handshake();
  world.server().didOpenNotebookDocument(
      opening(kNotebook, {cell_text(kCell, kBroken)}));
  CHECK(world.diagnosed(kCell) > 0);

  lsp::DidChangeNotebookDocumentParams change;
  change.notebookDocument = {.version = 2, .uri = std::string(kNotebook)};
  change.change.cells.emplace().textContent = {cell_change(kCell, kRepaired)};
  CHECK(support::throws<std::runtime_error>(
      [&] { world.server().didChangeNotebookDocument(change); }));
  CHECK(world.shared.documents->getDocument(kCell)->textDocument().getText() ==
        kRepaired);
  CHECK(world.diagnosed(kCell) == 0);
}

// A change that replaces every cell of a notebook costs about what opening
// them did, not a comparison per pair of cells: long URIs of one length make
// each comparison cost.
void replacing_every_cell_is_linear_in_the_cells() {
  constexpr std::size_t kCells = 10000;
  const std::string prefix =
      "vscode-notebook-cell:/w/" + std::string(1000, 'n') + ".wsnb#";
  const auto uri = [&](char generation, std::size_t i) {
    const std::string digits = std::to_string(i);
    return prefix + generation + std::string(5 - digits.size(), '0') + digits;
  };
  constexpr std::string_view kNotebook = "file:///w/book.wsnb";
  std::vector<std::string> former;
  std::vector<lsp::TextDocumentItem> before;
  std::vector<lsp::TextDocumentItem> after;
  for (std::size_t i = 0; i < kCells; ++i) {
    former.push_back(uri('a', i));
    before.push_back(cell_text(former.back(), ""));
    after.push_back(cell_text(uri('b', i), ""));
  }
  const auto open = opening(kNotebook, std::move(before));
  const auto change =
      replacing(kNotebook, 0, {former.begin(), former.end()}, std::move(after));

  // The change opens and closes as many cells as the opening opened. The
  // fastest of up to five runs of each leaves out what the machine does beside
  // them.
  using Clock = std::chrono::steady_clock;
  auto fastestOpen = Clock::duration::max();
  auto fastestChange = Clock::duration::max();
  bool linear = false;
  for (int run = 0; run < 5 && !linear; ++run) {
    World world;
    world.shared.notebookDocuments =
        std::make_unique<cursiv::DefaultNotebookDocuments>(
            lsp::NotebookDocumentSyncOptions{});
    (void)world.handshake();
    const auto start = Clock::now();
    world.server().didOpenNotebookDocument(open);
    const auto opened = Clock::now();
    world.server().didChangeNotebookDocument(change);
    fastestChange = std::min(fastestChange, Clock::now() - opened);
    fastestOpen = std::min(fastestOpen, opened - start);
    linear = fastestChange < 4 * fastestOpen;
    const cursiv::Documents& documents = *world.shared.documents;
    CHECK(documents.getDocument(uri('a', 0)) == nullptr &&
          documents.getDocument(uri('b', 0)) != nullptr);
  }
  CHECK(linear);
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
  const auto open = opening(
      notebookUri, {cell_text(cellUris[0], ""), cell_text(cellUris[1], ""),
                    cell_text(cellUris[2], "")});
  // Insert a fourth cell before the second.
  auto change = replacing(notebookUri, 1, {}, {cell_text(cellUris[3], "")});
  auto& updated = change.change.cells->data.emplace();
  for (const auto i : {1, 0, 3})
    updated.push_back(
        {.kind = lsp::NotebookCellKind::Markup, .document = cellUris[i]});

  // A store that throws on a read, or holds a half-copied URI, is not whole.
  const auto whole = [&](const cursiv::DefaultNotebookDocuments& store) {
    try {
      for (const std::string& cell : cellUris) {
        const std::optional<lsp::NotebookDocument> owner =
            store.findNotebookDocumentForCell(cell);
        if (owner.has_value() &&
            std::ranges::none_of(owner->cells,
                                 [&](const lsp::NotebookCell& held) {
                                   return held.document == cell;
                                 }))
          return false;
      }
      const auto notebook = store.getNotebookDocument(notebookUri);
      if (notebook.has_value())
        for (const lsp::NotebookCell& held : notebook->cells) {
          const auto cell = store.getNotebookCell(held.document);
          if (!cell || cell->document != held.document ||
              !store.findNotebookDocumentForCell(held.document))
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
    (void)support::throws<std::bad_alloc>([&] { store.didOpen(open); });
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
      (void)support::throws<std::bad_alloc>([&] { store.didChange(change); });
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
        const auto inserted = store.getNotebookCell(cellUris[3]);
        CHECK(structural
                  ? inserted && inserted->kind == lsp::NotebookCellKind::Markup
                  : !inserted);
        break;
      }
    }
  }
}

// An open that fails still builds, and finishes the build it cut.
void a_refused_open_still_builds() {
  const World world;
  (void)world.handshake();
  world.open("datatype A\n");
  const std::string_view uri = kUri;
  std::stop_source stop;
  stop.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    world.shared.documentBuilder->update({&uri, 1}, {}, stop.get_token());
  }));
  const auto document = world.shared.documents->getDocument(uri);
  CHECK(document->state.load() < cursiv::DocumentState::Validated);
  CHECK(support::throws<cursiv::ServiceRegistryError>([&] {
    support::open(world.server(), "untitled:other", "unknown", "x\n");
  }));
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
}

// A document's diagnostics leave as soon as it is validated, while the rest of
// the workspace is still being validated.
void diagnostics_do_not_wait_for_the_workspace() {
  constexpr std::string_view kSlow = "file:///w/slow.ws";
  const World world(true);
  std::atomic<bool> published{false};
  world.ws->validationRegistry->registerAfterDocument(
      [&](const cursiv::Document& document, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken&) {
        if (document.uri == kSlow)
          published = world.client->awaitPublication(kUri);
      },
      &cursiv::kFast);
  (void)world.handshake();
  const std::string_view changed[] = {kUri, kSlow};
  world.disk->addFile(kUri, std::string(kBroken));
  world.disk->addFile(kSlow, "datatype Slow\n");
  world.shared.workspaceLock->write(
      [&](const cursiv::CancellationToken& token) {
        world.shared.documentBuilder->update(changed, {}, token);
      });
  CHECK(published);
  CHECK(world.client->published.size() == 1 && world.diagnosed() == 1);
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
    (void)support::throws<std::runtime_error>([&] {
      const int next = version++;
      world.change(next, "datatype A" + std::to_string(next) + "\n");
    });
  };
  builder.fails = true;
  change();
  CHECK(world.client->shown.size() == 1);
  if (world.client->shown.size() != 1) return;
  const lsp::ShowMessageParams& shown = world.client->shown.front();
  CHECK(shown.type == lsp::MessageType::Error);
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

// A document whose text does not change keeps its diagnostics on the client
// while the workspace relinks it: no empty publication comes before the new
// one.
void a_relinked_document_is_not_cleared_before_its_verdict() {
  const World world;
  (void)world.handshake();
  world.open(kBroken);
  CHECK(world.diagnosed() == 1);
  const std::size_t before = world.client->published.size();
  // A new declaration elsewhere relinks every document with an unresolved
  // name; this one still names nothing.
  support::open(world.server(), "file:///w/b.ws", "workspace",
                "datatype Other\n");
  std::vector<std::size_t> verdicts;
  for (std::size_t i = before; i < world.client->published.size(); ++i)
    if (world.client->published[i].uri == kUri)
      verdicts.push_back(world.client->published[i].diagnostics.size());
  CHECK(std::ranges::none_of(verdicts, [](std::size_t n) { return n == 0; }));
  CHECK(world.diagnosed() == 1);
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
  constexpr std::string_view other = "file:///w/other.ws";
  world.ws->validationRegistry->registerAfterDocument(
      [&](const cursiv::Document& document, cursiv::ValidationAcceptor& accept,
          const cursiv::CancellationToken&) {
        if (document.uri == other)
          accept.diagnostic(cursiv::TextRange{0, 8},
                            cursiv::DiagnosticSeverity::Warning, "Noted.");
      },
      &cursiv::kFast);
  (void)world.handshake();
  support::open(world.server(), other, "workspace", "datatype Independent\n");
  world.open("datatype A\n");
  CHECK(world.diagnosed(other) == 1);
  observed.watched = observed.getDocumentId(other);
  observed.reads = 0;
  world.change(2, "datatype B\n");
  CHECK(observed.reads == 0);
}

void removal_precedes_a_cancelled_build() {
  const World world(true);
  (void)world.handshake();
  std::stop_source stop;
  stop.request_stop();
  const std::string_view uri = kUri;
  const auto update = [&](std::span<const std::string_view> changed) {
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      world.shared.documentBuilder->update(changed, {&uri, 1},
                                           stop.get_token());
    }));
  };

  world.open(kBroken);
  const auto count = world.client->published.size();
  CHECK(count != 0);
  update({&uri, 1});
  CHECK(world.shared.documents->hasDocument(uri));
  CHECK(world.client->published.size() == count);
  update({});
  CHECK(!world.shared.documents->hasDocument(uri));
  const auto* removed = world.published();
  CHECK(removed && !removed->version && removed->diagnostics.empty());
  CHECK(world.client->published.size() == count + 1);
}

// A broken text is diagnosed, and the edit that repairs it publishes an empty
// list. Every validation of an open document publishes, clean or not.
void an_edit_republishes_what_it_repaired() {
  const World world;
  (void)world.handshake();

  world.open(kBroken);
  CHECK(world.diagnosed() > 0);

  world.change(2, kRepaired);
  CHECK(world.diagnosed() == 0 && world.published()->version == 2);

  const std::size_t before = world.client->published.size();
  world.change(3, "datatype Other\n");
  CHECK(world.client->published.size() == before + 1);
  CHECK(world.diagnosed() == 0 && world.published()->version == 3);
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
      const auto* snapshot = world.published();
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
    CHECK(support::reaches(world.shared, kUri, cursiv::DocumentState::Parsed));
    CHECK(!support::reaches(world.shared, kUri,
                            cursiv::DocumentState::IndexedContent));
    CHECK(world.outlined() != 0);
    CHECK(
        !world.ask<lsp::HoverRequest>(on<lsp::HoverParams>(kUri)).has_value());
    world.change(2, "datatype Bug");
    failed(2);
    world.change(3, "datatype Fixed");
    CHECK(world.diagnosed() == 0 && world.published()->version == 3);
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
  auto params = on<lsp::DidChangeTextDocumentParams>(kUri);
  params.textDocument.version = 2;
  params.contentChanges = {{std::nullopt, "datatype All\ndatatype Two\n"},
                           {cursiv::Range{{0, 9}, {1, 12}}, "Every"}};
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
  auto params = on<lsp::CodeActionParams>(kUri);
  params.range = {{0, 0}, {10, 0}};
  CHECK(!world.actions(params).empty());
  const unsigned calls = count->calls;
  world.change(2, broken);
  CHECK(document->textDocument().version() == 2);
  CHECK(document->parseResult.value == tree);
  CHECK(count->calls == calls);
  CHECK(!world.actions(params).empty());
  CHECK(world.published() != nullptr && world.published()->version == 2);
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
    const std::string uri = document.uri;
    const cursiv::TextEdit x{.range = {}, .newText = std::string("x")};
    std::vector<lsp::CodeAction> actions(2);
    actions[0].title = "plain";
    auto& changes = actions[0].edit.emplace().changes.emplace();
    changes[uri].push_back(x);
    changes["file:///w/other.ws"].push_back(x);
    actions[1].title = "written";
    lsp::WorkspaceEdit& written = actions[1].edit.emplace();
    written.changes.emplace()[uri].push_back(x);
    lsp::CreateFile created;
    created.uri = "file:///w/new.ws";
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
  world.disk->addFile(kUri, std::string(kRepaired));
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
  const auto asked = on<lsp::CodeActionParams>(kUri);
  const std::vector<lsp::CodeAction> actions = world.actions(asked);
  CHECK(actions.size() == 2);
  if (actions.size() != 2) return;

  const lsp::WorkspaceEdit& plain = *actions[0].edit;
  CHECK(!plain.changes.has_value());
  CHECK(plain.documentChanges && plain.documentChanges->size() == 2);
  if (plain.documentChanges)
    for (const auto& change : *plain.documentChanges) {
      const auto& target = std::get<lsp::TextDocumentEdit>(change).textDocument;
      CHECK(target.version &&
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
  const auto closed = world.actions(asked);
  CHECK(closed.size() == 2 && closed[0].edit &&
        closed[0].edit->documentChanges &&
        closed[0].edit->documentChanges->size() == 2);
  if (closed.size() == 2 && closed[0].edit && closed[0].edit->documentChanges)
    for (const auto& change : *closed[0].edit->documentChanges) {
      const auto& target = std::get<lsp::TextDocumentEdit>(change).textDocument;
      CHECK(!target.version.has_value() ==
            (target.uri == asked.textDocument.uri));
    }
}

// Leaves the edit of its action and the command of its lens to their resolve,
// which fills them with the text of the document they are resolved on, and
// only for an item that brings its own data back.
[[nodiscard]] bool owns(const std::optional<cursiv::JsonValue>& data) {
  return data.has_value() && data->isString() && data->string() == "own";
}

struct DeferredActions final : cursiv::CodeActionProvider {
  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const cursiv::Document&, const lsp::CodeActionParams&,
      const cursiv::CancellationToken&) const override {
    lsp::CodeAction action;
    action.title = "deferred";
    action.data = cursiv::JsonValue("own");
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
    action.edit.emplace().changes.emplace()[document.uri].push_back(
        cursiv::TextEdit{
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
    lens.data = cursiv::JsonValue("own");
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

// A language that defers its actions and its lenses.
struct Deferring : World {
  Deferring() {
    ws->codeActionProvider = std::make_unique<const DeferredActions>();
    ws->codeLensProvider = std::make_unique<const DeferredLenses>();
  }
};

// A client that resolves gets the action without its edit and the lens
// without its command; each resolve reaches the provider of the document they
// came from, with their own data, until that document changes. A client that
// cannot resolve, or does not give `data` back, gets them filled in at once.
void deferred_actions_and_lenses_resolve_on_their_document() {
  const Deferring world;
  lsp::InitializeParams lazy;
  auto& text = lazy.capabilities.textDocument.emplace();
  auto& actionsClient = text.codeAction.emplace();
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
  const auto actionsAsked = on<lsp::CodeActionParams>(kUri);
  const auto lensesAsked = on<lsp::CodeLensParams>(kUri);
  const auto actions = world.actions(actionsAsked);
  const std::vector<lsp::CodeLens> lenses =
      world.ask<lsp::CodeLensRequest>(lensesAsked).value();
  CHECK(actions.size() == 2 && !actions.front().edit.has_value());
  CHECK(lenses.size() == 1 && !lenses.front().command.has_value());
  if (actions.size() != 2 || lenses.size() != 1) return;

  const lsp::CodeAction action =
      world.ask<lsp::CodeActionResolveRequest>(actions.front());
  CHECK(edited_text(action) == kRepaired && owns(action.data));
  const lsp::CodeLens lens =
      world.ask<lsp::CodeLensResolveRequest>(lenses.front());
  CHECK(lens.command.has_value() && lens.command->title == kRepaired &&
        owns(lens.data));
  lsp::CodeAction foreign;
  foreign.title = "foreign";
  foreign.data = cursiv::JsonValue("own");
  CHECK(!world.ask<lsp::CodeActionResolveRequest>(foreign).edit.has_value());

  world.change(2, kBroken);
  CHECK(!world.ask<lsp::CodeActionResolveRequest>(actions.front())
             .edit.has_value());
  CHECK(!world.ask<lsp::CodeLensResolveRequest>(lenses.front())
             .command.has_value());

  lsp::InitializeParams forgetful = lazy;
  forgetful.capabilities.textDocument->codeAction->dataSupport = false;
  const Deferring keeping;
  (void)keeping.handshake(forgetful);
  keeping.open(kBroken);
  const auto kept = keeping.actions(actionsAsked);
  CHECK(kept.size() == 2 && edited_text(kept.front()) == kBroken &&
        owns(kept.front().data));

  const Deferring filling;
  (void)filling.handshake();
  filling.open(kBroken);
  const auto eager = filling.actions(actionsAsked);
  CHECK(eager.size() == 2 && edited_text(eager.front()) == kBroken &&
        owns(eager.front().data));
  if (eager.size() == 2) CHECK(!eager.back().edit.has_value());
  const std::vector<lsp::CodeLens> shown =
      filling.ask<lsp::CodeLensRequest>(lensesAsked).value();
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
  const auto other = "file:///w/b.ws";
  support::open(world.server(), other, "workspace", "entity E {}");
  support::change(world.server(), other, 7, "entity E { f : T }");
  auto rename = on<lsp::RenameParams>(kUri, {0, 9});
  rename.newName = "Text";
  const auto result = world.ask<lsp::RenameRequest>(rename);
  CHECK(result && !result->changes && result->documentChanges &&
        result->documentChanges->size() == 2);
  if (result && result->documentChanges)
    for (const auto& change : *result->documentChanges) {
      const auto& edit = std::get<lsp::TextDocumentEdit>(change);
      CHECK(edit.textDocument.version &&
            edit.textDocument.version.value() ==
                (edit.textDocument.uri == other ? 7 : 1));
      CHECK(edit.edits.size() == 1);
    }
  lsp::RenameFilesParams files;
  files.files.push_back({.oldUri = rename.textDocument.uri, .newUri = other});
  const auto beforeMove = world.ask<lsp::WillRenameFilesRequest>(files);
  CHECK(beforeMove && beforeMove->documentChanges &&
        beforeMove->documentChanges->size() == 1);
  if (beforeMove && beforeMove->documentChanges &&
      beforeMove->documentChanges->size() == 1) {
    const auto& edit =
        std::get<lsp::TextDocumentEdit>(beforeMove->documentChanges->front());
    CHECK(edit.textDocument.version && edit.textDocument.version.value() == 7);
  }
}

void requests_use_the_language_attached_to_an_untitled_document() {
  World world;
  (void)world.handshake();
  constexpr std::string_view kUntitled = "untitled:Example";
  support::open(world.server(), kUntitled, "workspace",
                "/** The type. */\ndatatype String\nentity A { x : String }\n");
  CHECK(world.outlined(kUntitled) != 0);
  const auto found = world.definition(kUntitled, {2, 17});
  CHECK(found.size() == 1);
  if (!found.empty()) {
    CHECK(found.front().range.start.line == 1);
    CHECK(found.front().range.start.character == 9);
  }
  CHECK(world.ask<lsp::HoverRequest>(on<lsp::HoverParams>(kUntitled, {2, 17}))
            .has_value());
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

  CHECK(world.symbols("Missing") == std::vector<std::string>{"Missing"});
}

void a_ready_outline_needs_only_one_read() {
  const World world;
  (void)world.handshake();
  world.open(kRepaired);
  const int before = world.lock->reads.load();
  CHECK(world.outlined() == 2);
  CHECK(world.lock->reads == before + 1);
}

void a_reference_request_does_not_wait_on_a_built_document() {
  const World world;
  (void)world.handshake();
  world.open(kRepaired);

  // The `Missing` written inside the entity.
  auto params = on<lsp::ReferenceParams>(kUri, {1, 15});
  params.context.includeDeclaration = true;
  CHECK(!world.ask<lsp::ReferencesRequest>(params).value().empty());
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

  // The `Missing` written inside the entity.
  auto params = on<lsp::ReferenceParams>(kUri, {2, 15});
  params.context.includeDeclaration = true;
  auto asked = world.session->send<lsp::ReferencesRequest>(params);
  CHECK(asked.wait_for(2s) == std::future_status::ready);
  release.count_down();
  edit.get();
  std::vector<std::pair<std::uint32_t, std::uint32_t>> starts;
  const std::vector<lsp::Location> found = asked.get().value();
  for (const lsp::Location& location : found)
    starts.emplace_back(location.range.start.line,
                        location.range.start.character);
  std::ranges::sort(starts);
  CHECK((starts == std::vector<std::pair<std::uint32_t, std::uint32_t>>{
                       {1, 9}, {2, 15}}));
}

// The edits before a save, the text behind a URI and the edits of a renamed
// file are answered while a validation runs.
void a_save_a_text_and_a_renamed_file_do_not_wait_for_validation() {
  World world;
  auto saves = std::make_unique<RecordingSaves>();
  saves->options = {.willSaveWaitUntil = true};
  world.shared.documentSaveHandler = std::move(saves);
  world.shared.fileOperationHandler = std::make_unique<RecordingFiles>();
  (void)world.handshake();
  world.open("datatype String");
  HeldBuild held(*world.shared.documentBuilder,
                 cursiv::DocumentState::Validated);
  auto edit =
      std::async(std::launch::async, [&] { world.change(2, "datatype Text"); });
  held.reached.wait();

  auto will = on<lsp::WillSaveTextDocumentParams>(kUri);
  will.reason = lsp::TextDocumentSaveReason::Manual;
  auto saved =
      world.session->send<lsp::WillSaveTextDocumentWaitUntilRequest>(will);
  auto text = world.session->send<lsp::TextDocumentContentRequest>(
      {.uri = "virtual:one"});
  auto renamed = world.session->send<lsp::WillRenameFilesRequest>({});
  CHECK(saved.wait_for(2s) == std::future_status::ready);
  CHECK(text.wait_for(2s) == std::future_status::ready);
  CHECK(renamed.wait_for(2s) == std::future_status::ready);
  held.release.count_down();
  edit.get();
  const std::vector<cursiv::TextEdit> edits = saved.get().value();
  CHECK(edits.size() == 1 && edits.front().range.start.character == 13);
}

// A lens counts what the other documents refer to: it waits for all of them,
// not for its own alone.
void a_code_lens_waits_for_every_document() {
  constexpr std::string_view kOther = "file:///w/other.ws";
  struct Lenses final : cursiv::CodeLensProvider {
    const cursiv::WorkspaceLock& lock;
    explicit Lenses(const cursiv::WorkspaceLock& held) : lock(held) {}
    [[nodiscard]] std::vector<lsp::CodeLens> provideCodeLens(
        const cursiv::Document&,
        const cursiv::CancellationToken&) const override {
      if (lock.publishedState() < cursiv::DocumentState::IndexedReferences)
        return {};
      return {lsp::CodeLens{}};
    }
  };
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(1);
  world.ws->codeLensProvider = std::make_unique<Lenses>(*world.lock);
  (void)world.handshake();
  support::add(world.shared, kOther, "entity O { x : Missing }\n");
  // Holds the other document short of its references, once this one is done.
  std::latch indexed{1};
  std::latch release{1};
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.documentPhase = [&](cursiv::Document& document, auto reached) {
        if (document.uri == kOther && reached == cursiv::DocumentState::Linked)
          release.wait();
        else if (document.uri == kUri &&
                 reached == cursiv::DocumentState::IndexedReferences)
          indexed.count_down();
      }});
  auto opened =
      std::async(std::launch::async, [&] { world.open("datatype Missing"); });
  indexed.wait();

  auto lenses =
      world.session->send<lsp::CodeLensRequest>(on<lsp::CodeLensParams>(kUri));
  CHECK(lenses.wait_for(100ms) == std::future_status::timeout);
  release.count_down();
  opened.get();
  CHECK(lenses.get().value().size() == 1);
}

// A host chooses what a request waits for: a hover at `Parsed` is answered
// while the build is held short of `Linked`, which a definition still waits
// for.
void a_host_chooses_the_state_a_request_waits_for() {
  struct Hovers final : cursiv::HoverProvider {
    [[nodiscard]] std::optional<lsp::Hover> getHoverContent(
        const cursiv::Document&, cursiv::Position,
        const cursiv::CancellationToken&) const override {
      return lsp::Hover{};
    }
  };
  World world;
  world.shared.requestStates.hover = cursiv::DocumentState::Parsed;
  world.ws->hoverProvider = std::make_unique<Hovers>();
  (void)world.handshake();
  world.open(kRepaired);
  // The next build, held once its documents are indexed, short of `Linked`.
  HeldBuild held(*world.shared.documentBuilder,
                 cursiv::DocumentState::IndexedContent);
  auto edit = std::async(std::launch::async, [&] {
    world.change(2, "\n" + std::string(kRepaired));
  });
  held.reached.wait();

  auto parsed =
      world.session->send<lsp::HoverRequest>(on<lsp::HoverParams>(kUri));
  CHECK(parsed.wait_for(2s) == std::future_status::ready);
  auto linked = world.session->send<lsp::DefinitionRequest>(
      on<lsp::DefinitionParams>(kUri, {2, 15}));
  CHECK(linked.wait_for(100ms) == std::future_status::timeout);
  held.release.count_down();
  edit.get();
  CHECK(parsed.get().has_value());
  CHECK(locations(linked.get()).size() == 1);
}

// A URI no language claims answers empty instead of waiting for a build that
// will never come.
void a_request_on_an_unknown_document_answers_empty() {
  const World world;
  (void)world.handshake();
  CHECK(world.outlined("file:///w/nobody.ws") == 0);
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
  cursiv::JsonValue::Array arguments;
  arguments.emplace_back(std::string("hello"));
  params.arguments = std::move(arguments);
  const auto answer = world.ask<lsp::ExecuteCommandRequest>(params);
  CHECK(answer && answer->isString() && answer->string() == "hello");

  // An unknown name is the caller's mistake, and it answers the same null.
  params.command = "cursiv.nothing";
  CHECK(!world.ask<lsp::ExecuteCommandRequest>(params).has_value());

  const World bare;
  CHECK(!bare.handshake().capabilities.executeCommandProvider.has_value());
  lsp::ExecuteCommandParams asked;
  asked.command = "cursiv.echo";
  CHECK(!bare.ask<lsp::ExecuteCommandRequest>(asked).has_value());
}

// Cancels the first build it sees once its content is indexed.
struct CutBuild {
  bool cut = false;
  support::Listening listening;
  explicit CutBuild(const cursiv::SharedCoreServices& shared)
      : listening(*shared.documentBuilder,
                  {.buildPhase = [this, &shared](cursiv::DocumentState reached,
                                                 auto) {
                    if (reached == cursiv::DocumentState::IndexedContent &&
                        !std::exchange(cut, true))
                      shared.workspaceLock->cancelWrite();
                  }}) {}
};

// A scanned file that was never opened publishes the diagnostics it has: that
// is how they reach the client's problems view.
void a_scanned_document_publishes_without_a_tab() {
  constexpr std::string_view kB = "file:///w/b.ws";
  // The last case interrupts indexing before the configuration arrives.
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
    world.disk->addFile(
        kB, configuration ? "entity lower { }\n" : std::string(kBroken));
    lsp::InitializeParams params = world.folderParams();
    if (configuration)
      params.capabilities.workspace.emplace().configuration = true;
    params.rootUri = root == 0 ? "file:///elsewhere" : "file:///w";
    params.rootPath = root == 2 ? "/w" : "/elsewhere";
    if (root == 1 || root == 2) params.workspaceFolders.reset();
    if (root == 2) params.rootUri = std::nullopt;
    if (root == 3)
      params.workspaceFolders = std::vector<cursiv::WorkspaceFolder>{};
    if (root == 4) params.workspaceFolders.emplace();
    std::optional<CutBuild> cut;
    if (root == 5) cut.emplace(world.shared);
    (void)world.handshake(params);
    const auto scanned = [&] {
      return world.shared.documents->getDocument(kB);
    };
    if (root == 5)
      CHECK(cut->cut &&
            scanned()->state.load() == cursiv::DocumentState::IndexedContent);

    if (root < 3)
      CHECK(world.diagnosed(kB) > 0);
    else  // Empty folders or a scan not yet validated.
      CHECK(world.published(kB) == nullptr);
    if (configuration) {
      const auto* tree = scanned()->parseResult.value;
      CHECK(static_cast<bool>(world.client->answer));
      if (!world.client->answer) continue;
      world.client->answer({cursiv::JsonValue::parse(
          R"({"validation":{"categories":["built-in"]}})")});
      // Only diagnostics already shown are cleared.
      CHECK(scanned()->state.load() == cursiv::DocumentState::Validated);
      CHECK(world.diagnosed(kB) ==
            (root == 0 ? std::optional<std::size_t>(0) : std::nullopt));

      lsp::DidChangeConfigurationParams removed;
      removed.settings = cursiv::JsonValue(cursiv::JsonValue::Object{});
      world.shared.configurationProvider->updateConfiguration(removed);
      world.client->answer({cursiv::JsonValue(nullptr)});
      CHECK(world.diagnosed(kB) > 0);
      CHECK(scanned()->parseResult.value == tree);
    }
  }
}

// A closed document is published while it has diagnostics, and once more when
// they are gone. An open one is published each time it is validated.
void a_closed_document_is_published_for_its_diagnostics_alone() {
  constexpr std::string_view kB = "file:///w/b.ws";
  const World world(true);
  world.disk->addFile(kB, "datatype B\n");
  (void)world.handshake(world.folderParams());
  const auto scanned = world.shared.documents->getDocument(kB);
  CHECK(scanned && scanned->state.load() == cursiv::DocumentState::Validated);
  CHECK(world.client->published.empty());

  const auto saved = [&](std::string_view text) {
    world.disk->addFile(kB, std::string(text));
    world.watched({{kB, lsp::FileChangeType::Changed}});
    return world.client->published.size();
  };
  CHECK(saved(kBroken) == 1 && world.diagnosed(kB) == 1);
  CHECK(saved(kRepaired) == 2 && world.diagnosed(kB) == 0);
  CHECK(saved("datatype C\n") == 2);

  // Opened with the saved text, and with the version the file has.
  lsp::DidOpenTextDocumentParams opened;
  opened.textDocument.uri = std::string(kB);
  opened.textDocument.languageId = std::string("workspace");
  opened.textDocument.version = 0;
  opened.textDocument.text = "datatype C\n";
  world.server().didOpen(opened);
  CHECK(world.client->published.size() == 3 && world.diagnosed(kB) == 0);
  support::change(world.server(), kB, 2, "datatype D\n");
  CHECK(world.client->published.size() == 4 && world.diagnosed(kB) == 0);

  // The saved text is validated for a closed tab, then its file goes: the
  // client shows nothing about it.
  world.close(kB);
  world.disk->erase(kB);
  world.watched({{kB, lsp::FileChangeType::Deleted}});
  CHECK(world.shared.documents->getDocument(kB) == nullptr);
  CHECK(world.client->published.size() == 4);
}

// A language is validated again when its `validation` setting changes, and for
// no other setting: at startup a broken document is published once.
void only_the_validation_setting_validates_again() {
  const World world(true);
  world.disk->addFile("file:///w/b.ws", std::string(kBroken));
  lsp::InitializeParams params = world.folderParams();
  params.capabilities.workspace.emplace().configuration = true;
  (void)world.handshake(params);
  // How many publications there are once the client has answered `settings`.
  const auto answered = [&](std::string_view settings) {
    lsp::DidChangeConfigurationParams changed;
    changed.settings = cursiv::JsonValue(nullptr);
    world.shared.configurationProvider->updateConfiguration(changed);
    world.client->answer({cursiv::JsonValue::parse(settings)});
    return world.client->published.size();
  };
  CHECK(world.client->published.size() == 1);
  world.client->answer({cursiv::JsonValue(nullptr)});
  CHECK(world.client->published.size() == 1);
  CHECK(answered("{}") == 1);
  CHECK(answered(R"({"server":{"path":""}})") == 1);
  CHECK(answered(R"({"validation":["built-in"]})") == 2);
  CHECK(answered(R"({"validation":["built-in"],"server":{}})") == 2);
  CHECK(answered("null") == 3);
  CHECK(answered(R"({"validation":{"level":1}})") == 4);
  CHECK(answered(R"({"validation":{"level":2}})") == 5);
  CHECK(answered("null") == 6);

  // A build cut short has already dropped the results of the former setting.
  CutBuild cut(world.shared);
  CHECK(answered(R"({"validation":["built-in"]})") == 6);
  CHECK(cut.cut);
  CHECK(answered("null") == 7);
}

// The write of a setting resumes the build cut before it, with no document of
// its language too.
void a_setting_leaves_a_built_workspace() {
  const World world;
  lsp::InitializeParams params;
  params.capabilities.workspace.emplace().configuration = true;
  (void)world.handshake(params);
  world.client->answer({cursiv::JsonValue(nullptr)});
  cursiv::WorkspaceLock& lock = *world.shared.workspaceLock;
  lock.write([&](const cursiv::CancellationToken& token) {
    lock.cancelWrite();
    world.shared.documentBuilder->update({}, {}, token);
  });
  CHECK(lock.publishedState() < cursiv::DocumentState::Validated);
  lsp::DidChangeConfigurationParams changed;
  changed.settings = cursiv::JsonValue(nullptr);
  world.shared.configurationProvider->updateConfiguration(changed);
  world.client->answer(
      {cursiv::JsonValue::parse(R"({"validation":["built-in"]})")});
  CHECK(lock.publishedState() == cursiv::DocumentState::Validated);
}

// Closing a tab returns the document to its file: a clean buffer over a broken
// file leaves the file's diagnostics, and a broken buffer with no file leaves
// the workspace with an empty, unversioned publication.
void a_closed_tab_keeps_the_verdict_of_its_file() {
  const World world(true);
  world.disk->addFile(kUri, std::string(kBroken));
  (void)world.handshake(world.folderParams());
  world.open(kRepaired);
  CHECK(world.diagnosed() == 0);

  world.close();
  CHECK(world.diagnosed() > 0);
  CHECK(world.shared.documents->getDocument(kUri) != nullptr);

  const World bare;
  (void)bare.handshake();
  bare.open(kBroken);
  bare.close();
  CHECK(bare.diagnosed() == 0 && !bare.published()->version.has_value());
  CHECK(bare.shared.documents->getDocument(kUri) == nullptr);
}

// A file created outside the editor joins the workspace through the watcher,
// and its diagnostics reach the client.
void a_watched_file_joins_the_workspace() {
  const World world(true);
  (void)world.handshake(world.folderParams());
  constexpr std::string_view kCreated = "file:///w/c.ws";
  world.disk->addFile(kCreated, std::string(kBroken));
  world.watched({{kCreated, lsp::FileChangeType::Created}});
  CHECK(world.shared.documents->getDocument(kCreated) != nullptr);
  CHECK(world.diagnosed(kCreated) > 0);
}

void a_replaced_folder_keeps_only_live_files_and_open_buffers() {
  const World world(true);
  constexpr std::string_view folder = "file:///w/lib";
  constexpr std::string_view old = "file:///w/lib/old.ws";
  constexpr std::string_view open = "file:///w/lib/open.ws";
  world.disk->addFile(old, "datatype Old\nentity A { x : Missing }\n");
  world.disk->addFile(open, "datatype Saved\n");
  (void)world.handshake(world.folderParams());
  CHECK(world.diagnosed(old) == 1);
  support::open(world.server(), open, "workspace", "datatype Buffered\n");
  world.open("entity E { f : Old }\n");
  CHECK(world.symbols("Old").size() == 1);

  world.disk->erase(folder);
  world.disk->addFile("file:///w/lib/new.ws", "datatype New\n");
  world.watched({{folder, lsp::FileChangeType::Deleted},
                 {folder, lsp::FileChangeType::Created}});

  CHECK(!world.shared.documents->hasDocument(old));
  CHECK(world.symbols("Old").empty());
  CHECK(world.symbols("New").size() == 1);
  CHECK(world.symbols("Buffered").size() == 1);
  CHECK(world.diagnosed(old) == 0 && !world.published(old)->version);
  CHECK(world.diagnosed() > 0);
}

// A folder added to the workspace is scanned. One removed takes its files with
// it, except an open one and one that another folder holds.
void the_workspace_follows_its_folders() {
  const World world(true);
  world.disk->addFile(kUri, "entity E { f : Lib }\n");
  constexpr std::string_view kLib = "file:///lib/lib.ws";
  constexpr std::string_view kBad = "file:///lib/bad.ws";
  constexpr std::string_view kOpen = "file:///lib/open.ws";
  constexpr std::string_view kKept = "file:///lib/in/kept.ws";
  world.disk->addFile(kLib, "datatype Lib\n");
  world.disk->addFile(kBad, std::string(kBroken));
  world.disk->addFile(kOpen, "datatype Open\n");
  world.disk->addFile(kKept, "datatype Kept\n");
  const lsp::InitializeResult result = world.handshake(world.folderParams());
  const auto& folders = result.capabilities.workspace->workspaceFolders;
  const auto* const announced =
      folders.has_value() && folders->changeNotifications.has_value()
          ? std::get_if<bool>(&*folders->changeNotifications)
          : nullptr;
  CHECK(announced != nullptr && *announced);
  CHECK(world.diagnosed() == 1);

  const cursiv::WorkspaceFolder lib{.uri = "file:///lib", .name = "lib"};
  lsp::DidChangeWorkspaceFoldersParams added;
  added.event.added.push_back(lib);
  world.server().didChangeWorkspaceFolders(added);
  CHECK(world.diagnosed() == 0 && world.diagnosed(kBad) == 1);
  CHECK(world.symbols("Lib").size() == 1);

  support::open(world.server(), kOpen, "workspace", "datatype Open\n");
  lsp::DidChangeWorkspaceFoldersParams removed;
  removed.event.removed.push_back(lib);
  removed.event.added.push_back({.uri = "file:///lib/in", .name = "in"});
  world.server().didChangeWorkspaceFolders(removed);
  CHECK(!world.shared.documents->hasDocument(kLib));
  CHECK(world.shared.documents->hasDocument(kOpen));
  CHECK(world.shared.documents->hasDocument(kKept));
  CHECK(world.symbols("Lib").empty());
  CHECK(world.diagnosed() == 1 && world.diagnosed(kBad) == 0);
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
  std::vector<std::pair<std::string_view, lsp::FileChangeType>> events;
  for (const std::string_view uri : evented) {
    world.disk->addFile(uri, "datatype Vendor\n");
    events.emplace_back(uri, lsp::FileChangeType::Changed);
  }
  world.disk->addFile(kUnderFolder, "datatype Vendor\n");
  events.emplace_back("file:///w/node_modules", lsp::FileChangeType::Created);
  world.disk->addFile(kKept, "datatype Kept\n");
  events.emplace_back(kKept, lsp::FileChangeType::Created);
  world.watched(events);

  for (const std::string_view uri : evented)
    CHECK(world.shared.documents->getDocument(uri) == nullptr);
  CHECK(world.shared.documents->getDocument(kUnderFolder) == nullptr);
  CHECK(world.shared.documents->getDocument(kKept) != nullptr);
  CHECK(world.symbols("Vendor").empty());

  const World hidden(true);
  lsp::InitializeParams folders;
  folders.workspaceFolders = std::vector<cursiv::WorkspaceFolder>{
      cursiv::WorkspaceFolder{.uri = "file:///.config/w", .name = "w"}};
  (void)hidden.handshake(folders);
  constexpr std::string_view kInside = "file:///.config/w/k.ws";
  hidden.disk->addFile(kInside, "datatype Kept\n");
  hidden.watched({{kInside, lsp::FileChangeType::Created}});
  CHECK(hidden.shared.documents->getDocument(kInside) != nullptr);
}

// A file outside the workspace folders closes like one inside: its saved
// content replaces the buffer, and the document stays indexed.
void a_closed_file_outside_the_folders_keeps_its_saved_content() {
  const World world(true);
  constexpr std::string_view kOutside = "file:///elsewhere/b.ws";
  world.disk->addFile(kUri, "datatype Main\n");
  world.disk->addFile(kOutside, "datatype Saved\n");
  (void)world.handshake(world.folderParams());
  CHECK(world.shared.documents->getDocument(kOutside) == nullptr);

  support::open(world.server(), kOutside, "workspace", "datatype Buffered\n");
  CHECK(world.symbols("Buffered").size() == 1);
  world.close(kOutside);

  const std::shared_ptr<cursiv::Document> closed =
      world.shared.documents->getDocument(kOutside);
  CHECK(closed != nullptr && !closed->isOpen);
  CHECK(closed != nullptr &&
        closed->textDocument().getText() == "datatype Saved\n");
  CHECK(world.symbols("Saved").size() == 1);
  CHECK(world.symbols("Buffered").empty());
  support::change(world.server(), kOutside, 7, "datatype Saved\n");
  CHECK(closed != nullptr && closed->textDocument().version() == 0);
}

// A tab opened under another language gives its file back to its own. A file no
// language claims keeps the one its client named.
void a_closed_tab_returns_to_the_language_of_its_file() {
  World world(true);
  const auto* const alternate = &support::add_language<cursiv::LspServices>(
      world.shared, {"alternate", {".alt"}, {}},
      ws::generated::Workspace::createParser(),
      ws::generated::Workspace::createAstReflection());
  world.disk->addFile(kUri, std::string(kRepaired));
  (void)world.handshake(world.folderParams());
  const std::shared_ptr<cursiv::Document> document =
      world.shared.documents->getDocument(kUri);
  support::open(world.server(), kUri, "alternate", kRepaired);
  CHECK(document != nullptr && document->language == alternate);
  world.close();
  CHECK(world.shared.documents->getDocument(kUri) == document);
  CHECK(document != nullptr && document->language == world.ws);
  CHECK(document != nullptr &&
        document->textDocument().languageId() == "workspace");
  CHECK(world.shared.workspaceLock->publishedState() ==
        cursiv::DocumentState::Validated);

  constexpr std::string_view kNotes = "file:///w/notes.txt";
  world.disk->addFile(kNotes, "datatype Saved\n");
  support::open(world.server(), kNotes, "workspace", "datatype Buffered\n");
  world.close(kNotes);
  CHECK(world.symbols("Saved").size() == 1);
}

// A tab closed with nothing left unsaved keeps the document as it is built.
void a_closed_tab_with_nothing_unsaved_keeps_its_build() {
  const World world(true);
  world.disk->addFile(kUri, "datatype Saved\n");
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
  CHECK(world.symbols("Saved").size() == 1);
}

// Files of which one cannot be read, and one cannot be told present or not.
struct FailingFiles final : cursiv::MemoryFileSystemProvider {
  std::string unreadable;
  std::string untold;
  [[nodiscard]] bool exists(std::string_view uri) const override {
    if (uri == untold) throw cursiv::FileSystemError("cannot tell");
    return MemoryFileSystemProvider::exists(uri);
  }
  [[nodiscard]] std::string readFile(std::string_view uri) const override {
    if (uri == unreadable) throw cursiv::FileSystemError("cannot read");
    return MemoryFileSystemProvider::readFile(uri);
  }
};

// A changed file that the file system cannot tell of keeps its document, and
// the other files of the notification are read again.
void a_watched_file_that_cannot_be_told_of_stops_no_other() {
  World world;
  constexpr std::string_view kOther = "file:///w/b.ws";
  auto disk = std::make_unique<FailingFiles>();
  FailingFiles* const files = disk.get();
  files->addFile(kUri, "datatype Kept\n");
  files->addFile(kOther, "datatype Old\n");
  world.shared.fileSystemProvider = std::move(disk);
  (void)world.handshake(world.folderParams());
  CHECK(world.symbols("Old").size() == 1);

  files->untold = kUri;
  files->addFile(kOther, "datatype New\n");
  world.watched({{kUri, lsp::FileChangeType::Changed},
                 {kOther, lsp::FileChangeType::Changed}});
  CHECK(world.symbols("Kept").size() == 1);
  CHECK(world.symbols("New").size() == 1);
}

// A tab closed over a file that cannot be read, or that the file system
// cannot tell of, keeps the document with its buffer: only a file known to
// be gone takes its document with it.
void a_closed_tab_whose_file_cannot_be_read_stays() {
  for (const bool untold : {false, true}) {
    World world;
    auto disk = std::make_unique<FailingFiles>();
    FailingFiles* const files = disk.get();
    files->addFile(kUri, "datatype Saved\n");
    world.shared.fileSystemProvider = std::move(disk);
    (void)world.handshake(world.folderParams());
    world.open("datatype Buffered\n");
    CHECK(world.symbols("Buffered").size() == 1);

    (untold ? files->untold : files->unreadable) = kUri;
    world.close();
    const std::shared_ptr<cursiv::Document> closed =
        world.shared.documents->getDocument(kUri);
    CHECK(closed != nullptr && !closed->isOpen);
    CHECK(closed != nullptr &&
          closed->textDocument().getText() == "datatype Buffered\n");
    CHECK(world.symbols("Buffered").size() == 1);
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
  support::open(world.server(), kUntitled, "workspace",
                "datatype Ghost\nentity B { y : Missing }\n");
  CHECK(world.diagnosed(kUntitled) == 1);
  world.open("entity A { x : Ghost }\n");
  const auto before = world.definition(kUri, {0, 16});
  CHECK(before.size() == 1 && before.front().uri == kUntitled);

  CHECK(!support::throws<cursiv::FileSystemError>(
      [&] { world.close(kUntitled); }));
  CHECK(world.shared.documents->getDocument(kUntitled) == nullptr);
  CHECK(world.symbols("Ghost").empty());
  CHECK(world.definition(kUri, {0, 16}).empty());
  CHECK(world.diagnosed(kUntitled) == 0);
  CHECK(world.diagnosed() > 0);
}

// It leaves alone: a buffer whose URI starts with its own stays open and still
// follows its edits.
void closing_a_buffer_keeps_those_under_its_uri() {
  World world;
  (void)world.handshake();
  support::open(world.server(), "untitled:a", "workspace", "datatype A\n");
  support::open(world.server(), "untitled:a/b", "workspace", "datatype B\n");
  world.close("untitled:a");
  CHECK(world.shared.documents->getDocument("untitled:a") == nullptr);
  support::change(world.server(), "untitled:a/b", 2, "datatype Edited\n");
  CHECK(world.symbols("Edited").size() == 1);
}

// Answers a keystroke on its one trigger character with an edit holding the
// typed character.
struct KeystrokeFormatter final : cursiv::Formatter {
  std::string trigger;
  explicit KeystrokeFormatter(std::string ch) : trigger(std::move(ch)) {}

  [[nodiscard]] std::vector<cursiv::TextEdit> formatDocument(
      const cursiv::Document&, const lsp::DocumentFormattingParams&,
      const cursiv::CancellationToken&) const override {
    return {};
  }
  [[nodiscard]] std::vector<cursiv::TextEdit> formatDocumentRange(
      const cursiv::Document&, const lsp::DocumentRangeFormattingParams&,
      const cursiv::CancellationToken&) const override {
    return {};
  }
  [[nodiscard]] std::vector<cursiv::TextEdit> formatDocumentOnType(
      const cursiv::Document&,
      const lsp::DocumentOnTypeFormattingParams& params,
      const cursiv::CancellationToken&) const override {
    return {cursiv::TextEdit{.range = {}, .newText = params.ch}};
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
            std::optional<std::vector<std::string>>{{";"}});

  constexpr std::string_view kSecond = "file:///w/b.second";
  world.open("entity A { }\n");
  support::open(world.server(), kSecond, "second", "entity B { }\n");
  const auto typed = [&](std::string_view uri, std::string ch) {
    auto params = on<lsp::DocumentOnTypeFormattingParams>(uri);
    params.ch = std::move(ch);
    return world.ask<lsp::DocumentOnTypeFormattingRequest>(params)
        .value()
        .size();
  };
  CHECK(typed(kUri, "}") == 1);
  CHECK(typed(kUri, ";") == 0);
  CHECK(typed(kSecond, ";") == 1);
  CHECK(typed(kSecond, "}") == 0);
}

// Opening a file with the text the scan already read installs nothing but
// still builds, so the client gets diagnostics after the open, clean or not.
void an_open_on_known_bytes_still_builds() {
  const World world(true);
  world.disk->addFile(kUri, std::string(kRepaired));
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
  CHECK(world.diagnosed() == 0 && world.published()->version == 1);

  // Same text, new version: nothing is rebuilt, and the clean result is
  // published with the client's latest version.
  before = world.client->published.size();
  world.change(2, kRepaired);
  CHECK(world.client->published.size() == before + 1);
  CHECK(world.diagnosed() == 0 && world.published()->version == 2);
}

// A first scan that asks for no check, cut by the open of a document.
void an_open_on_known_bytes_runs_the_checks_the_scan_left() {
  const World world(true);
  world.disk->addFile(kUri, std::string(kBroken));
  world.shared.workspaceManager->initialBuildOptions().validation = false;
  bool cut = false;
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.documentPhase = [&](const cursiv::Document&,
                            cursiv::DocumentState reached) {
        if (reached == cursiv::DocumentState::Linked &&
            !std::exchange(cut, true))
          world.shared.workspaceLock->cancelWrite();
      }});
  (void)world.handshake(world.folderParams());
  CHECK(cut);
  const std::shared_ptr<cursiv::Document> document =
      world.shared.documents->getDocument(kUri);
  CHECK(document != nullptr && document->diagnostics.empty());
  world.open(kBroken);
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
  CHECK(world.diagnosed() == 1);
}

// A build cut once a document is validated still publishes its diagnostics.
void a_cut_build_publishes_what_it_validated() {
  constexpr std::string_view kScanned = "file:///w/b.ws";
  const World world(true);
  world.disk->addFile(kScanned, std::string(kBroken));
  bool cut = false;
  const support::Listening listening(
      *world.shared.documentBuilder,
      {.documentPhase = [&](const cursiv::Document&,
                            cursiv::DocumentState reached) {
        if (reached == cursiv::DocumentState::Validated &&
            !std::exchange(cut, true))
          world.shared.workspaceLock->cancelWrite();
      }});
  (void)world.handshake(world.folderParams());
  CHECK(cut);
  CHECK(world.shared.workspaceLock->publishedState() <
        cursiv::DocumentState::Validated);
  CHECK(world.diagnosed(kScanned) == 1);
}

// A command runs with no lock held, so one that writes to the workspace
// returns instead of waiting on itself.
struct WritingCommands final : cursiv::AbstractExecuteCommandHandler {
  cursiv::SharedLspServices& shared;
  explicit WritingCommands(cursiv::SharedLspServices& s) : shared(s) {}

 protected:
  void registerCommands(
      const cursiv::ExecuteCommandAcceptor& acceptor) const override {
    acceptor("cursiv.write",
             [this](const cursiv::JsonValue::Array&,
                    const cursiv::CancellationToken&) -> cursiv::JsonValue {
               bool ran = false;
               shared.workspaceLock->write(
                   [&](const cursiv::CancellationToken&) { ran = true; });
               return ran;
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
  const auto answer = world.ask<lsp::ExecuteCommandRequest>(params);
  CHECK(answer && answer->isBoolean() && answer->boolean());
}

// The watcher is registered only with a client that said it accepts one.
void the_watcher_follows_the_clients_capability() {
  const World silent;
  (void)silent.handshake();
  CHECK(silent.client->registered.empty());

  const World world;
  lsp::InitializeParams params;
  params.capabilities.workspace.emplace()
      .didChangeWatchedFiles.emplace()
      .dynamicRegistration = true;
  (void)world.handshake(params);
  CHECK(world.client->registered.size() == 1);
  CHECK(!world.client->registered.empty() &&
        world.client->registered.front().registrations.front().method ==
            "workspace/didChangeWatchedFiles");
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_installed_defaults_leave_no_slot_missing();
  the_handshake_promises_only_what_is_installed();
  the_handshake_announces_the_colours_a_language_installs();
  the_colour_legends_merge_over_the_languages();
  the_completion_triggers_are_the_providers_own();
  the_completion_context_reaches_the_hooks();
  each_declaration_of_a_name_reaches_the_item_hook();
  completion_edits_follow_insert_replace_support();
  hover_and_completion_follow_their_own_format_preferences();
  virtual_content_waits_for_the_workspace_scan();
  a_closed_virtual_document_stays();
  the_file_operations_are_the_handlers_own();
  every_optional_provider_is_announced_and_routed();
  the_default_providers_answer_their_requests();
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
  a_save_a_text_and_a_renamed_file_do_not_wait_for_validation();
  a_code_lens_waits_for_every_document();
  a_host_chooses_the_state_a_request_waits_for();
  a_request_on_an_unknown_document_answers_empty();
  a_command_is_promised_and_answered_only_with_its_handler();
  a_scanned_document_publishes_without_a_tab();
  a_closed_document_is_published_for_its_diagnostics_alone();
  only_the_validation_setting_validates_again();
  a_setting_leaves_a_built_workspace();
  a_closed_tab_keeps_the_verdict_of_its_file();
  a_watched_file_joins_the_workspace();
  a_replaced_folder_keeps_only_live_files_and_open_buffers();
  the_workspace_follows_its_folders();
  a_watched_file_in_an_excluded_folder_stays_out();
  a_closed_file_outside_the_folders_keeps_its_saved_content();
  a_closed_tab_returns_to_the_language_of_its_file();
  a_closed_tab_with_nothing_unsaved_keeps_its_build();
  a_watched_file_that_cannot_be_told_of_stops_no_other();
  a_closed_tab_whose_file_cannot_be_read_stays();
  a_closed_untitled_buffer_leaves_the_workspace();
  closing_a_buffer_keeps_those_under_its_uri();
  the_on_type_triggers_are_a_union_over_the_languages();
  an_open_on_known_bytes_still_builds();
  an_open_on_known_bytes_runs_the_checks_the_scan_left();
  a_cut_build_publishes_what_it_validated();
  a_command_may_write_to_the_workspace();
  the_watcher_follows_the_clients_capability();
  the_save_notifications_reach_the_handler();
  a_notebook_syncs_its_cells_as_documents();
  a_failing_notebook_still_moves_its_cells();
  replacing_every_cell_is_linear_in_the_cells();
  a_refused_allocation_leaves_the_notebook_index_whole();
  a_refused_open_still_builds();
  diagnostics_do_not_wait_for_the_workspace();
  a_failed_build_is_shown_once_until_one_succeeds();
  removal_precedes_a_cancelled_build();
  a_relinked_document_is_not_cleared_before_its_verdict();
  a_local_edit_does_not_read_unrelated_announcements();
  return cursiv::test::report("DefaultLanguageServer_test");
}
