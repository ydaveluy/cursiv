#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/text/TextOffset.hpp"

// The concrete syntax tree: a postorder run of 16-byte records, indexed by
// node id. A `const Cst&` never changes.

namespace cursiv {

// Defined at the end of this header: `Cst` returns one, and it needs `Cst`
// complete.
class ReverseNodeRange;

class CstBuilder;

struct Grammar;

// The tree, and the text it describes.
class Cst {
 public:
  Cst() = default;
  explicit Cst(std::string_view text) { setText(text); }
  // Hand-written so a moved-from tree reports itself empty: `= default` copies
  // the scalars, leaving the source claiming a size over storage it gave away.
  Cst(Cst&& other) noexcept { *this = std::move(other); }
  Cst& operator=(Cst&& other) noexcept {
    if (this == &other) return *this;
    _text = other._text;
    _entryRoot = other._entryRoot;
    _accepted = other._accepted;
    _recovered = other._recovered;
    _repairs = std::move(other._repairs);
    _stands = std::move(other._stands);
    _stream = std::move(other._stream);
    _grammar = other._grammar;
    _owned = other._owned;
    _translation = std::move(other._translation);
    other.clear();
    return *this;
  }
  ~Cst() = default;

  // Starts another parse. The AST nodes over this one must have been destroyed
  // first.
  void reset(std::string_view text) {
    clear();
    setText(text);
  }

 private:
  // Resets every field, and keeps the records' buffer.
  void clear() noexcept {
    _text = std::string_view(&kEmptyDocumentByte, std::size_t{0});
    _entryRoot = kNoNode;
    _accepted = false;
    _recovered = false;
    _repairs.clear();
    _stands.clear();
    _stream.clear();
    _grammar = nullptr;
    _owned = {};
    _translation.reset();
  }

  void setText(std::string_view text) {
    // Checked once: every offset in the tree is 32 bits, so a larger document
    // would report wrong spans rather than an error.
    if (text.size() > kMaxDocument)
      throw std::overflow_error(
          "cursiv: document exceeds the size limit, just under 4 GiB");
    // An empty view may carry a null pointer; one stable address keeps offset
    // arithmetic defined.
    _text = text.empty() ? std::string_view(&kEmptyDocumentByte, std::size_t{0})
                         : text;
  }

 public:
  std::string_view text() const { return _text; }
  NodeCount size() const { return _stream.records(); }

  // The entry is explicit because hidden trivia can be roots of the forest, so
  // neither zero nor `size()-1` finds it. `hasEntry()` means the entry rule
  // completed; a parse may still reject text after it and keep the root.
  bool hasEntry() const { return _entryRoot != kNoNode; }
  bool accepted() const { return _accepted; }
  // Whether a repair happened: `accepted() && !recovered()` is a clean parse,
  // `accepted() && recovered()` a repaired one. `ParseResult::diagnostics` says
  // what each repair did.
  bool recovered() const { return _recovered; }
  NodeId entryRoot() const { return _entryRoot; }
  NodeId entryBegin() const {
    return hasEntry() ? subtreeBegin(_entryRoot) : 0;
  }

  const CstNode& operator[](NodeId id) const { return node(id); }

  std::string_view text(NodeId id) const noexcept { return text(node(id)); }
  std::string_view text(const CstNode& n) const noexcept {
    return std::string_view(_text.data() + n.begin, n.end - n.begin);
  }
  // The text the parser read for `id`: `text(id)`, or in a translated
  // document the translated text the node was parsed from.
  std::string_view spelling(NodeId id) const noexcept {
    const CstNode& n = node(id);
    if (_translation == nullptr) return text(n);
    const TextRange at = _translation->textOf(id, {n.begin, n.end});
    return _translation->text().substr(at.begin, at.end - at.begin);
  }

  // Postorder gives the last child in constant time, not the next sibling:
  // walk `[subtreeBegin(id), id]`, or `reverseChildren` reversed.
  NodeId subtreeBegin(NodeId id) const {
    const NodeId extent = node(id).subtreeSize;
    return id - (extent - 1);
  }
  bool childless(NodeId id) const { return node(id).subtreeSize == 1; }
  bool contains(NodeId ancestor, NodeId descendant) const {
    return descendant >= subtreeBegin(ancestor) && descendant <= ancestor;
  }

  ReverseNodeRange reverseChildren(NodeId parent) const;

  // The grammar of the engine's records; null when no language parser
  // finished the tree.
  [[nodiscard]] const Grammar* grammar() const { return _grammar; }
  [[nodiscard]] OwnedNodes owned() const { return _owned; }
  // Null unless the language's translator rewrote the document: the AST's
  // views point into its text, while every offset here is the document's.
  [[nodiscard]] const SourceTranslation* translation() const {
    return _translation.get();
  }

  // The leaves in document order. `f` takes a `const CstLeaf&`.
  template <class F>
  void visitLeaves(F&& f) const {
    for (NodeId id = 0; id < size(); ++id) {
      const CstNode& n = node(id);
      if (n.subtreeSize == 1) f(leafOf(id, n));
    }
  }

