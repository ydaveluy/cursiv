// The lifecycle, wired to the workspace: a notification that changes text is
// one write (mutate, build, publish). The server holds no text of its own.
#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv {

// The writer clears removed documents on update; a document's diagnostics leave
// from the thread that validated it.
class DefaultLanguageServer : public LanguageServer {
 public:
  explicit DefaultLanguageServer(SharedLspServices& shared) noexcept
      : _shared(shared) {}

  [[nodiscard]] lsp::InitializeResult initialize(
      const lsp::InitializeParams&) override;
  void onInitialize(
      std::function<void(const lsp::InitializeParams&)> callback) override;
  void initialized() override;

  void didOpen(const lsp::DidOpenTextDocumentParams&) override;
  void didChange(const lsp::DidChangeTextDocumentParams&) override;
  void didClose(const lsp::DidCloseTextDocumentParams&) override;
  void didOpenNotebookDocument(
      const lsp::DidOpenNotebookDocumentParams&) override;
  void didChangeNotebookDocument(
      const lsp::DidChangeNotebookDocumentParams&) override;
  void didCloseNotebookDocument(
      const lsp::DidCloseNotebookDocumentParams&) override;
  void didChangeWatchedFiles(const lsp::DidChangeWatchedFilesParams&) override;
  void didChangeWorkspaceFolders(
      const lsp::DidChangeWorkspaceFoldersParams&) override;

 private:
  void announceVersion(Document& document);

  // What a write's text half moved, by URI: true when it is gone from the
  // store, false when it is rebuilt. The last event on a URI wins.
  using TextChanges =
      std::unordered_map<std::string, bool, detail::TransparentStringHash,
                         std::equal_to<>>;
  // The text half of an open, a change and a close, made inside the write.
  void openText(const lsp::TextDocumentItem& item, TextChanges& changes);
  void changeText(const lsp::VersionedTextDocumentIdentifier& document,
                  std::span<const TextDocumentContentChangeEvent> edits,
                  TextChanges& changes);
  void closeText(std::string_view uri, TextChanges& changes) const;

  // `mutate` runs in a write and lists what moved; a build of them follows,
  // even when `mutate` fails.
  void writeAndBuild(cursiv::FunctionRef<void(TextChanges&)> mutate);
  // Every update a write builds. A failure other than a cancellation is shown
  // to the user once until a build validates again, then goes on.
  void buildUpdate(std::span<const std::string_view> changed,
                   std::span<const std::string_view> deleted,
                   const CancellationToken& token);
  void showError(std::string message) const;
  // The notebook receives a notification, then its cells move through
  // `writeAndBuild`.
  void deliverThenWrite(const NotebookDocuments* notebooks,
                        cursiv::FunctionRef<void()> deliver,
                        cursiv::FunctionRef<void(TextChanges&)> mutate);
  void onDeleted(std::span<const std::string_view> deleted);
  void onWorkspaceValidated();
  // Validates the documents of a language again when its `validation` setting
  // changed.
  void applyValidationSetting(std::string_view language);
  [[nodiscard]] bool isolatedBuild() const;
  // Publishes the document's diagnostics under its version, unless it is closed
  // and the client shows none for it.
  void announceDocument(const Document&);
  // Subscribes to the services installed when the session initializes.
  void hookServices();
  void scanFolders();
  // The dynamic registration for `workspace/didChangeWatchedFiles`, when
  // the client said it accepts one.
  void registerFileWatcher() const;

  SharedLspServices& _shared;
  // The documents the client shows diagnostics for, and whether they come from
  // a failed build. Guarded: the workers of a build publish.
  std::mutex _shownMutex;
  std::unordered_map<DocumentId, bool> _shown;
  // The `validation` setting each language was last validated with.
  std::map<std::string, std::optional<JsonValue>, std::less<>> _validation;
  std::vector<std::function<void(const lsp::InitializeParams&)>> _onInitialize;
  std::vector<Subscription> _subscriptions;
  // A failed build was shown; a build that validates clears it.
  std::atomic<bool> _buildFailureShown = false;
  // Set at `initialize`, used at `initialized`: nothing is scanned before the
  // client acknowledges the handshake.
  std::vector<WorkspaceFolder> _folders;
  bool _dynamicFileWatching = false;
};

}  // namespace cursiv
