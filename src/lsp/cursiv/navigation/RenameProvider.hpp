// Rename, and the request that asks permission first: `prepareRename` decides
// whether an edit box opens, `rename` returns every edit to make.
#pragma once

#include <optional>
#include <string_view>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class RenameProvider {
 public:
  virtual ~RenameProvider() noexcept = default;

  // Called under the workspace read lock. The span of the name under the caret,
  // a reference or the declaration; `nullopt` when nothing renames there.
  [[nodiscard]] virtual std::optional<Range> prepareRename(
      const Document& document, Position position,
      const CancellationToken&) const = 0;

  // Called under the workspace read lock. The declaration and every reference
  // rewritten to `newName`, by URI; `nullopt` when nothing renames there. A
  // refused `newName` throws a `RequestError`, whose message is shown.
  [[nodiscard]] virtual std::optional<lsp::WorkspaceEdit> rename(
      const Document& document, Position position, std::string_view newName,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
