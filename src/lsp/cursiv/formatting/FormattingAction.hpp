#pragma once

#include <lsp/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/utils/Cancellation.hpp"

// The vocabulary of a rule: where (CST records) and what whitespace, never
// what the text becomes. The grammar half is in `AbstractFormatter.hpp`.

namespace cursiv {

enum class FormattingMode : std::uint8_t { Prepend, Append };

struct FormattingActionOptions {
  // Higher priority wins when two rules target the same gap.
  std::int32_t priority = 0;
  // Keep at least what is already there.
  bool allowMore = false;
  // Keep at most what is already there.
  bool allowLess = false;
};

// One whitespace instruction: `characters` spaces inline, `lines` line breaks
// then the indentation, `tabs` an indentation delta. Authors write
// `oneSpace`, `newLine` and `indent`.
struct FormattingMove {
  std::optional<std::int32_t> characters = std::nullopt;
  std::optional<std::int32_t> tabs = std::nullopt;
  std::optional<std::int32_t> lines = std::nullopt;
};

// A rule attached to one whitespace boundary. Several candidate moves make a
// `fit(...)`: the engine picks the one closest to the shape already written.
struct FormattingAction {
  FormattingActionOptions options;
  std::vector<FormattingMove> moves;
};

template <class NodeT>
class NodeFormatter;

class FormattingCollector {
 public:
  explicit FormattingCollector(const CancellationToken& token) noexcept
      : cancelToken(token) {}
  virtual ~FormattingCollector() noexcept = default;

  const CancellationToken cancelToken;
  virtual void collect(NodeId node, FormattingMode mode,
                       const FormattingAction& action) = 0;
  // The full replacement text of one hidden record -- a reformatted comment.
  virtual void replaceHidden(NodeId node, std::string text) = 0;
};

// A selection of CST records whitespace rules attach to, obtained from
// `NodeFormatter`.
class FormattingRegion {
 public:
  FormattingRegion() = default;
  FormattingRegion(const Cst* cst, std::vector<NodeId> nodes,
                   FormattingCollector* collector)
      : _cst(cst), _nodes(std::move(nodes)), _collector(collector) {}

  [[nodiscard]] bool empty() const noexcept { return nodes().empty(); }
  // The selected records, in document order.
  [[nodiscard]] std::span<const NodeId> nodes() const noexcept {
    if (_one != kNoNode) return {&_one, 1};
    return _nodes;
  }
  [[nodiscard]] const Cst* cst() const noexcept { return _cst; }

  // The whitespace before each selected record.
  FormattingRegion& prepend(const FormattingAction& action);
  // The whitespace after each selected record.
  FormattingRegion& append(const FormattingAction& action);
  FormattingRegion& surround(const FormattingAction& action);

  // A sub-selection. Negative indices count from the end.
  [[nodiscard]] FormattingRegion slice(std::ptrdiff_t start) const;
  [[nodiscard]] FormattingRegion slice(std::ptrdiff_t start,
                                       std::ptrdiff_t end) const;

 private:
  template <class NodeT>
  friend class NodeFormatter;

  // One record, held in place: what most rules select, at no allocation.
  // `kNoNode` selects nothing. The record comes first so a `{}` meant for the
  // list never reads as a record.
  FormattingRegion(NodeId node, const Cst* cst,
                   FormattingCollector* collector) noexcept
      : _cst(cst), _one(node), _collector(collector) {}

  [[nodiscard]] std::size_t normalizeIndex(std::ptrdiff_t index) const noexcept;

  const Cst* _cst = nullptr;
  // The selection: one record in `_one`, or a list in `_nodes`.
  std::vector<NodeId> _nodes;
  NodeId _one = kNoNode;
  FormattingCollector* _collector = nullptr;
};

// The formatter of one hidden record, such as a comment, reached by the
// terminal rule that produced it: `ruleName()` is its name in the grammar.
class HiddenNodeFormatter {
 public:
  HiddenNodeFormatter(const Cst& cst, NodeId node, std::int32_t baseIndentation,
                      const lsp::FormattingOptions& options,
                      std::string_view newlineStyle,
                      FormattingCollector& collector) noexcept
      : _cst(&cst),
        _node(node),
        _baseIndentation(baseIndentation),
        _options(&options),
        _newlineStyle(newlineStyle),
        _collector(&collector) {}

  [[nodiscard]] NodeId node() const noexcept { return _node; }
  [[nodiscard]] std::string_view ruleName() const noexcept {
    const Grammar* const grammar = _cst->grammar();
    return grammar != nullptr ? grammar->recordRule((*_cst)[_node])
                              : std::string_view{};
  }
  // The record's text, without the '\r' of a CRLF it ends inside.
  [[nodiscard]] std::string_view text() const noexcept;
  // The document's line ending, not this record's: a rewritten comment that
  // held none of its own would otherwise mix styles into the file.
  [[nodiscard]] std::string_view newlineStyle() const noexcept {
    return _newlineStyle;
  }
  // The indentation this record sits at, in indentation units.
  [[nodiscard]] std::int32_t baseIndentation() const noexcept {
    return _baseIndentation;
  }
  // The whitespace prefix for `baseIndentation() + delta`.
  [[nodiscard]] std::string indentation(std::int32_t delta = 0) const;

  // Replace the record's text wholesale. Each of its lines that starts a line
  // gets the record's margin, `baseIndentation()` unless this formatter sets a
  // rule on it. A rewriter writes the comment and not its margin.
  void replace(std::string text) const;

  // A rule on a hidden record sets its margin only, from its move's `tabs`: the
  // whitespace before a comment stays as written.
  HiddenNodeFormatter& prepend(const FormattingAction& action);
  HiddenNodeFormatter& append(const FormattingAction& action);
  HiddenNodeFormatter& surround(const FormattingAction& action);

 private:
  const Cst* _cst;
  NodeId _node;
  std::int32_t _baseIndentation;
  const lsp::FormattingOptions* _options;
  std::string_view _newlineStyle;
  FormattingCollector* _collector;
};

}  // namespace cursiv
