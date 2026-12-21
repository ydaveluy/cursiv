#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/utils/Cancellation.hpp"

// Where a member was written, and where a keyword was spelled, asked by
// name of an AST node, over the records of its document's tree. Pass the
// node's `document` to spare the walk up to the root.

namespace cursiv {

struct AstNode;
struct Document;

// The record `node` was built from: the first record of its own
// construction. An empty view for a node no document holds, or one whose
// record that tree does not have.
[[nodiscard]] CstNodeView cstNodeOf(const AstNode& node,
                                    const Document* document = nullptr);

// The records of `node`'s own construction that write `property`, in
// document order. A record that holds a node of its own ends the search down
// that branch. Empty for a tree that names no grammar.
[[nodiscard]] std::vector<CstNodeView> findNodesForProperty(
    const AstNode& node, std::string_view property,
    const CancellationToken& token, const Document* document = nullptr);

// The `index`-th in source order, clamped to the last one written -- a list
// member is what the index is for. An empty view only when the member was
// never written at all.
[[nodiscard]] CstNodeView findNodeForProperty(
    const AstNode& node, std::string_view property,
    const CancellationToken& token, std::size_t index = 0,
    const Document* document = nullptr);

// Every visible record of `node`'s own construction that spells `keyword`
// (in any case where the grammar allows), or `node`'s own record when it is
// that keyword. A record that holds a node of its own ends the search.
[[nodiscard]] std::vector<CstNodeView> findNodesForKeyword(
    const AstNode& node, std::string_view keyword,
    const CancellationToken& token, const Document* document = nullptr);

[[nodiscard]] CstNodeView findNodeForKeyword(
    const AstNode& node, std::string_view keyword,
    const CancellationToken& token, std::size_t index = 0,
    const Document* document = nullptr);

// Every hidden record of `node`'s own construction whose rule is
// `ruleName`, such as a comment. A nested node's records are its own.
[[nodiscard]] std::vector<CstNodeView> findHiddenNodes(
    const AstNode& node, std::string_view ruleName,
    const CancellationToken& token, const Document* document = nullptr);

// The siblings between the branches containing the endpoints in their
// nearest common composite, in document order. That composite is searched
// below `node`'s record, or the record of its nearest container holding both.
[[nodiscard]] std::vector<NodeId> interiorNodes(
    const AstNode& node, NodeId open, NodeId close,
    const CancellationToken& token, const Document* document = nullptr);

// The last visible leaf ending at or before `offset`. Trivia and repaired
// leaves are stepped over: the author wrote neither at a grammar position.
[[nodiscard]] CstLeaf findLeafBeforeOffset(const Cst& cst, TextOffset offset);

// The innermost node owning `leaf`, or null when nothing owns it.
[[nodiscard]] AstNode* ownerOfLeaf(const Cst& cst, NodeId leaf);
// The node that owns the caret, reached from the leaf before it. Null when no
// leaf answers or nothing owns it -- the caller's root stands in.
[[nodiscard]] AstNode* ownerAt(const Cst& cst, TextOffset offset);

namespace detail {

// The word a caret writes in: the visible leaf ending at the caret whose last
// scalar is a word's, else the word leaf the caret stands at the start of or
// inside; empty between words. What completes there replaces it.
[[nodiscard]] CstLeaf word_at(const Cst& cst, TextOffset offset);

// The text the parser read between two offsets of the document: its own text,
// or the translated text; empty where a bound is inside a replaced piece.
[[nodiscard]] std::string_view read_text(const Cst& cst, TextOffset begin,
                                         TextOffset end);

}  // namespace detail

}  // namespace cursiv
