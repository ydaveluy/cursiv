#include "cursiv/syntax-tree/ParseResultBuilder.hpp"

#include <algorithm>
#include <memory>
#include <numeric>

#include "cursiv/syntax-tree/DocumentReferences.hpp"

namespace cursiv {

ParseResultBuilder::ParseResultBuilder(ParseResult& out,
                                       const detail::AstMetaData& meta)
    : _out(out),
      _tree(*out._tree),
      _records(CstBuilder(_tree.cst).stream().all()) {
  if (meta.refs != nullptr) {
    _out.references = std::make_unique<DocumentReferences>(meta, cst());
    _resolver = _out.references.get();
    _handles = &_out.references->handles;
  }
  _out.accepted = cst().accepted();
  _out.diagnostics = CstBuilder(_tree.cst).takeRepairs();
}

void ParseResultBuilder::room(std::size_t nodes) {
  const std::size_t count = made();
  auto& list = _tree.nodes;
  list.resize(nodes);
  if (nodes == count && list.capacity() - nodes > nodes / 4)
    list.shrink_to_fit();
  _next = list.data() + count;
  _end = list.data() + nodes;
}

// A node is kept where its parents lead to the root, whatever order the
// nodes were made in. Each path walked is cut short for the next: a node on
// it points to the root, or to nothing where it is not kept, and the links
// kept are put back.
void ParseResultBuilder::prune(AstNode* root) {
  const std::span<AstNode*> nodes = _tree.nodes;
  std::vector<std::pair<AstNode*, AstNode*>> parents;
  parents.reserve(nodes.size());
  for (AstNode* node : nodes) {
    const AstNode* at = node;
    while (at != root && at->parent != nullptr && at->parent != root)
      at = at->parent;
    const bool kept = at == root || at->parent == root;
    while (node != root && node->parent != nullptr && node->parent != root) {
      AstNode* const parent = node->parent;
      if (kept) {
        parents.emplace_back(node, parent);
        node->parent = root;
      } else {
        node->parent = nullptr;
      }
      node = parent;
    }
  }
  for (const auto& [node, parent] : parents) node->parent = parent;
  const auto discarded = [root](const AstNode* node) {
    return node != nullptr && node != root && node->parent == nullptr;
  };
  std::erase_if(_tree.origins,
                [&](const auto& origin) { return discarded(origin.owner); });
  if (_handles != nullptr)
    for (detail::RefHandle& handle : *_handles)
      if (discarded(handle.owner)) handle.owner = nullptr;
  AstNode** kept = nodes.data();
  for (AstNode* const node : nodes)
    if (discarded(node)) {
      holdsNode(node->cstNodeId, false);
      node->~AstNode();
    } else {
      *kept++ = node;
    }
  _next = kept;
  room(made());
}

void ParseResultBuilder::finish(AstNode* root) {
  _out.value = root;
  auto& nodes = _tree.nodes;
  room(made());
  if (root != nullptr) root->parent = nullptr;
  // Only the root may remain unattached.
  const bool pruning = root != nullptr && nodes.size() != _attached + 1;
  if (pruning) prune(root);
  // A cleared record may be shared.
  if (pruning || _recheck)
    for (const AstNode* node : nodes) holdsNode(node->cstNodeId, true);
  if (!std::ranges::is_sorted(_tree.origins, {},
                              &ParseResult::PropertyOrigin::record))
    std::ranges::sort(_tree.origins, {}, &ParseResult::PropertyOrigin::record);
  if (!_recheck) return;
  const auto record = [](const AstNode* node) { return node->cstNodeId; };
  if (std::ranges::is_sorted(nodes, {}, record)) return;
  // Count dense records in creation order so wrappers follow their contents.
  const auto last = record(*std::ranges::max_element(nodes, {}, record));
  if (last / 2 >= nodes.size() || !std::in_range<NodeCount>(nodes.size())) {
    std::ranges::stable_sort(nodes, {}, record);
    return;
  }
  std::vector<NodeCount> next(std::size_t{last} + 1);
  for (const AstNode* node : nodes) ++next[record(node)];
  std::exclusive_scan(next.begin(), next.end(), next.begin(), NodeCount{0});
  for (AstNode* node : std::vector<AstNode*>(nodes.begin(), nodes.end()))
    nodes[next[record(node)]++] = node;
}

}  // namespace cursiv
