#include "cursiv/documentation/DefaultCommentProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "cursiv/documentation/CommentNode.hpp"
#include "cursiv/documentation/DocComment.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

NodeId findCommentNode(const Document& document, const AstNode& node,
                       std::span<const std::string> ruleNames) {
  const Cst& cst = document.parseResult.cst();
  if (node.cstNodeId == kNoNode || node.cstNodeId >= cst.size() ||
      cst.grammar() == nullptr)
    return kNoNode;

  const Grammar& grammar = *cst.grammar();
  const NodeId nodeId = node.cstNodeId;
  const TextOffset nodeStart = cst[nodeId].begin;
  // The root takes a comment anywhere in its leading trivia; any other node
  // only the record right before it.
  const bool root = &node == document.parseResult.value;
  // An empty root has no first token for a comment to precede.
  if (root && nodeStart == cst[nodeId].end) return kNoNode;

  // Record ends never decrease: a binary search finds the last record that
  // ends before the node's text. Leading trivia inside the subtree counts.
  NodeId lo = 0, hi = nodeId;
  while (lo < hi) {
    const NodeId mid = std::midpoint(lo, hi);
    if (cst[mid].end <= nodeStart)
      lo = mid + 1;
    else
      hi = mid;
  }
  for (NodeId id = lo; id > 0;) {
    --id;
    const CstNode& record = cst[id];
    // A zero-width record separates nothing.
    if (record.begin == record.end) continue;
    if (!record.isHidden()) return kNoNode;
    if (std::ranges::find(ruleNames, grammar.recordRule(record)) !=
        ruleNames.end())
      return id;
    if (!root) return kNoNode;
  }
  return kNoNode;
}

DocComment parseDocComment(const Document& document, NodeId comment,
                           const DocCommentParseOptions& options) {
  const Cst& cst = document.parseResult.cst();
  const TextOffset begin = cst[comment].begin;
  // The text document gives the line, but its columns count code units and a
  // comment's count bytes: measure the column from the line start.
  const TextDocument& text = document.textDocument();
  const std::uint32_t line = text.positionAt(begin, kNoCancel).line;
  const TextOffset lineStart = text.offsetAt(Position{line, 0}, kNoCancel);
  const DocCommentPosition start{
      line, static_cast<std::uint32_t>(begin - lineStart), begin};
  return parseDocComment(cst.text(comment), start, options);
}

std::optional<std::string> DefaultCommentProvider::getComment(
    const AstNode& node, const Document* document) const {
  if (document == nullptr) document = node.getDocument();
  if (document == nullptr) return std::nullopt;
  const NodeId comment = findCommentNode(*document, node, _mlCommentRuleNames);
  if (comment == kNoNode) return std::nullopt;
  return std::string(document->parseResult.cst().text(comment));
}

}  // namespace cursiv
