// The text edits of a workspace edit, read as a client reads them.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace cursiv::detail {

// The text edit of a row of a `TextDocumentEdit`: none for a snippet.
[[nodiscard]] std::optional<TextEdit> plain_edit(
    const decltype(lsp::TextDocumentEdit::edits)::value_type& edit);

// One text edit, with its document named as the workspace names it.
struct FiledEdit {
  std::string uri;
  TextEdit edit;
};

struct FiledEdits {
  // Sorted by document then start; edits at one start keep their order.
  std::vector<FiledEdit> rows;
  // A snippet or a file operation was left out.
  bool skipped = false;
};

// From `documentChanges` when the edit has them, otherwise from `changes`.
[[nodiscard]] FiledEdits filed_edits(const lsp::WorkspaceEdit& edit,
                                     const CancellationToken& token);

}  // namespace cursiv::detail
