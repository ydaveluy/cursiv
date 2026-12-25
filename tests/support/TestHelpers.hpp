// What the tests of the public test helpers share.
#pragma once

#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/ExpectationError.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "support/Throws.hpp"

namespace lsp = cursiv::lsp;

namespace support {

// A check runs to the end, or it throws: both are answers, and the test says
// which it wanted.
[[nodiscard]] inline bool passes(cursiv::FunctionRef<void()> check) {
  return !throws<cursiv::test::ExpectationError>(check);
}

//  0         1
//  0123456789012345
inline constexpr std::string_view kModel =
    "datatype String\n"  // 0..15
    "entity Person {\n"  // 16..31
    "  name: String\n"   // 32..46
    "}\n";               // 47..48

// A missing colon, and the text its repair leaves.
inline constexpr std::string_view kBroken =
    "datatype String\nentity A { x  String }\n";

inline constexpr std::string_view kFixed =
    "datatype String\nentity A { x:  String }\n";

// `edit` as a client that reads versioned edits receives it.
inline void as_document_changes(lsp::WorkspaceEdit& edit) {
  if (!edit.changes.has_value()) return;
  std::vector<std::variant<lsp::TextDocumentEdit, lsp::CreateFile,
                           lsp::RenameFile, lsp::DeleteFile>>
      moved;
  for (auto& [uri, rows] : *edit.changes) {
    lsp::TextDocumentEdit one;
    one.textDocument.uri = uri;
    for (cursiv::TextEdit& row : rows) one.edits.emplace_back(std::move(row));
    moved.emplace_back(std::move(one));
  }
  edit.changes.reset();
  edit.documentChanges = std::move(moved);
}

}  // namespace support
