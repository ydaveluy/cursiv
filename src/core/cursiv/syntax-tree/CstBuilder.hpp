// How a tree is written, and the only writer of a `Cst`: the run an engine
// appends its records to, the repairs it notes, and the calls that end a
// pass.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/text/TextOffset.hpp"

namespace cursiv {

struct Grammar;

class CstBuilder {
 public:
  explicit CstBuilder(Cst& cst) : _cst(cst) {}

  // Copies records at their parsed offsets. The copy borrows the source's
  // translated text, grammar and AST.
  static Cst parsedCopy(const Cst& source, const SourceTranslation& translation,
                        const CancellationToken& stop) {
    Cst tree(translation.text());
    translation.toText(tree._stream.copyFrom(source._stream, stop));
    tree._recovered = source._recovered;
    tree._stands = source._stands;
    CstBuilder(tree).finish(source.entryRoot(), source.accepted());
    if (source.grammar()) tree.bindModel(*source.grammar(), source.owned());
    return tree;
  }

  // A repair, appended by the attempt that survived.
  void noteRepair(DiagnosticKind kind, ElementId element, TextOffset begin,
                  TextOffset end, std::vector<ElementId> also = {},
                  bool mixedIndent = false) {
    // Two identical repairs in a row are one fault: nested constructs closing
    // at one point expect the same closer.
    if (!_cst._repairs.empty()) {
      const ParseDiagnostic& last = _cst._repairs.back();
      if (last.kind == kind && last.element == element && last.begin == begin &&
          last.end == end && last.also == also &&
          last.mixedIndent == mixedIndent)
        return;
    }
    _cst._repairs.push_back(
        {kind, mixedIndent, element, std::move(also), begin, end, {}});
    _cst._recovered |= _cst._repairs.back().isSyntax();
  }
  // The repairs in the order they were made, which the tree gives away.
  [[nodiscard]] std::vector<ParseDiagnostic> takeRepairs() noexcept {
    return std::exchange(_cst._repairs, {});
  }

  // Where the parse stood past each edit, for its engine to stand there again.
  void keepStands(std::vector<std::uint32_t> stands) noexcept {
    _cst._stands = std::move(stands);
  }
  [[nodiscard]] static std::span<const std::uint32_t> stands(
      const Cst& cst) noexcept {
    return cst._stands;
  }

  // Where an engine writes its records, and where every reader reads them:
  // one run, indexed by node id.
  CstRun& stream() { return _cst._stream; }
  const CstRun& stream() const { return _cst._stream; }

  // Ends a pass: `root` is the record of the entry, none where the text gave
  // no tree, and `accepted` whether the whole text was read.
  void finish(NodeId root, bool accepted) noexcept {
    _cst._stream.settle();
    if (root != kNoNode && root < _cst.size())
      _cst.bindEntry(root);
    else
      _cst.bindEntry(kNoNode);
    _cst.bindAccepted(accepted);
  }
  void bindModel(const Grammar& grammar, OwnedNodes owned) noexcept {
    _cst.bindModel(grammar, owned);
  }
  void bindTranslation(std::string_view document,
                       std::unique_ptr<SourceTranslation> translation) {
    _cst.bindTranslation(document, std::move(translation));
  }

 private:
  Cst& _cst;
};

}  // namespace cursiv
