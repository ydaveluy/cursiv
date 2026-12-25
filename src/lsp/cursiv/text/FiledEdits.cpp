#include "cursiv/text/FiledEdits.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/UriUtils.hpp"

namespace cursiv::detail {

std::optional<TextEdit> plain_edit(
    const decltype(lsp::TextDocumentEdit::edits)::value_type& edit) {
  if (const auto* const plain = std::get_if<TextEdit>(&edit)) return *plain;
  if (const auto* const annotated = std::get_if<lsp::AnnotatedTextEdit>(&edit))
    return TextEdit{annotated->range, annotated->newText};
  return std::nullopt;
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
      const std::string uri = normalizeUri(document->textDocument.uri);
      for (const auto& row : document->edits) {
        throwIfCancelled(token);
        if (auto plain = plain_edit(row))
          filed.rows.emplace_back(uri, *std::move(plain));
        else
          filed.skipped = true;
      }
    }
  } else if (edit.changes) {
    for (const auto& [uri, edits] : *edit.changes) {
      const std::string name = normalizeUri(uri);
      for (const TextEdit& row : edits) {
        throwIfCancelled(token);
        filed.rows.emplace_back(name, row);
      }
    }
  }
  if (const auto key =
          [&](const FiledEdit& row) {
            throwIfCancelled(token);
            return std::tie(row.uri, row.edit.range.start.line,
                            row.edit.range.start.character);
          };
      !std::ranges::is_sorted(filed.rows, {}, key))
    std::ranges::stable_sort(filed.rows, {}, key);
  return filed;
}

}  // namespace cursiv::detail
