#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/utils/Cancellation.hpp"

// The vocabulary of a rule: where (CST records) and what whitespace. The
// grammar half is in `AbstractFormatter.hpp`.

namespace cursiv {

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

// A rule attached to one whitespace boundary, usable as it is or with options,
// as in `oneSpace({.priority = 1})`. Without a move, the gap stays as written.
struct FormattingAction {
  FormattingActionOptions options = {};
  std::optional<FormattingMove> move = std::nullopt;
  // The other moves of a `fit(...)`, from the tightest to the loosest: the
  // engine picks the one closest to the shape already written.
  std::vector<FormattingMove> looserMoves = {};

  [[nodiscard]] FormattingAction operator()(
      const FormattingActionOptions& chosen) const {
    return {.options = chosen, .move = move, .looserMoves = looserMoves};
  }
};

// Javadoc by default. `start` and `end` are the comment's markers, never empty;
// `newLineStart` opens each line between them.
struct MultilineCommentFormatOptions {
  std::string start = "/**";
  std::string end = "*/";
  std::string newLineStart = " *";
};

template <class NodeT>
class NodeFormatter;

namespace detail {

enum class FormattingMode : std::uint8_t { Prepend, Append };

// The rules of one request, keyed by (record, side). A later rule of equal or
// higher priority replaces an earlier one on the same boundary, so a general
// rule declared first is refined by a specific one declared after it.
class FormattingActions {
 public:
  // Two slots per record, so a rule is found by indexing rather than by
  // hashing: the walk asks about every record it visits.
  explicit FormattingActions(NodeCount records, const CancellationToken& token);

  [[nodiscard]] const CancellationToken& cancelToken() const noexcept {
    return _cancelToken;
  }

  void collect(std::span<const NodeId> nodes, FormattingMode mode,
               const FormattingAction& action);

  [[nodiscard]] const FormattingAction* find(NodeId node,
                                             FormattingMode mode) const {
    const std::size_t k = key(node, mode);
    if (k >= _at.size()) return nullptr;
    const std::uint32_t slot = _at[k];
    return slot == kNoAction ? nullptr : &_pool[slot];
  }

 private:
  static constexpr std::uint32_t kNoAction = 0xFFFFFFFFU;

  [[nodiscard]] static constexpr std::size_t key(NodeId node,
                                                 FormattingMode mode) {
    return (std::size_t{node} << 1U) |
           static_cast<std::size_t>(mode == FormattingMode::Append);
  }

  CancellationToken _cancelToken;
  std::vector<std::uint32_t> _at;
  std::vector<FormattingAction> _pool;
};

}  // namespace detail

// A selection of CST records whitespace rules attach to, obtained from
// `NodeFormatter`.
class FormattingRegion {
 public:
  FormattingRegion() = default;

  [[nodiscard]] bool empty() const noexcept { return nodes().empty(); }
  // The selected records, in document order.
  [[nodiscard]] std::span<const NodeId> nodes() const noexcept {
    if (_one != kNoNode) return {&_one, 1};
    return _nodes;
  }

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
  // `kNoNode` selects nothing.
  FormattingRegion(NodeId node, detail::FormattingActions* actions) noexcept
      : _one(node), _actions(actions) {}
  FormattingRegion(std::vector<NodeId> nodes,
                   detail::FormattingActions* actions)
      : _nodes(std::move(nodes)), _actions(actions) {}

  [[nodiscard]] std::size_t normalizeIndex(std::ptrdiff_t index) const noexcept;

  // The selection: one record in `_one`, or a list in `_nodes`.
  std::vector<NodeId> _nodes;
  NodeId _one = kNoNode;
  detail::FormattingActions* _actions = nullptr;
};

// The formatter of one hidden record, such as a comment, reached by the
// terminal rule that produced it: `ruleName()` is its name in the grammar.
class HiddenNodeFormatter {
 public:
  HiddenNodeFormatter(const Cst& cst, NodeId node,
                      const lsp::FormattingOptions& options,
                      std::string_view newlineStyle) noexcept
      : _cst(&cst),
        _node(node),
        _options(&options),
        _newlineStyle(newlineStyle) {}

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
  [[nodiscard]] const lsp::FormattingOptions& options() const noexcept {
    return *_options;
  }

  // Replaces the record's text; an empty text changes nothing. `text` is
  // written as if the comment started at column 0: each of its lines gets the
  // record's margin, so never hand back `text()`, whose lines carry theirs.
  void replace(std::string text) {
    if (!text.empty()) _replacement = std::move(text);
  }
  [[nodiscard]] const std::string& replacement() const noexcept {
    return _replacement;
  }

 private:
  const Cst* _cst;
  NodeId _node;
  const lsp::FormattingOptions* _options;
  std::string_view _newlineStyle;
  std::string _replacement;
};

}  // namespace cursiv
