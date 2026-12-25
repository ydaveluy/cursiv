// Renames a declaration and its references. Each edited document is read back
// with all its edits first, and one refusal refuses the rename, as does a
// document the content provider serves. A language that writes another text at
// some sites overrides `renameSites`.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"

namespace cursiv {

class DefaultRenameProvider : public RenameProvider,
                              protected DefaultCoreService {
 public:
  explicit DefaultRenameProvider(const LspServices& lsp) noexcept
      : DefaultCoreService(lsp), _lsp(lsp) {}
  ~DefaultRenameProvider() noexcept override = default;

  [[nodiscard]] std::optional<Range> prepareRename(
      const Document& document, Position position,
      const CancellationToken& token) const override;

  [[nodiscard]] std::optional<lsp::WorkspaceEdit> rename(
      const Document& document, Position position, std::string_view newName,
      const CancellationToken& token) const override;

 protected:
  // One edit of a rename: `text` replaces `span` in `document`.
  struct RenameSite {
    DocumentId document = kNoDocument;
    TextRange span;
    std::string text;
  };

  // The edits renaming `targets`, never empty, to `newName`: by default the
  // new name at their declarations and every reference. Order is free; of two
  // sites over one span the later is kept. Other overlaps, or no site, refuse
  // the name.
  [[nodiscard]] virtual std::vector<RenameSite> renameSites(
      std::span<const AstNode* const> targets, std::string_view newName,
      const CancellationToken& token) const;

 private:
  [[nodiscard]] bool served(const Document& document) const;
  // Each edited name must parse in its original role.
  [[nodiscard]] bool validRename(const Document& source,
                                 std::span<const RenameSite> sites,
                                 const CancellationToken& token) const;

  const LspServices& _lsp;
};

}  // namespace cursiv