  // The leaves are found from the records: ends never decrease over them, so a
  // caret is one bisection away, and record 0 is a leaf. A walk steps from one
  // leaf to the next over the parents that close between them.

  // Record `id`, which has no child, as a leaf.
  [[nodiscard]] CstLeaf asLeaf(NodeId id) const { return leafOf(id, node(id)); }

  // The first leaf ending past `offset`, or `size()`. A parent that read
  // blanks past its last leaf can be the first record ending past it; its
  // leaves then all end before, and the answer is the next leaf.
  [[nodiscard]] NodeId leafAfter(TextOffset offset) const {
    NodeId lo = 0, hi = size();
    while (lo < hi) {
      const NodeId mid = std::midpoint(lo, hi);
      if (node(mid).end <= offset)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo == size() || childless(lo) ? lo : nextLeaf(lo);
  }

  // The last leaf before record `at`, which is above 0; `at` may be `size()`.
  [[nodiscard]] NodeId leafBefore(NodeId at) const {
    do --at;
    while (!childless(at));
    return at;
  }

  // The first leaf after record `id`, or `size()`.
  [[nodiscard]] NodeId nextLeaf(NodeId id) const {
    do ++id;
    while (id < size() && !childless(id));
    return id;
  }

 private:
  // The only writer: an engine finishes the tree through the builder.
  friend class CstBuilder;

  void bindEntry(NodeId root) {
    // What `leafAfter` bisects on, checked once a parse is over.
    assert(std::ranges::is_sorted(_stream.all(), {}, &CstNode::end) &&
           "record ends never decrease");
    _entryRoot = root;
  }
  void bindAccepted(bool accepted) { _accepted = accepted; }
  // Set once a build is over: `owned` must not grow after this. `addressof`,
  // not `&`: the grammar DSL overloads the operator, and `Grammar` is only
  // declared here.
  void bindModel(const Grammar& grammar, OwnedNodes owned) {
    _grammar = std::addressof(grammar);
    _owned = owned;
  }
  // Moves a parse of the translated text to the document's offsets, and
  // keeps the text its AST points into. The text is bound first: a node's
  // destructor may read it.
  void bindTranslation(std::string_view document,
                       std::unique_ptr<SourceTranslation> translation) {
    SourceTranslation& bound = *translation;
    _translation = std::move(translation);
    setText(document);
    bound.bind(_stream.all());
  }

  const CstNode& node(NodeId id) const { return _stream.at(id); }

  static CstLeaf leafOf(NodeId id, const CstNode& n) {
    return CstLeaf{id, n.begin, n.end, n.isHidden(), n.isRecovered()};
  }

  static constexpr char kEmptyDocumentByte = '\0';

  std::string_view _text{&kEmptyDocumentByte, std::size_t{0}};
  NodeId _entryRoot = kNoNode;
  bool _accepted = false;
  bool _recovered = false;
  // Held for the parse's result, which takes them.
  std::vector<ParseDiagnostic> _repairs;
  // Where the parse stood past each edit it made, in its engine's words.
  std::vector<std::uint32_t> _stands;
  // The records the engine appended, or the ones a caller built by hand
  // through `CstBuilder`.
  CstRun _stream;
  const Grammar* _grammar = nullptr;
  OwnedNodes _owned;
  // The translated text the AST points into, and its map to the document.
  std::unique_ptr<const SourceTranslation> _translation;
};

// Reverse view over a forest or one parent's children. `_cursor` is the
// exclusive end of the unvisited prefix; incrementing skips a whole subtree.
class ReverseNodeRange {
 public:
  class Iterator {
   public:
    using iterator_category =
        std::input_iterator_tag;  // operator* is a prvalue
    using value_type = NodeId;
    using difference_type = std::ptrdiff_t;
    using pointer = void;
    using reference = NodeId;
    using iterator_concept = std::forward_iterator_tag;

    Iterator() = default;

    NodeId operator*() const { return _cursor - 1; }
    Iterator& operator++() {
      _cursor = _cst->subtreeBegin(_cursor - 1);
      return *this;
    }
    Iterator operator++(int) {
      Iterator copy = *this;
      ++*this;
      return copy;
    }
    bool operator==(const Iterator&) const = default;

   private:
    friend class ReverseNodeRange;
    Iterator(const Cst* cst, NodeId cursor) : _cst(cst), _cursor(cursor) {}
    const Cst* _cst = nullptr;
    NodeId _cursor = 0;
  };

  Iterator begin() const { return Iterator(_cst, _firstCursor); }
  Iterator end() const { return Iterator(_cst, _lastCursor); }

 private:
  friend ReverseNodeRange Cst::reverseChildren(NodeId) const;
  ReverseNodeRange(const Cst* cst, NodeId firstCursor, NodeId lastCursor)
      : _cst(cst), _firstCursor(firstCursor), _lastCursor(lastCursor) {}
  const Cst* _cst;
  NodeId _firstCursor;
  NodeId _lastCursor;
};

inline ReverseNodeRange Cst::reverseChildren(NodeId parent) const {
  return ReverseNodeRange(this, parent, subtreeBegin(parent));
}

}  // namespace cursiv
