#include "cursiv/ranges/DefaultFoldingRangeProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

std::vector<lsp::FoldingRange> DefaultFoldingRangeProvider::getFoldingRanges(
    const Document& document, const CancellationToken& token) const {
  throwIfCancelled(token);
  std::vector<lsp::FoldingRange> foldings;
  collectFolding(
      document,
      [&](lsp::FoldingRange range) {
        throwIfCancelled(token);
        foldings.push_back(std::move(range));
      },
      token);
  return foldings;
}

void DefaultFoldingRangeProvider::collectFolding(
    const Document& document, FoldingRangeAcceptor acceptor,
    const CancellationToken& token) const {
  if (!document.hasAst()) return;
  const AstNode& root = *document.parseResult.value;
  const AstReflection& reflection = *services.astReflection;
  const TextDocument& text = document.textDocument();
  const auto onOneLine = [&](const AstNode& node) {
    if (node.cstNodeId == kNoNode) return false;
    const CstNode& record = document.parseResult.cst()[node.cstNodeId];
    const std::uint32_t line = text.positionAt(record.begin, token).line;
    return record.end < text.offsetAt(Position{line + 1, 0}, token);
  };
  if (shouldProcessContent(root)) {
    // Preorder over what the root contains, siblings in document order.
    std::vector<const AstNode*> pending;
    const auto enter = [&](const AstNode& node) {
      const std::size_t first = pending.size();
      reflection.visitProperties(
          node, [&](std::string_view, std::uint32_t, const AstNode& child) {
            throwIfCancelled(token);
            pending.push_back(&child);
          });
      std::reverse(pending.begin() + static_cast<std::ptrdiff_t>(first),
                   pending.end());
    };
    enter(root);
    while (!pending.empty()) {
      throwIfCancelled(token);
      const AstNode& node = *pending.back();
      pending.pop_back();
      // Such a node folds nothing, nor does what it contains.
      if (onOneLine(node)) continue;
      if (shouldProcess(node))
        collectObjectFolding(document, node, acceptor, token);
      if (shouldProcessContent(node)) enter(node);
    }
  }
  collectCommentFolding(document, root, acceptor, token);
}

bool DefaultFoldingRangeProvider::shouldProcess(const AstNode&) const {
  return true;
}

bool DefaultFoldingRangeProvider::shouldProcessContent(const AstNode&) const {
  return true;
}

void DefaultFoldingRangeProvider::collectObjectFolding(
    const Document& document, const AstNode& node,
    FoldingRangeAcceptor acceptor, const CancellationToken& token) const {
  if (node.cstNodeId == kNoNode) return;
  const CstNodeView record{&document.parseResult.cst(), node.cstNodeId};
  if (std::optional<lsp::FoldingRange> range =
          toFoldingRange(document, record, std::nullopt, token))
    acceptor(std::move(*range));
}

void DefaultFoldingRangeProvider::collectCommentFolding(
    const Document& document, const AstNode& node,
    FoldingRangeAcceptor acceptor, const CancellationToken& token) const {
  const Cst& cst = document.parseResult.cst();
  // Trivia outside the entry are roots of the forest, so the document's root
  // answers for the whole tape.
  NodeId first = 0;
  NodeId past = cst.size();
  if (&node != document.parseResult.value) {
    if (node.cstNodeId == kNoNode) return;
    first = cst.subtreeBegin(node.cstNodeId);
    past = node.cstNodeId + 1;
  }
  const auto kComment = lsp::FoldingRangeKind::Comment;
  for (NodeId id = first; id < past; ++id) {
    throwIfCancelled(token);
    if (!cst[id].isHidden()) continue;
    if (std::optional<lsp::FoldingRange> range =
            toFoldingRange(document, CstNodeView{&cst, id}, kComment, token))
      acceptor(std::move(*range));
  }
}

std::optional<lsp::FoldingRange> DefaultFoldingRangeProvider::toFoldingRange(
    const Document& document, const CstNodeView& node,
    std::optional<std::string> kind, const CancellationToken& token) const {
  const TextDocument& text = document.textDocument();
  const Position start = text.positionAt(node.begin(), token);
  // Most records end before the line two below their start: that line's
  // offset tells it without the record's end position.
  if (node.end() < text.offsetAt(Position{start.line + 2, 0}, token))
    return std::nullopt;
  Position end = text.positionAt(node.end(), token);
  if (end.line < start.line + 2) return std::nullopt;
  // The closer stays visible: the fold stops at the end of the line before.
  if (!includeLastFoldingLine(node, kind))
    end =
        text.positionAt(text.offsetAt(Position{end.line, 0}, token) - 1, token);
  lsp::FoldingRange range;
  range.startLine = start.line;
  range.endLine = end.line;
  range.startCharacter = start.character;
  range.endCharacter = end.character;
  range.kind = std::move(kind);
  return range;
}

bool DefaultFoldingRangeProvider::includeLastFoldingLine(
    const CstNodeView& node, std::optional<std::string> kind) const {
  if (kind.has_value() && *kind == lsp::FoldingRangeKind::Comment) return false;
  const std::string_view text = node.text();
  if (text.empty()) return true;
  const char last = text.back();
  return last != '}' && last != ')' && last != ']';
}

}  // namespace cursiv
