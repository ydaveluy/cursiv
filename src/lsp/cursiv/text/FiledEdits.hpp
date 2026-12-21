// The text edits of a workspace edit, read as a client reads them.
#pragma once

#include <lsp/types.h>

#include <string>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"

namespace cursiv::detail {

// The text edit of a row of `changes` or of a `TextDocumentEdit`: none for a
// snippet.
[[nodiscard]] inline const lsp::TextEdit* plain_edit(
    const lsp::TextEdit& edit) noexcept {
  return &edit;
}
[[nodiscard]] const lsp::TextEdit* plain_edit(
    const decltype(lsp::TextDocumentEdit::edits)::value_type& edit) noexcept;

// One text edit, with its document named as the workspace names it.
struct FiledEdit {
  std::string uri;
  const lsp::TextEdit* edit;
};

struct FiledEdits {
  // Sorted by document then start; edits at one start keep their order.
  std::vector<FiledEdit> rows;
  // A snippet or a file operation was left out.
  bool skipped = false;
};

// From `documentChanges` when the edit has them, otherwise from `changes`.
// The rows point into `edit`.
[[nodiscard]] FiledEdits filed_edits(const lsp::WorkspaceEdit& edit,
                                     const CancellationToken& token);

}  // namespace cursiv::detail
