// The folds are the AST's: every node under the root at its record's bounds,
// and every comment record. The hooks say which nodes fold, whether their
// content is entered, and whether a fold keeps its last line.
#pragma once

#include <optional>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

struct AstNode;
struct CstNodeView;

class DefaultFoldingRangeProvider : public FoldingRangeProvider {
 public:
  explicit DefaultFoldingRangeProvider(const LspServices& services) noexcept
      : services(services) {}

  [[nodiscard]] std::vector<lsp::FoldingRange> getFoldingRanges(
      const Document& document, const CancellationToken& token) const override;

 protected:
  // A walk polls the request's token at each node and record it visits.
  virtual void collectFolding(const Document& document,
                              FoldingRangeAcceptor acceptor,
                              const CancellationToken& token) const;

  // Whether the node itself folds; its content is `shouldProcessContent`'s.
  [[nodiscard]] virtual bool shouldProcess(const AstNode& node) const;
  // Whether the node's content is entered at all; false skips it whole.
  [[nodiscard]] virtual bool shouldProcessContent(const AstNode& node) const;

  virtual void collectObjectFolding(const Document& document,
                                    const AstNode& node,
                                    FoldingRangeAcceptor acceptor,
                                    const CancellationToken& token) const;
  virtual void collectCommentFolding(const Document& document,
                                     const AstNode& node,
                                     FoldingRangeAcceptor acceptor,
                                     const CancellationToken& token) const;

  [[nodiscard]] virtual std::optional<lsp::FoldingRange> toFoldingRange(
      const Document& document, const CstNodeView& node,
      std::optional<std::string> kind = std::nullopt,
      const CancellationToken& token = kNoCancel) const;

  // False hides the last line: every comment, and a record ending in `}`,
  // `)` or `]`.
  [[nodiscard]] virtual bool includeLastFoldingLine(
      const CstNodeView& node, std::optional<std::string> kind) const;

  const LspServices& services;
};

}  // namespace cursiv
