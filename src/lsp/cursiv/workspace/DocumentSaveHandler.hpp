// What the editor does around a save: tells the server before, asks it for
// edits, and tells it after. A client sends only what `saveOptions()` names.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class DocumentSaveHandler {
 public:
  virtual ~DocumentSaveHandler() noexcept = default;

  // The messages the client is asked to send: `willSave`, `willSaveWaitUntil`
  // and `save`. The server fills the rest. Asked once, at the handshake.
  [[nodiscard]] virtual lsp::TextDocumentSyncOptions saveOptions() const = 0;

  // The two notifications run in arrival order, with no lock held: a handler
  // takes the lock itself, and never waits for a build, as
  // `LanguageServer::onNotification` says.
  virtual void willSaveDocument(const lsp::WillSaveTextDocumentParams&) {
    // nothing to do by default
  }
  virtual void didSaveDocument(const lsp::DidSaveTextDocumentParams&) {
    // nothing to do by default
  }

  // The edits the client applies, and waits for, before it saves an open
  // document. Called once that one is parsed: `RequestStates::willSave` can ask
  // for more.
  [[nodiscard]] virtual std::vector<TextEdit> willSaveDocumentWaitUntil(
      const Document&, const lsp::WillSaveTextDocumentParams&,
      const CancellationToken&) const {
    return {};
  }
};

}  // namespace cursiv
