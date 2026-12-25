#include "cursiv/syntax-tree/ParseResult.hpp"

#include <algorithm>
#include <cassert>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"

namespace cursiv {

ParseResult::ParseResult() : ParseResult(Cst()) {}

ParseResult::ParseResult(Cst&& tree)
    : _tree(std::make_unique<Tree>(std::move(tree))) {}

// Hand-written so the source reports itself empty, as an assignment leaves it:
// `= default` would keep `value` over a tree it gave away.
ParseResult::ParseResult(ParseResult&& src) noexcept { *this = std::move(src); }

ParseResult::~ParseResult() { destroyNodes(); }

// No order is needed: a node's destructor frees what its members own, and a
// child is a plain pointer, so this never recurses. The nodes' memory stays
// with the pool.
void ParseResult::destroyNodes() noexcept {
  if (_tree == nullptr) return;
  for (AstNode* const node : _tree->nodes) node->~AstNode();
  _tree->nodes.clear();
}

ParseResult& ParseResult::operator=(ParseResult&& src) noexcept {
  if (this == &src) return *this;
  destroyNodes();
  references = std::move(src.references);
  _tree = std::move(src._tree);
  _grammarOwner = std::move(src._grammarOwner);
  value = std::exchange(src.value, nullptr);
  diagnostics = std::move(src.diagnostics);
  accepted = std::exchange(src.accepted, false);
  return *this;
}

const Cst& ParseResult::cst() const noexcept { return _tree->cst; }

void ParseResult::bindGrammar(const Grammar& grammar) noexcept {
  // The key is read off the nodes: written before the sort, never after.
  assert(std::is_sorted(_tree->nodes.begin(), _tree->nodes.end(),
                        [](const AstNode* a, const AstNode* b) {
                          return a->cstNodeId < b->cstNodeId;
                        }));
  CstBuilder(_tree->cst).bindModel(grammar, _tree->nodes);
}

void ParseResult::bindGrammar(std::shared_ptr<const Grammar> grammar) noexcept {
  _grammarOwner = std::move(grammar);
  bindGrammar(*_grammarOwner);
}

// The tree takes the text first: its nodes point into it.
void ParseResult::bindTranslation(
    std::string_view document, std::unique_ptr<SourceTranslation> translation) {
  assert(_tree->cst.translation() == nullptr &&
         "a result binds one translation");
  const SourceTranslation& bound = *translation;
  CstBuilder(_tree->cst).bindTranslation(document, std::move(translation));
  bound.toDocument(std::span(diagnostics));
  const auto errors = bound.errors();
  diagnostics.insert(diagnostics.end(), errors.begin(), errors.end());
}

std::span<const ParseResult::PropertyOrigin> ParseResult::propertyOrigins()
    const noexcept {
  if (!_tree) return {};
  return _tree->origins;
}

OwnedNodes ParseResult::nodes() const noexcept {
  return _tree != nullptr ? OwnedNodes(_tree->nodes) : OwnedNodes();
}

ParseResult::operator bool() const noexcept {
  return accepted && value != nullptr;
}

}  // namespace cursiv
