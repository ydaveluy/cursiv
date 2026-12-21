#include "cursiv/text/FiledEdits.hpp"

#include <lsp/types.h>

#include <algorithm>
#include <tuple>
#include <variant>
#include <vector>

#include "cursiv/utils/UriUtils.hpp"

namespace cursiv::detail {

const lsp::TextEdit* plain_edit(
    const decltype(lsp::TextDocumentEdit::edits)::value_type& edit) noexcept {
  if (const auto* const plain = std::get_if<lsp::TextEdit>(&edit)) return plain;
  return std::get_if<lsp::AnnotatedTextEdit>(&edit);
}

FiledEdits filed_edits(const lsp::WorkspaceEdit& edit,
                       const CancellationToken& token) {
  FiledEdits filed;
  if (edit.documentChanges) {
    for (const auto& change : *edit.documentChanges) {
      throwIfCancelled(token);
      const auto* const document = std::get_if<lsp::TextDocumentEdit>(&change);
      if (document == nullptr) {
        filed.skipped = true;
        continue;
      }
      const std::string uri =
          normalizeUri(document->textDocument.uri.toString());
      for (const auto& row : document->edits) {
        throwIfCancelled(token);
        if (const lsp::TextEdit* const plain = plain_edit(row))
          filed.rows.emplace_back(uri, plain);
        else
          filed.skipped = true;
      }
    }
  } else if (edit.changes) {
    for (const auto& [uri, edits] : *edit.changes) {
      const std::string name = normalizeUri(uri.toString());
      for (const lsp::TextEdit& row : edits) {
        throwIfCancelled(token);
        filed.rows.emplace_back(name, &row);
      }
    }
  }
  if (const auto key =
          [&](const FiledEdit& row) {
            throwIfCancelled(token);
            return std::tie(row.uri, row.edit->range.start.line,
                            row.edit->range.start.character);
          };
      !std::ranges::is_sorted(filed.rows, {}, key))
    std::ranges::stable_sort(filed.rows, {}, key);
  return filed;
}

}  // namespace cursiv::detail
