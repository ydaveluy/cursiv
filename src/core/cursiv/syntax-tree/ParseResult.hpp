#pragma once

#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/BlockArena.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"

// What one parse left behind: the CST and the AST nodes over it, the
// references to link, and what the repairs had to do.

namespace cursiv {

struct Grammar;
class ParseResultBuilder;

class ParseResult {
 public:
  struct PropertyOrigin {
    NodeId record;
    const AstNode* owner;
  };

 private:
  // Room made for nodes is left as it is until one is written there.
  struct NodeRoom : std::allocator<AstNode*> {
    template <class>
    struct rebind {
      using other = NodeRoom;
    };
    void construct(AstNode** at) noexcept { ::new (at) AstNode*; }
  };
  struct Tree {
    explicit Tree(Cst&& tree) : cst(std::move(tree)) {}

    Cst cst;
    // The nodes, in record order, and their storage.
    detail::BlockArena pool;
    std::vector<AstNode*, NodeRoom> nodes;
    std::vector<PropertyOrigin> origins;
  };
  std::shared_ptr<const Grammar> _grammarOwner;
  std::unique_ptr<Tree> _tree;  // destroyed before its grammar
  friend struct Document;
  void destroyNodes() noexcept;
  friend class ParseResultBuilder;

 public:
  ParseResult();
  explicit ParseResult(Cst&& tree);
  ParseResult(ParseResult&&) noexcept;
  ~ParseResult();

  // Destroy the current nodes before releasing their tree and leave src empty.
  ParseResult& operator=(ParseResult&& src) noexcept;

  // Const only: the AST points into the tree's text and names its records.
  [[nodiscard]] const Cst& cst() const noexcept;
  // Called by the language parser once the build is over, so readers get the
  // grammar from the tree.
  void bindGrammar(const Grammar& grammar) noexcept;
  void bindGrammar(std::shared_ptr<const Grammar> grammar) noexcept;
  // Called by `parseDocumentText`: the tree and diagnostics move to the
  // document's offsets, and the translator's errors join them. A failure
  // leaves the result fit only to be destroyed.
  void bindTranslation(std::string_view document,
                       std::unique_ptr<SourceTranslation> translation);

  // Null when no tree could be built: `diagnostics` says why.
  AstNode* value = nullptr;
  // What answers the tree's references, null where its language has none.
  // Held by pointer: this result moves, and every reference stores its address.
  std::unique_ptr<DocumentReferences> references;
  // What each repair did, in the order they were made and not by offset, then
  // what the conversions added.
  std::vector<ParseDiagnostic> diagnostics;
  bool accepted = false;

  explicit operator bool() const noexcept;

  // The root as a `T`, null when it is not one.
  template <class T>
  T* valueAs() const {
    return const_cast<T*>(ast_cast<T>(value));
  }

  // Former records that directly filled an adopted node, in record order.
  [[nodiscard]] std::span<const PropertyOrigin> propertyOrigins()
      const noexcept;

  // Every node the builder created, sorted by `cstNodeId`: postorder, so the
  // first hit containing an offset is the innermost. An id is not a key: a
  // wrapper shares its content's record.
  [[nodiscard]] OwnedNodes nodes() const noexcept;
};

}  // namespace cursiv
