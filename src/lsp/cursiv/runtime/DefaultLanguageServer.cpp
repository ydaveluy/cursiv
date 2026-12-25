#include "cursiv/runtime/DefaultLanguageServer.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/actions/CodeLensProvider.hpp"
#include "cursiv/actions/LspDiagnostic.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/content/TextDocumentContentProvider.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/ClientSupport.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/semantic/SignatureHelpProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/symbols/WorkspaceSymbolProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentSaveHandler.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileOperationHandler.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/NotebookDocuments.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"

namespace cursiv {

namespace {

// Whether a request arm is announced: `true`, or its options.
template <class Options>
[[nodiscard]] bool announced(
    const std::optional<std::variant<bool, Options>>& arm) {
  if (!arm.has_value()) return false;
  if (const auto* const flag = std::get_if<bool>(&*arm)) return *flag;
  return true;
}

[[nodiscard]] bool announces_delta(
    const std::optional<std::variant<bool, lsp::SemanticTokensFullDelta>>&
        full) {
  if (!full.has_value()) return false;
  const auto* const options = std::get_if<lsp::SemanticTokensFullDelta>(&*full);
  return options != nullptr && options->delta.value_or(false);
}

// `names` laid over `into` index by index. The session has one legend, so two
// languages may not give one index two names.
void merge_legend(std::vector<std::string>& into,
                  const std::vector<std::string>& names,
                  std::string_view what) {
  for (std::size_t at = 0; at < names.size(); ++at) {
    if (at == into.size())
      into.push_back(names[at]);
    else if (into[at] != names[at])
      throw std::invalid_argument("cursiv: two languages name semantic token " +
                                  std::string(what) + " " + std::to_string(at) +
                                  " '" + into[at] + "' and '" + names[at] +
                                  "'");
  }
}

// The session's semantic tokens: one legend over every language's, and each
// request announced only where every language answers it.
void merge_semantic_tokens_options(
    std::optional<lsp::SemanticTokensOptions>& into,
    const lsp::SemanticTokensOptions& options) {
  if (!into.has_value()) {
    into = options;
    return;
  }
  merge_legend(into->legend.tokenTypes, options.legend.tokenTypes, "type");
  merge_legend(into->legend.tokenModifiers, options.legend.tokenModifiers,
               "modifier");
  if (announced(into->full) && announced(options.full)) {
    lsp::SemanticTokensFullDelta full;
    full.delta = announces_delta(into->full) && announces_delta(options.full);
    into->full = std::move(full);
  } else {
    into->full.reset();
  }
  if (!announced(into->range) || !announced(options.range)) into->range.reset();
}

// Adds what an optional list lacks; nothing to add creates no list.
void add_missing(std::optional<std::vector<std::string>>& into,
                 const std::optional<std::vector<std::string>>& added) {
  if (!added.has_value()) return;
  for (const std::string& one : *added) {
    if (!into.has_value()) into.emplace();
    if (std::ranges::find(*into, one) == into->end()) into->push_back(one);
  }
}

}  // namespace

// At `initialize`, not construction: a host may replace the services until the
// session starts.
void DefaultLanguageServer::hookServices() {
  _subscriptions.clear();
  if (DocumentBuilder* const builder = _shared.documentBuilder.get()) {
    const auto announce = [this](const Document& document) {
      if (!isolatedBuild()) announceDocument(document);
    };
    _subscriptions = {
        builder->onUpdate([this](std::span<const std::string_view>,
                                 std::span<const std::string_view> deleted) {
          onDeleted(deleted);
        }),
        builder->onBuildPhase(
            DocumentState::Validated,
            [this](std::span<Document* const>, const CancellationToken&) {
              if (!isolatedBuild()) onWorkspaceValidated();
            }),
        // Announces each validated document on the worker that validated it:
        // its diagnostics leave before the others are ready, even if the build
        // is cut.
        builder->onDocumentPhase(
            DocumentState::Validated,
            [announce](const Document& document, const CancellationToken&) {
              announce(document);
            }),
        builder->onDocumentBuildFailed(announce)};
  }
  if (ConfigurationProvider* const configuration =
          _shared.configurationProvider.get())
    _subscriptions.push_back(configuration->onConfigurationSectionUpdate(
        [this](std::string_view section, const JsonValue&) {
          applyValidationSetting(section);
        }));
}

// Capabilities come from the installed languages' services: a missing
// provider reads as unsupported.
lsp::InitializeResult DefaultLanguageServer::initialize(
    const lsp::InitializeParams& params) {
  hookServices();
  _folders.clear();
  if (params.workspaceFolders) {
    if (const auto& folders = *params.workspaceFolders) _folders = *folders;
  } else if (params.rootUri) {
    _folders.emplace_back(*params.rootUri, uriFileName(*params.rootUri));
  } else if (params.rootPath && *params.rootPath &&
             !(*params.rootPath)->empty()) {
    const std::string uri = pathToFileUri(**params.rootPath);
    _folders.emplace_back(uri, uriFileName(uri));
  }
  // Whether the client accepts the file watcher registered at `initialized`.
  _dynamicFileWatching =
      params.capabilities.workspace.has_value() &&
      params.capabilities.workspace->didChangeWatchedFiles.has_value() &&
      params.capabilities.workspace->didChangeWatchedFiles->dynamicRegistration
          .value_or(false);
  if (ConfigurationProvider* configuration =
          _shared.configurationProvider.get())
    configuration->initialize(params);
  for (const auto& callback : _onInitialize) callback(params);

  lsp::InitializeResult result;
  // The options form, not the bare enum, whose numeric form omits `openClose`.
  // `Incremental` changes are what `TextDocument::update` applies.
  lsp::TextDocumentSyncOptions sync;
  if (const DocumentSaveHandler* saves = _shared.documentSaveHandler.get())
    sync = saves->saveOptions();
  sync.openClose = true;
  sync.change = lsp::TextDocumentSyncKind::Incremental;
  result.capabilities.textDocumentSync = sync;
  if (const NotebookDocuments* notebooks = _shared.notebookDocuments.get())
    result.capabilities.notebookDocumentSync =
        notebooks->notebookDocumentSyncOptions();
  result.serverInfo.emplace().name = "cursiv";
  // `CodeActionOptions` is only for a client that reads code action literals.
  const bool codeActionLiterals =
      detail::client_support(params).codeActionLiterals;
  // Announced once for every language: the trigger characters are their union,
  // and a resolve step is announced when one provider has it.
  std::optional<lsp::SemanticTokensOptions> semanticTokens;
  for (const CoreServices* language : _shared.serviceRegistry->all()) {
    const auto* services = dynamic_cast<const LspServices*>(language);
    if (services == nullptr) continue;
    if (services->documentSymbolProvider != nullptr)
      result.capabilities.documentSymbolProvider = true;
    if (services->definitionProvider != nullptr)
      result.capabilities.definitionProvider = true;
    if (services->declarationProvider != nullptr)
      result.capabilities.declarationProvider = true;
    if (services->typeDefinitionProvider != nullptr)
      result.capabilities.typeDefinitionProvider = true;
    if (services->implementationProvider != nullptr)
      result.capabilities.implementationProvider = true;
    if (services->callHierarchyProvider != nullptr)
      result.capabilities.callHierarchyProvider = lsp::CallHierarchyOptions{};
    if (services->typeHierarchyProvider != nullptr)
      result.capabilities.typeHierarchyProvider = lsp::TypeHierarchyOptions{};
    if (const SignatureHelpProvider* signatures =
            services->signatureHelpProvider.get()) {
      auto& all = result.capabilities.signatureHelpProvider;
      if (!all.has_value()) all.emplace();
      const lsp::SignatureHelpOptions options =
          signatures->signatureHelpOptions();
      add_missing(all->triggerCharacters, options.triggerCharacters);
      add_missing(all->retriggerCharacters, options.retriggerCharacters);
    }
    // `resolveProvider` stays false: neither has a resolve step.
    if (services->inlayHintProvider != nullptr) {
      lsp::InlayHintOptions options;
      options.resolveProvider = false;
      result.capabilities.inlayHintProvider = options;
    }
    if (services->documentLinkProvider != nullptr) {
      lsp::DocumentLinkOptions options;
      options.resolveProvider = false;
      result.capabilities.documentLinkProvider = options;
    }
    if (services->documentColorProvider != nullptr)
      result.capabilities.colorProvider = true;
    if (services->linkedEditingRangeProvider != nullptr)
      result.capabilities.linkedEditingRangeProvider = true;
    if (const CodeLensProvider* lenses = services->codeLensProvider.get()) {
      auto& all = result.capabilities.codeLensProvider;
      if (!all.has_value()) all.emplace().resolveProvider = false;
      if (lenses->resolvesCodeLenses()) all->resolveProvider = true;
    }
    if (services->referencesProvider != nullptr)
      result.capabilities.referencesProvider = true;
    if (services->documentHighlightProvider != nullptr)
      result.capabilities.documentHighlightProvider = true;
    // The options arm, not a bare `true`: `prepareProvider` is the only
    // way to say this server also answers `prepareRename`, and without
    // it the client guesses the word boundaries itself.
    if (services->renameProvider != nullptr) {
      lsp::RenameOptions rename;
      rename.prepareProvider = true;
      result.capabilities.renameProvider = rename;
    }
    // The legend travels with the capability: a token's fourth integer
    // indexes `legend.tokenTypes`, unreadable without it.
    if (const SemanticTokenProvider* colours =
            services->semanticTokenProvider.get())
      merge_semantic_tokens_options(semanticTokens,
                                    colours->semanticTokensOptions());
    if (services->foldingRangeProvider != nullptr)
      result.capabilities.foldingRangeProvider = true;
    if (services->selectionRangeProvider != nullptr)
      result.capabilities.selectionRangeProvider = true;
    if (services->hoverProvider != nullptr)
      result.capabilities.hoverProvider = true;
    // `resolveProvider` stays unset: completion has no resolve step.
    if (const CompletionProvider* completion =
            services->completionProvider.get()) {
      auto& all = result.capabilities.completionProvider;
      if (!all.has_value()) all.emplace();
      const lsp::CompletionOptions options = completion->completionOptions();
      add_missing(all->triggerCharacters, options.triggerCharacters);
      add_missing(all->allCommitCharacters, options.allCommitCharacters);
    }
    if (const CodeActionProvider* actions =
            services->codeActionProvider.get()) {
      auto& all = result.capabilities.codeActionProvider;
      if (codeActionLiterals && actions->resolvesCodeActions()) {
        lsp::CodeActionOptions options;
        options.resolveProvider = true;
        all = options;
      } else if (!all.has_value()) {
        all = true;
      }
    }

    // Document and range formatting travel together -- one formatter
    // answers both. On-type is separate and opt-in: the protocol has a field
    // of its own for the first trigger character.
    if (const Formatter* formatter = services->formatter.get()) {
      result.capabilities.documentFormattingProvider = true;
      result.capabilities.documentRangeFormattingProvider = true;
      if (std::optional<lsp::DocumentOnTypeFormattingOptions> onType =
              formatter->formatOnTypeOptions()) {
        auto& all = result.capabilities.documentOnTypeFormattingProvider;
        if (!all.has_value())
          all.emplace().firstTriggerCharacter = onType->firstTriggerCharacter;
        auto triggers = std::move(onType->moreTriggerCharacter)
                            .value_or(std::vector<std::string>{});
        triggers.insert(triggers.begin(),
                        std::move(onType->firstTriggerCharacter));
        std::erase(triggers, all->firstTriggerCharacter);
        add_missing(all->moreTriggerCharacter, triggers);
      }
    }
  }
  if (semanticTokens.has_value())
    result.capabilities.semanticTokensProvider = std::move(*semanticTokens);
  // Workspace-wide, and asked of the container rather than of a language: one
  // query crosses every language of the session.
  if (const WorkspaceSymbolProvider* symbols =
          _shared.workspaceSymbolProvider.get()) {
    lsp::WorkspaceSymbolOptions options;
    options.resolveProvider = symbols->resolvesSymbols();
    result.capabilities.workspaceSymbolProvider = options;
  }
  // The names are asked once, here: a command the handshake never
  // announced is one no client will ever send.
  if (const ExecuteCommandHandler* commands =
          _shared.executeCommandHandler.get()) {
    lsp::ExecuteCommandOptions options;
    for (std::string& name : commands->commands())
      options.commands.push_back(std::move(name));
    result.capabilities.executeCommandProvider = std::move(options);
  }
  lsp::WorkspaceOptions& workspace = result.capabilities.workspace.emplace();
  if (const TextDocumentContentProvider* content =
          _shared.textDocumentContentProvider.get()) {
    lsp::TextDocumentContentOptions options;
    const std::span<const std::string> schemes = content->schemes();
    options.schemes.assign(schemes.begin(), schemes.end());
    workspace.textDocumentContent = std::move(options);
  }
  // Saying folders are supported is what makes them arrive: untold, a
  // client keeps `workspaceFolders` out of the handshake.
  auto& folders = workspace.workspaceFolders.emplace();
  folders.supported = true;
  folders.changeNotifications = true;
  // The handler's own options, verbatim: they name the globs a client
  // filters its explorer events against, and the session registers on
  // the same answer. No handler means nothing is said.
  if (const FileOperationHandler* files = _shared.fileOperationHandler.get())
    workspace.fileOperations = files->fileOperationOptions();
  return result;
}

void DefaultLanguageServer::onInitialize(
    std::function<void(const lsp::InitializeParams&)> callback) {
  _onInitialize.push_back(std::move(callback));
}

// Configuration first, then the scan; neither is waited for: the settings
// answer runs on this same queue.
void DefaultLanguageServer::initialized() {
  if (ConfigurationProvider* configuration =
          _shared.configurationProvider.get())
    configuration->initialized();
  registerFileWatcher();
  scanFolders();
}

// One write: an edit queued meanwhile cuts the build, never the scan. A failure
// is reported: a notification's exception would leave an empty workspace
// looking healthy.
void DefaultLanguageServer::scanFolders() {
  try {
    _shared.workspaceLock->write([&](const CancellationToken& token) {
      _shared.workspaceManager->initializeWorkspace(_folders, token);
    });
  } catch (const std::exception& failure) {
    showError(std::string("cursiv: workspace scan failed: ") + failure.what());
  }
}

void DefaultLanguageServer::showError(std::string message) const {
  if (LanguageClient* client = _shared.languageClient) {
    lsp::ShowMessageParams params;
    params.type = lsp::MessageType::Error;
    params.message = std::move(message);
    client->sendNotification<lsp::ShowMessageNotification>(params);
  }
}

// A glob for every file, not the languages' extensions: a watcher narrowed to
// one suffix would miss directory events -- a rename, a tree deleted -- which
// move the most documents. Filtering happens when events arrive.
void DefaultLanguageServer::registerFileWatcher() const {
  LanguageClient* client = _shared.languageClient;
  if (client == nullptr || !_dynamicFileWatching) return;
  JsonValue::Array watchers;
  watchers.emplace_back(JsonValue::Object{{"globPattern", "**/*"}});
  client->sendRequest<lsp::RegistrationRequest>(
      {.registrations = {{.id = "cursiv.workspace.didChangeWatchedFiles",
                          .method = std::string(
                              lsp::DidChangeWatchedFilesNotification::kMethod),
                          .registerOptions = JsonValue::Object{
                              {"watchers", std::move(watchers)}}}}});
}

void DefaultLanguageServer::didOpen(
    const lsp::DidOpenTextDocumentParams& params) {
  writeAndBuild(
      [&](TextChanges& changes) { openText(params.textDocument, changes); });
}

void DefaultLanguageServer::didChange(
    const lsp::DidChangeTextDocumentParams& params) {
  writeAndBuild([&](TextChanges& changes) {
    changeText(params.textDocument, params.contentChanges, changes);
  });
}

void DefaultLanguageServer::didClose(
    const lsp::DidCloseTextDocumentParams& params) {
  writeAndBuild([&](TextChanges& changes) {
    closeText(params.textDocument.uri, changes);
  });
}

// A validated document whose text is the same is not installed again. The build
// still runs, and carries what a cut build left behind.
void DefaultLanguageServer::openText(const lsp::TextDocumentItem& item,
                                     TextChanges& changes) {
  std::string uri = item.uri;
  Documents& documents = *_shared.documents;
  auto document = documents.getDocument(uri);
  if (document && document->state.load() == DocumentState::Validated &&
      document->textDocument().getText() == item.text &&
      document->language == _shared.serviceRegistry->findServices(
                                document->uri, item.languageId)) {
    document->isOpen = true;
    _shared.documentFactory->updateTextDocument(*document, {}, item.version);
    announceVersion(*document);
    return;
  }
  changes.insert_or_assign(uri, false);
  auto text = TextDocument::create(std::move(uri), item.languageId,
                                   item.version, item.text);
  if (document) {
    _shared.documentFactory->attachTextDocument(*document, std::move(text));
  } else {
    document = _shared.documentFactory->create(std::move(text));
    documents.addDocument(document);
  }
  document->isOpen = true;
}

// The text is edited in place on the same document object, its tree dropped
// first, so index rows are refreshed by the build. A stale version moves
// nothing; no change, or a lone one rewriting its range alike, only versions.
void DefaultLanguageServer::changeText(
    const lsp::VersionedTextDocumentIdentifier& identifier,
    std::span<const TextDocumentContentChangeEvent> edits,
    TextChanges& changes) {
  std::string uri = identifier.uri;
  const std::int32_t version = identifier.version;
  const std::shared_ptr<Document> document =
      _shared.documents->getDocument(uri);
  if (!document || !document->isOpen ||
      version <= document->textDocument().version())
    return;
  // A range outside the text is clamped, not rejected -- the core's
  // `offsetAt` is total.
  if (!_shared.documentFactory->updateTextDocument(*document, edits, version)) {
    announceVersion(*document);
    return;
  }
  changes.insert_or_assign(std::move(uri), false);
}

// The same bytes keep their diagnostics under the client's new version.
void DefaultLanguageServer::announceVersion(Document& document) {
  if (document.buildFailed || document.state.load() == DocumentState::Validated)
    announceDocument(document);
}

// A closed tab returns its document to the file system: removed where no file
// stands behind it, rebuilt where the saved text or the file's language
// differs, left alone where the provider serves it or the file cannot be read.
void DefaultLanguageServer::closeText(std::string_view uri,
                                      TextChanges& changes) const {
  const std::shared_ptr<Document> closing = _shared.documents->getDocument(uri);
  if (closing == nullptr) return;
  closing->isOpen = false;
  if (const auto* language =
          dynamic_cast<const LspServices*>(closing->language);
      language && language->semanticTokenProvider)
    language->semanticTokenProvider->didClose(*closing);
  if (detail::isServed(_shared.textDocumentContentProvider.get(), closing->uri))
    return;
  const FileSystemProvider& files = *_shared.fileSystemProvider;
  const CoreServices* const own =
      _shared.serviceRegistry->findServices(closing->uri);
  try {
    if (!files.exists(closing->uri))
      changes.insert_or_assign(std::string(uri), true);
    else if (std::string text = files.readFile(closing->uri);
             own != nullptr && own != closing->language) {
      _shared.documentFactory->attachTextDocument(
          *closing,
          TextDocument::create(closing->uri, own->languageMetaData.languageId,
                               0, std::move(text)));
      changes.insert_or_assign(std::string(uri), false);
    } else if (text != closing->textDocument().getText())
      changes.insert_or_assign(std::string(uri), false);
  } catch (const FileSystemError&) {  // NOLINT(bugprone-empty-catch)
  }
}

// The notebook receives first, so a build of its cells sees it as the client
// has it; then the cells move in one write. The write runs even when nothing
// moves: its build carries what the build it cut left behind.
void DefaultLanguageServer::didOpenNotebookDocument(
    const lsp::DidOpenNotebookDocumentParams& params) {
  NotebookDocuments* notebooks = _shared.notebookDocuments.get();
  deliverThenWrite(
      notebooks, [&] { notebooks->didOpen(params); },
      [&](TextChanges& changes) {
        for (const lsp::TextDocumentItem& cell : params.cellTextDocuments)
          openText(cell, changes);
      });
}

void DefaultLanguageServer::didChangeNotebookDocument(
    const lsp::DidChangeNotebookDocumentParams& params) {
  NotebookDocuments* notebooks = _shared.notebookDocuments.get();
  const std::optional<lsp::NotebookDocumentCellChanges>& cells =
      params.change.cells;
  bool accepted = true;
  deliverThenWrite(
      notebooks, [&] { accepted = notebooks->didChange(params); },
      [&](TextChanges& changes) {
        if (!accepted || !cells.has_value()) return;
        if (cells->structure.has_value()) {
          if (cells->structure->didOpen.has_value())
            for (const lsp::TextDocumentItem& cell : *cells->structure->didOpen)
              openText(cell, changes);
          if (cells->structure->didClose.has_value())
            for (const lsp::TextDocumentIdentifier& cell :
                 *cells->structure->didClose)
              closeText(cell.uri, changes);
        }
        if (cells->textContent.has_value())
          for (const lsp::NotebookDocumentCellContentChanges& cell :
               *cells->textContent)
            changeText(cell.document, cell.changes, changes);
      });
}

void DefaultLanguageServer::didCloseNotebookDocument(
    const lsp::DidCloseNotebookDocumentParams& params) {
  NotebookDocuments* notebooks = _shared.notebookDocuments.get();
  deliverThenWrite(
      notebooks, [&] { notebooks->didClose(params); },
      [&](TextChanges& changes) {
        for (const lsp::TextDocumentIdentifier& cell : params.cellTextDocuments)
          closeText(cell.uri, changes);
      });
}

// Without a notebook service no cell moves. A notebook that fails to receive
// the notification still lets its cells move and build, then its failure goes
// on.
void DefaultLanguageServer::deliverThenWrite(
    const NotebookDocuments* notebooks, cursiv::FunctionRef<void()> deliver,
    cursiv::FunctionRef<void(TextChanges&)> mutate) {
  std::exception_ptr failure;
  if (notebooks != nullptr) detail::keep_first_failure(failure, deliver);
  writeAndBuild([&](TextChanges& changes) {
    if (notebooks != nullptr) mutate(changes);
  });
  if (failure) std::rethrow_exception(failure);
}

// Reconcile both sides of a folder replacement in one write. The builder
// discovers new files and the store knows which ones may have disappeared.
void DefaultLanguageServer::didChangeWatchedFiles(
    const lsp::DidChangeWatchedFilesParams& params) {
  const FileSystemProvider& files = *_shared.fileSystemProvider;
  const Documents& documents = *_shared.documents;
  writeAndBuild([&](TextChanges& changes) {
    const auto refresh = [&](const Document& d) {
      if (d.isOpen || changes.contains(d.uri)) return;
      // A file that cannot be told present or gone keeps its document.
      try {
        changes.try_emplace(d.uri, !files.exists(d.uri));
      } catch (const FileSystemError&) {  // NOLINT(bugprone-empty-catch)
      }
    };
    for (const lsp::FileEvent& event : params.changes) {
      const std::string& uri = event.uri;
      if (uri.empty()) continue;
      if (const auto held = documents.getDocument(uri)) {
        refresh(*held);
      } else if (event.type == lsp::FileChangeType::Deleted) {
        for (const auto& child : documents.getDocuments(uri)) refresh(*child);
      } else {
        changes.try_emplace(uri, false);
      }
    }
  });
}

void DefaultLanguageServer::didChangeWorkspaceFolders(
    const lsp::DidChangeWorkspaceFoldersParams& params) {
  for (const WorkspaceFolder& gone : params.event.removed)
    std::erase_if(_folders, [&](const WorkspaceFolder& folder) {
      return equalsUri(folder.uri, gone.uri);
    });
  _folders.insert(_folders.end(), params.event.added.begin(),
                  params.event.added.end());
  scanFolders();
}

void DefaultLanguageServer::applyValidationSetting(std::string_view language) {
  std::optional<JsonValue> validation =
      _shared.configurationProvider->getConfiguration(language, "validation");
  std::optional<JsonValue>& applied = _validation[std::string(language)];
  if (applied == validation) return;
  _shared.workspaceLock->write([&](const CancellationToken& token) {
    for (const std::shared_ptr<Document>& document : _shared.documents->all())
      if (document->language->languageMetaData.languageId == language)
        _shared.documentBuilder->resetToState(
            *document,
            std::min(document->state.load(), DocumentState::IndexedReferences));
    // No result of the former setting is left, even if the build is cut.
    applied = std::move(validation);
    buildUpdate({}, {}, token);
  });
}

// Mutate, then build, in one write the next update supersedes past its
// changes. The build runs even when the mutation fails, as it carries what the
// build it cut left behind; the failure then goes on.
void DefaultLanguageServer::writeAndBuild(
    cursiv::FunctionRef<void(TextChanges&)> mutate) {
  _shared.workspaceLock->write([&](const CancellationToken& token) {
    TextChanges changes;
    std::exception_ptr failure;
    detail::keep_first_failure(failure, [&] { mutate(changes); });
    std::vector<std::string_view> changed;
    std::vector<std::string_view> deleted;
    for (const auto& [uri, gone] : changes)
      (gone ? deleted : changed).push_back(uri);
    buildUpdate(changed, deleted, token);
    if (failure) std::rethrow_exception(failure);
  });
}

void DefaultLanguageServer::buildUpdate(
    std::span<const std::string_view> changed,
    std::span<const std::string_view> deleted, const CancellationToken& token) {
  try {
    _shared.documentBuilder->update(changed, deleted, token);
  } catch (const OperationCancelled&) {
    throw;
  } catch (const std::exception& failure) {
    if (!_buildFailureShown.exchange(true)) {
      // Named by its one document, else as the workspace. Showing it never
      // takes the failure's place.
      try {
        const std::string name =
            changed.size() + deleted.size() != 1 ? "the workspace"
            : changed.empty()                    ? uriFileName(deleted.front())
                                                 : uriFileName(changed.front());
        const char* const why = dynamic_cast<const std::bad_alloc*>(&failure)
                                    ? "out of memory"
                                    : failure.what();
        showError("cursiv: building " + name + " failed: " + why);
      } catch (...) {  // NOLINT(bugprone-empty-catch)
      }
    }
    throw;
  }
}

// Before any phase it publishes, a build leaves the workspace at `Changed`; an
// isolated one stays there. The client hears nothing of that one: its write
// builds again.
bool DefaultLanguageServer::isolatedBuild() const {
  return _shared.workspaceLock->publishedState() == DocumentState::Changed;
}

void DefaultLanguageServer::onWorkspaceValidated() {
  _buildFailureShown = false;
  // With validation disabled, a repaired document reaches no `Validated` phase
  // that would clear its failure.
  std::vector<std::shared_ptr<Document>> repaired;
  {
    const std::scoped_lock lock(_shownMutex);
    for (const auto& [id, failed] : _shown) {
      if (!failed) continue;
      if (auto document = _shared.documents->getDocument(id);
          document && !document->buildFailed &&
          document->state.load() >= DocumentState::IndexedReferences)
        repaired.push_back(std::move(document));
    }
  }
  for (const auto& document : repaired) announceDocument(*document);
}

void DefaultLanguageServer::onDeleted(
    std::span<const std::string_view> deleted) {
  for (const auto uri : deleted) {
    const DocumentId id = _shared.documents->getDocumentId(uri);
    if (_shared.documents->getDocument(id)) continue;
    {
      const std::scoped_lock lock(_shownMutex);
      if (_shown.erase(id) == 0) continue;
    }
    // No version: the document is gone.
    lsp::PublishDiagnosticsParams params;
    params.uri = _shared.documents->getDocumentUri(id);
    if (LanguageClient* client = _shared.languageClient)
      client->sendNotification<lsp::PublishDiagnosticsNotification>(params);
  }
}

// An open document is always published. A closed one is when it has
// diagnostics, or when the client still shows some.
void DefaultLanguageServer::announceDocument(const Document& document) {
  LanguageClient* client = _shared.languageClient;
  if (client == nullptr) return;
  {
    const std::scoped_lock lock(_shownMutex);
    if (!document.diagnostics.empty())
      _shown.insert_or_assign(document.id, document.buildFailed.load());
    else if (_shown.erase(document.id) == 0 && !document.isOpen)
      return;
  }

  lsp::PublishDiagnosticsParams params;
  params.uri = document.uri;
  params.version = document.textDocument().version();
  params.diagnostics.reserve(document.diagnostics.size());
  for (const Diagnostic& diagnostic : document.diagnostics)
    params.diagnostics.push_back(
        toLsp(diagnostic, document, *_shared.documents));
  client->sendNotification<lsp::PublishDiagnosticsNotification>(params);
}

}  // namespace cursiv
