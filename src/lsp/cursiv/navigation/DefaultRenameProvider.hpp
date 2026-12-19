// Renames a declaration and its references. Each edited document is read back
// with all its edits first, and one refusal refuses the rename. A language
// that writes another text at some sites overrides `renameSites`.
#pragma once

#include <lsp/types.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"

namespace cursiv {

class DefaultRenameProvider : public RenameProvider,
                              protected DefaultCoreService {
 public:
  explicit DefaultRenameProvider(const CoreServices& core) noexcept
      : DefaultCoreService(core) {}
  ~DefaultRenameProvider() noexcept override = default;

  [[nodiscard]] std::optional<lsp::Range> prepareRename(
      const Document& document, lsp::Position position,
      const CancellationToken& token) const override;

  [[nodiscard]] std::optional<lsp::WorkspaceEdit> rename(
      const Document& document, lsp::Position position,
      std::string_view newName, const CancellationToken& token) const override;

 protected:
  // One edit of a rename: `text` replaces `span` in `document`.
  struct RenameSite {
    DocumentId document = kNoDocument;
    TextRange span;
    std::string text;
  };

  // The edits renaming `targets`, never empty, to `newName`: by default the
  // new name at their declarations and every reference. Order is free; of two
  // sites over one span the later is kept, and other overlaps refuse.
  [[nodiscard]] virtual std::vector<RenameSite> renameSites(
      std::span<const AstNode* const> targets, std::string_view newName,
      const CancellationToken& token) const;

 private:
  // Substitutes each site's text in `source` and reads the document back: the
  // parse verdict holds, and each text is an unrepaired record of its own
  // writing the same member of a node of the same class.
  [[nodiscard]] bool isNameOfLanguage(const Document& source,
                                      std::span<const RenameSite> sites,
                                      const CancellationToken& token) const;
};

}  // namespace cursiv
