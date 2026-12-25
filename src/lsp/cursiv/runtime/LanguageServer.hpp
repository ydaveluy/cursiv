#pragma once

#include <functional>
#include <string_view>
#include <utility>

#include "cursiv/protocol/Message.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/MessageHandlers.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {

// What the session tells the workspace: the handshake, and the notifications
// that change what is built. A request goes to the provider of its document's
// language, and the other notifications to the service they are for.
// Diagnostics leave through `LanguageClient`, one document's in the order of
// the workspace's writes.
class LanguageServer {
 public:
  virtual ~LanguageServer() noexcept = default;

  [[nodiscard]] virtual lsp::InitializeResult initialize(
      const lsp::InitializeParams&) = 0;

  // Called with the client's parameters at `initialize`: how a service receives
  // what the client supports. Nothing unsubscribes: a callback stays safe to
  // call once its subscriber is gone.
  virtual void onInitialize(
      std::function<void(const lsp::InitializeParams&)> callback) = 0;

  // A language's own handler of a message, registered before the session, in
  // place of the framework's if there is one. The session itself answers
  // `initialize`, `shutdown`, `exit` and `$/cancelRequest`. A request waits for
  // the notifications sent before it; its token is stopped when the client
  // cancels it.
  //
  // Notifications run one at a time, where the workspace is written: a handler
  // never waits for a build. To read what is built, it finishes the build with
  // `documentBuilder->update({}, {}, kNoCancel)` in a write of its own.
  //
  // A message of the protocol is given by its type, from
  // `cursiv/protocol/Messages.hpp`.
  template <lsp::ClientRequest M>
  void onRequest(std::function<typename M::Result(const typename M::Params&,
                                                  const CancellationToken&)>
                     handler) {
    _handlers.onRequest<M>(std::move(handler));
  }
  template <lsp::ClientNotification M>
  void onNotification(std::function<void(const typename M::Params&)> handler) {
    _handlers.onNotification<M>(detail::NotificationKind::Write,
                                std::move(handler));
  }
  // Any other is given by its name. The handler takes the value the client
  // sent, unwrapped from an array of one, or null.
  void onRequest(
      std::string_view method,
      std::function<JsonValue(const JsonValue&, const CancellationToken&)>
          handler);
  void onNotification(std::string_view method,
                      std::function<void(const JsonValue&)> handler);
  [[nodiscard]] const detail::MessageHandlers& messageHandlers()
      const noexcept {
    return _handlers;
  }

  // The client's acknowledgement, the first moment the server may speak: asks
  // for settings and file watching, then scans and builds the folders. A
  // request after it waits for the scan, not for the build.
  virtual void initialized() = 0;

  // The document notifications, with `didChangeWatchedFiles`, make their change
  // in one write. A request sent after one waits for that change and for its
  // own document's state, not for the whole build.
  virtual void didOpen(const lsp::DidOpenTextDocumentParams&) = 0;
  virtual void didChange(const lsp::DidChangeTextDocumentParams&) = 0;
  virtual void didClose(const lsp::DidCloseTextDocumentParams&) = 0;

  // A notebook's cells are text documents, opened, changed and closed as above,
  // all of a notification's cells in one write, after `notebookDocuments`
  // receives it. Announced only where `notebookDocuments` is installed.
  virtual void didOpenNotebookDocument(
      const lsp::DidOpenNotebookDocumentParams&) = 0;
  virtual void didChangeNotebookDocument(
      const lsp::DidChangeNotebookDocumentParams&) = 0;
  virtual void didCloseNotebookDocument(
      const lsp::DidCloseNotebookDocumentParams&) = 0;

  // Files changed outside the editor: re-read through the file system provider,
  // or dropped. A document notification.
  virtual void didChangeWatchedFiles(
      const lsp::DidChangeWatchedFilesParams&) = 0;

  // Folders joined or left the workspace. By default, the new ones are scanned
  // and the closed documents of the others go.
  virtual void didChangeWorkspaceFolders(
      const lsp::DidChangeWorkspaceFoldersParams&) = 0;

 private:
  detail::MessageHandlers _handlers;
};

}  // namespace cursiv
