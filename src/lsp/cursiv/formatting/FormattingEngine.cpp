#include "cursiv/formatting/FormattingEngine.hpp"

#include <lsp/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/formatting/FormattingAction.hpp"
#include "cursiv/formatting/LineTerminator.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeRanges.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::detail {

namespace {

// A stretch of the document in bytes. Lines and columns are computed on
// demand: most gaps are never published.
struct TextSpan {
  TextOffset begin = 0;
  TextOffset end = 0;
  mutable std::optional<lsp::Range> lines;
  const TextDocument* text = nullptr;
  const CancellationToken& token;

  [[nodiscard]] const lsp::Range& range() const {
    if (!lines.has_value()) lines = toLsp(text->rangeAt(begin, end, token));
    return *lines;
  }
};

// An edit in bytes. Most are dropped as no-ops, so only a kept one is given
// lines and columns, when it is published.
struct PendingEdit {
  TextOffset begin = 0;
  TextOffset end = 0;
  // The priority of the rule that wrote the edit: two rules on the two sides
  // of one gap are told apart by it.
  std::int32_t priority = 0;
  std::string newText;
};

struct FormatContext {
  const Document& document;
  const Cst& cst;
  const lsp::FormattingOptions& options;
  const CancellationToken& token;
  std::int32_t indentation = 0;
  std::string_view newlineStyle = "\n";
};

// Ignored tokens share the gaps between CST records with whitespace.
bool whitespace_only(std::string_view text) {
  while (!text.empty()) {
    const char c = text.front();
    if (c == ' ' || (c >= '\t' && c <= '\r')) {
      text.remove_prefix(1);
    } else {
      std::size_t bytes = 0;
      const auto scalar = scalarAt(text.data(), text.size(), bytes);
      if (!unicode::within(unicode::kWhiteSpace,
                           std::size(unicode::kWhiteSpace), scalar))
        return false;
      text.remove_prefix(bytes);
    }
  }
  return true;
}

constexpr std::uint32_t kMaxTabSize = 64;

[[nodiscard]] constexpr std::uint32_t effective_tab_size(
    const lsp::FormattingOptions& options) noexcept {
  return std::clamp<std::uint32_t>(options.tabSize, 1u, kMaxTabSize);
}

[[nodiscard]] std::int32_t checked_count(std::int64_t count) {
  if (count < std::numeric_limits<std::int32_t>::min() ||
      count > std::numeric_limits<std::int32_t>::max())
    throw std::length_error("formatting count exceeds addressable range");
  return static_cast<std::int32_t>(count);
}

[[nodiscard]] std::string whitespace_text(
    std::int32_t characters, const lsp::FormattingOptions& options) {
  characters = std::max(characters, 0);
  return std::string(static_cast<std::size_t>(characters),
                     options.insertSpaces ? ' ' : '\t');
}

// The gap before `node`: from the end of `previous`, or from the start of the
// document when there is none.
[[nodiscard]] TextSpan gap_before(const FormatContext& context, NodeId previous,
                                  NodeId node) {
  const std::string_view text = context.cst.text();
  return {.begin = previous == kNoNode
                       ? 0u
                       : outside_crlf(text, context.cst[previous].end),
          .end = outside_crlf(text, context.cst[node].begin),
          .lines = std::nullopt,
          .text = &context.document.textDocument(),
          .token = context.token};
}

[[nodiscard]] std::int32_t line_count(const lsp::Range& range) {
  return checked_count(static_cast<std::int64_t>(range.end.line) -
                       range.start.line);
}

// The order of a client's edit list. One definition: the sink watches for it
// and `finalize_edits` restores it.
[[nodiscard]] bool edit_before(const PendingEdit& left,
                               const PendingEdit& right) noexcept {
  return left.begin != right.begin ? left.begin < right.begin
                                   : left.end < right.end;
}

// Where a format's edits go: the window is applied at the push, and the
// order watched there. A rule on a record that has children emits the gap
// past its whole subtree before the subtree, so the order is not a given.
class EditSink {
 public:
  EditSink(std::vector<PendingEdit>& out,
           const std::optional<RangeLines>& range) noexcept
      : _out(out), _range(range) {}

  void push(PendingEdit&& edit) {
    if (_range.has_value() && !_range->keeps(edit.begin, edit.end)) return;
    if (!_out.empty() && edit_before(edit, _out.back())) _sorted = false;
    _out.push_back(std::move(edit));
  }

  [[nodiscard]] bool sorted() const noexcept { return _sorted; }

 private:
  std::vector<PendingEdit>& _out;
  const std::optional<RangeLines>& _range;
  bool _sorted = true;
};

// The first piece of a line's leading whitespace: one tab, or a whole run of
// spaces. No bytes means the whitespace is over.
struct MarginPiece {
  std::uint32_t bytes = 0;
  bool tab = false;
};

[[nodiscard]] MarginPiece first_margin_piece(std::string_view text) noexcept {
  if (!text.empty() && text.front() == '\t') return {.bytes = 1, .tab = true};
  return {.bytes = static_cast<std::uint32_t>(
              std::min(text.find_first_not_of(' '), text.size()))};
}

// The indentation units of a piece: columns when inserting spaces (a tab
// counts `tabSize`), levels when inserting tabs (a tab or `tabSize` spaces
// count one, and each space left over counts one).
[[nodiscard]] std::int64_t piece_units(
    const MarginPiece& piece, const lsp::FormattingOptions& options) noexcept {
  const auto tabSize = effective_tab_size(options);
  if (piece.tab) return options.insertSpaces ? tabSize : 1;
  if (options.insertSpaces) return piece.bytes;
  return piece.bytes / tabSize + piece.bytes % tabSize;
}

// The spaces to drop from a run of `spaces` to take `units` off it, fewer
// than the run counts for. When tabs are inserted, the spaces the groups leave
// over go first, so the run keeps its whole groups.
[[nodiscard]] std::uint32_t spaces_for_units(
    std::uint32_t spaces, std::int64_t units,
    const lsp::FormattingOptions& options) noexcept {
  const auto count = static_cast<std::uint32_t>(units);
  if (options.insertSpaces) return count;
  const auto tabSize = effective_tab_size(options);
  const std::uint32_t leftover = spaces % tabSize;
  return count <= leftover ? count : leftover + (count - leftover) * tabSize;
}

// The indentation already written at the head of a line, in the unit the
// options ask for.
[[nodiscard]] std::int32_t existing_indentation_count(
    std::string_view text, const lsp::FormattingOptions& options) {
  std::int64_t count = 0;
  for (MarginPiece piece = first_margin_piece(text); piece.bytes > 0;
       piece = first_margin_piece(text)) {
    count += piece_units(piece, options);
    text.remove_prefix(piece.bytes);
  }
  return checked_count(count);
}

[[nodiscard]] std::int32_t indentation_count(
    std::int32_t level, const lsp::FormattingOptions& options) {
  return options.insertSpaces ? checked_count(static_cast<std::int64_t>(level) *
                                              effective_tab_size(options))
                              : level;
}

[[nodiscard]] std::int32_t fit_into_options(
    std::int32_t value, std::int32_t existing,
    const FormattingActionOptions& options) noexcept {
  if (options.allowMore) return std::max(existing, value);
  if (options.allowLess) return std::min(existing, value);
  return value;
}

// Which candidate move the gap already looks like: a `fit(oneSpace, newLine)`
// keeps a construction on one line while it is written on one, and does not
// pull a construction the author spread over three back onto one.
[[nodiscard]] const FormattingMove* find_fitting_move(
    const TextSpan& gap, const FormattingAction& action) {
  if (action.moves.empty()) return nullptr;
  if (action.moves.size() == 1u) return &action.moves.front();

  const std::int32_t existingLines = line_count(gap.range());
  for (const FormattingMove& move : action.moves) {
    if (move.lines.has_value() && existingLines <= *move.lines) return &move;
    if (!move.lines.has_value() && existingLines == 0) return &move;
  }
  return &action.moves.back();
}

// The indentation delta a rule's fitting move carries; none for a move
// without tabs, or no rule.
[[nodiscard]] std::int32_t tabs_of(const TextSpan& gap,
                                   const FormattingAction* action) {
  if (action == nullptr) return 0;
  const FormattingMove* const move = find_fitting_move(gap, *action);
  return move != nullptr && move->tabs.has_value() ? *move->tabs : 0;
}

[[nodiscard]] PendingEdit create_space_edit(
    const TextSpan& gap, std::int32_t spaces,
    const FormattingActionOptions& options) {
  // What the gap holds counts only for a rule that may keep it.
  if ((options.allowMore || options.allowLess) &&
      gap.range().start.line == gap.range().end.line) {
    const auto existing =
        checked_count(static_cast<std::int64_t>(gap.range().end.character) -
                      gap.range().start.character);
    spaces = fit_into_options(spaces, existing, options);
  }
  return PendingEdit{.begin = gap.begin,
                     .end = gap.end,
                     .newText = std::string(
                         static_cast<std::size_t>(std::max(spaces, 0)), ' ')};
}

[[nodiscard]] std::string repeat_newlines(std::int32_t count,
                                          std::string_view newlineStyle) {
  count = std::max(count, 0);
  std::string result;
  result.reserve(static_cast<std::size_t>(count) * newlineStyle.size());
  for (std::int32_t index = 0; index < count; ++index) result += newlineStyle;
  return result;
}

[[nodiscard]] PendingEdit create_line_edit(
    const TextSpan& gap, std::int32_t lines, const FormatContext& context,
    const FormattingActionOptions& options) {
  if (options.allowMore || options.allowLess)
    lines = fit_into_options(lines, line_count(gap.range()), options);
  std::string newText = repeat_newlines(lines, context.newlineStyle);
  newText += indentation_text(context.indentation, context.options);
  return PendingEdit{
      .begin = gap.begin, .end = gap.end, .newText = std::move(newText)};
}

[[nodiscard]] PendingEdit create_tab_edit(const TextSpan& gap, bool hasPrevious,
                                          const FormatContext& context) {
  const std::int32_t lines =
      std::max(line_count(gap.range()), hasPrevious ? 1 : 0);
  std::string newText = repeat_newlines(lines, context.newlineStyle);
  newText += indentation_text(context.indentation, context.options);
  return PendingEdit{
      .begin = gap.begin, .end = gap.end, .newText = std::move(newText)};
}

// A replacement comment, shifted as a block: the first line keeps whatever the
// margin edit put in front of it and every later line moves by the same delta,
// so a block comment's internal ` * ` alignment survives being indented.
[[nodiscard]] std::string reindent_text(std::string_view text,
                                        std::int32_t characterIncrease,
                                        const lsp::FormattingOptions& options) {
  if (characterIncrease == 0) return std::string(text);
  const std::string prefix = characterIncrease > 0
                                 ? whitespace_text(characterIncrease, options)
                                 : std::string();

  std::string result;
  result.reserve(text.size());
  bool firstLine = true;
  std::size_t cursor = 0;
  while (cursor <= text.size()) {
    const auto terminator = find_next_line_terminator(text, cursor);
    const std::size_t lineEnd =
        terminator.has_value() ? terminator->position : text.size();
    const std::string_view line = text.substr(cursor, lineEnd - cursor);

    if (firstLine) {
      result.append(line);
      firstLine = false;
    } else if (characterIncrease > 0) {
      result += prefix;
      result.append(line);
    } else {
      std::size_t trim = 0;
      auto remaining = static_cast<std::size_t>(
          -static_cast<std::int64_t>(characterIncrease));
      while (trim < line.size() && remaining > 0 &&
             is_horizontal_whitespace(line[trim])) {
        ++trim;
        --remaining;
      }
      result.append(line.substr(trim));
    }

    if (!terminator.has_value()) break;
    // The terminator's own bytes, verbatim: turning a lone '\r' into "\r\n"
    // would insert a byte that was never in the document.
    result.append(text.substr(terminator->position, terminator->length));
    cursor = terminator->position + terminator->length;
  }
  return result;
}

// Only a comment's margin is rewritten, to `level` units, never the gap in
// front of it; a trailing comment keeps its column, the author's alignment.
void emit_hidden_edits(NodeId previous, NodeId hidden, const TextSpan& gap,
                       std::int32_t level, const std::string* replacement,
                       const FormatContext& context, EditSink& sink) {
  const CstNode& node = context.cst[hidden];
  const TextOffset nodeEnd = outside_crlf(context.cst.text(), node.end);
  const TextDocument& document = context.document.textDocument();
  const std::uint32_t startLine = gap.range().end.line;
  const TextOffset lineStart =
      document.offsetAt(Position{startLine, 0}, context.token);
  const std::string_view margin =
      document.getText().substr(lineStart, node.begin - lineStart);
  const bool trailing =
      (previous != kNoNode && gap.range().start.line == startLine) ||
      !whitespace_only(margin);
  const std::int32_t expected = indentation_count(level, context.options);
  const std::int32_t increase =
      trailing
          ? 0
          : checked_count(static_cast<std::int64_t>(expected) -
                          existing_indentation_count(margin, context.options));

  // A rewritten comment is replaced whole, and its first line's margin travels
  // inside the replacement when the comment starts the line -- a separate
  // margin edit would collide with the node replacement at the same offset.
  if (replacement != nullptr) {
    std::string foldedIndent;
    if (increase != 0) {
      if (lineStart == node.begin)
        foldedIndent = indentation_text(level, context.options);
      else
        sink.push(
            PendingEdit{.begin = lineStart,
                        .end = node.begin,
                        .newText = indentation_text(level, context.options)});
    }
    std::string text = reindent_text(*replacement, expected, context.options);
    if (!foldedIndent.empty()) text.insert(0, foldedIndent);
    sink.push(PendingEdit{
        .begin = node.begin, .end = nodeEnd, .newText = std::move(text)});
    return;
  }

  if (increase == 0) return;

  // Margin only, one column-0 edit per line of the comment. No whole-node
  // replacement, so there is no offset to collide with -- and the comment's own
  // bytes are never rewritten.
  const std::string_view text =
      context.cst.text().substr(node.begin, nodeEnd - node.begin);
  std::uint32_t lineIndex = 0;
  std::size_t cursor = 0;
  // Use the same line boundaries as TextDocument, including a lone '\r'.
  while (cursor <= text.size()) {
    const auto terminator = find_next_line_terminator(text, cursor);
    const std::size_t lineEnd =
        terminator.has_value() ? terminator->position : text.size();
    const std::string_view line = text.substr(cursor, lineEnd - cursor);
    const std::uint32_t at = startLine + lineIndex;
    const TextOffset lineOffset =
        document.offsetAt(Position{at, 0}, context.token);
    if (increase > 0) {
      sink.push(
          PendingEdit{.begin = lineOffset,
                      .end = lineOffset,
                      .newText = whitespace_text(increase, context.options)});
    } else {
      // The first line's whitespace lives before the record, in the margin;
      // every later line's lives in the record's own text. The units come off
      // in the measure that counted them, not one byte each.
      const std::string_view own = lineIndex == 0 ? margin : line;
      std::int64_t left = -static_cast<std::int64_t>(increase);
      std::uint32_t removable = 0;
      std::string kept;
      while (left > 0) {
        const MarginPiece piece = first_margin_piece(own.substr(removable));
        if (piece.bytes == 0) break;
        const std::int64_t units = piece_units(piece, context.options);
        if (units <= left) {
          removable += piece.bytes;
          left -= units;
          continue;
        }
        // Part of the piece stays. A tab worth several columns cannot be cut,
        // so the columns it keeps are written as spaces.
        if (piece.tab) {
          ++removable;
          kept = whitespace_text(checked_count(units - left), context.options);
        } else {
          removable += spaces_for_units(piece.bytes, left, context.options);
        }
        break;
      }
      if (removable > 0)
        sink.push(PendingEdit{.begin = lineOffset,
                              .end = lineOffset + removable,
                              .newText = std::move(kept)});
    }
    if (!terminator.has_value()) break;
    ++lineIndex;
    cursor = terminator->position + terminator->length;
  }
}

// The gap between two records, rewritten. `context.indentation` is mutated by a
// move carrying tabs and the caller restores it: that is how an `indent` on a
// composite record reaches everything inside it.
void emit_gap_edits(NodeId previous, NodeId node,
                    const FormattingAction& action, FormatContext& context,
                    EditSink& sink) {
  if (previous != kNoNode &&
      context.cst[previous].end > context.cst[node].begin)
    return;

  const TextSpan gap = gap_before(context, previous, node);
  const auto push = [&](PendingEdit&& edit) {
    edit.priority = action.options.priority;
    sink.push(std::move(edit));
  };
  const FormattingMove* move = find_fitting_move(gap, action);
  if (move && move->tabs.has_value())
    context.indentation = checked_count(
        static_cast<std::int64_t>(context.indentation) + *move->tabs);
  const auto text = gap.text->getText().substr(gap.begin, gap.end - gap.begin);
  if (!whitespace_only(text)) return;
  if (move == nullptr) {
    // A rule with no move keeps the gap, at its priority, against a rule on the
    // gap's other side.
    push(PendingEdit{
        .begin = gap.begin, .end = gap.end, .newText = std::string(text)});
    return;
  }

  if (move->characters.has_value()) {
    // The break ending a line comment must not be replaced by spaces.
    if (previous == kNoNode || !context.cst[previous].isHidden())
      push(create_space_edit(gap, *move->characters, action.options));
  } else if (move->lines.has_value()) {
    push(create_line_edit(gap, *move->lines, context, action.options));
  } else if (move->tabs.has_value()) {
    push(create_tab_edit(gap, previous != kNoNode, context));
  }
}

// Two edits over one range are two rules over one gap: the higher priority
// wins, the later one on a tie. Other overlaps keep the later edit, and an
// edit that changes nothing is dropped.
[[nodiscard]] std::vector<lsp::TextEdit> finalize_edits(
    const Document& document, std::vector<PendingEdit> edits, bool sorted,
    const CancellationToken& token) {
  if (!sorted)
    std::ranges::stable_sort(edits,
                             [&](const PendingEdit& a, const PendingEdit& b) {
                               throwIfCancelled(token);
                               return edit_before(a, b);
                             });

  std::size_t kept = 0;
  for (std::size_t at = 0; at < edits.size(); ++at) {
    throwIfCancelled(token);
    PendingEdit& edit = edits[at];
    if (kept > 0 && edits[kept - 1].begin == edit.begin &&
        edits[kept - 1].end == edit.end) {
      if (edits[kept - 1].priority <= edit.priority)
        edits[kept - 1] = std::move(edit);
      continue;
    }
    while (kept > 0 && edit.begin < edits[kept - 1].end) --kept;
    if (kept != at) edits[kept] = std::move(edit);
    ++kept;
  }
  edits.resize(kept);

  std::vector<lsp::TextEdit> result;
  result.reserve(edits.size());
  const TextDocument& lines = document.textDocument();
  const std::string_view text = lines.getText();
  for (PendingEdit& edit : edits) {
    throwIfCancelled(token);
    // Compared as-is: stripping '\r' here would make a CRLF document's lines
    // differ from the CRLF just produced, turning an already-formatted file
    // into a full-file diff of no-op edits.
    if (edit.newText == text.substr(edit.begin, edit.end - edit.begin))
      continue;
    result.push_back(lsp::TextEdit{
        .range = toLsp(lines.rangeAt(edit.begin, edit.end, token)),
        .newText = std::move(edit.newText)});
  }
  return result;
}

}  // namespace

std::string indentation_text(std::int32_t indentation,
                             const lsp::FormattingOptions& options) {
  indentation = std::max(indentation, 0);
  if (options.insertSpaces)
    return std::string(
        static_cast<std::size_t>(indentation_count(indentation, options)), ' ');
  return std::string(static_cast<std::size_t>(indentation), '\t');
}

FormattingActions::FormattingActions(NodeCount records,
                                     const CancellationToken& token)
    : FormattingCollector(token) {
  constexpr std::size_t kBatch = 64 * 1024;
  const auto slots = std::size_t{records} * 2;
  _at.reserve(slots);
  while (_at.size() < slots) {
    throwIfCancelled(token);
    _at.resize(std::min(slots, _at.size() + kBatch), kNoAction);
  }
}

void FormattingActions::collect(NodeId node, FormattingMode mode,
                                const FormattingAction& action) {
  throwIfCancelled(cancelToken);
  const std::size_t k = key(node, mode);
  if (k >= _at.size()) return;
  std::uint32_t& slot = _at[k];
  if (slot == kNoAction) {
    slot = static_cast<std::uint32_t>(_pool.size());
    _pool.push_back(action);
  } else if (_pool[slot].options.priority <= action.options.priority) {
    _pool[slot] = action;
  }
}

void FormattingActions::replaceHidden(NodeId node, std::string text) {
  _replacements.insert_or_assign(node, std::move(text));
}

const FormattingAction* FormattingActions::find(NodeId node,
                                                FormattingMode mode) const {
  const std::size_t k = key(node, mode);
  if (k >= _at.size()) return nullptr;
  const std::uint32_t slot = _at[k];
  return slot == kNoAction ? nullptr : &_pool[slot];
}

const std::string* FormattingActions::replacement(NodeId node) const {
  const auto it = _replacements.find(node);
  return it == _replacements.end() ? nullptr : &it->second;
}

RangeLines::RangeLines(const TextDocument& text, const lsp::Range& range,
                       const CancellationToken& token) {
  const std::uint32_t lines = text.lineCount(token);
  const auto start = [&](std::uint32_t line) -> std::uint64_t {
    if (line >= lines) return std::uint64_t{text.getText().size()} + 1;
    return text.offsetAt(Position{line, 0}, token);
  };
  _first = start(range.start.line);
  const auto last = lastLine(range);
  _last = start(last);
  _afterLast = start(last + 1);
}

std::vector<lsp::TextEdit> run_formatting(
    const Document& document, const Cst& cst,
    const lsp::FormattingOptions& options,
    const std::optional<RangeLines>& range, FormattingActions& actions,
    cursiv::FunctionRef<void(NodeId, std::int32_t, std::string_view)>
        visitHidden,
    const CancellationToken& token) {
  throwIfCancelled(token);
  if (cst.size() == 0) return {};

  FormatContext context{
      .document = document,
      .cst = cst,
      .options = options,
      .token = token,
      .indentation = 0,
      .newlineStyle = detect_newline_style(document.textDocument().getText())};

  struct Frame {
    NodeId id;
    std::int32_t saved;
    bool exit;
  };
  std::vector<Frame> stack;
  // Where the frames of nodes still to visit stand in `stack`, the next last.
  std::vector<std::size_t> pending;
  const auto push = [&](Frame frame) {
    throwIfCancelled(token);
    if (!frame.exit) pending.push_back(stack.size());
    stack.push_back(frame);
  };
  for (NodeId past = cst.size(); past > 0; past = cst.subtreeBegin(past - 1))
    push(Frame{.id = past - 1, .saved = 0, .exit = false});
  // The node after the one just popped, its children not yet pushed: its next
  // sibling, or the nearest ancestor's -- what an `append` targets.
  const auto next_node = [&]() {
    return pending.empty() ? kNoNode : stack[pending.back()].id;
  };

  // An `append` whose target is a hidden record shapes that record's margin
  // at the record's own visit, from the level in force where the rule was
  // read; the record's own `prepend` takes precedence.
  struct PendingAppend {
    NodeId target = kNoNode;
    // Hidden callbacks may grow the action pool; retain its key, not a pointer.
    NodeId source = kNoNode;
    std::int32_t indentation = 0;
  };
  PendingAppend pendingAppend;

  std::vector<PendingEdit> edits;
  EditSink sink(edits, range);
  NodeId lastLeaf = kNoNode;
  while (!stack.empty()) {
    throwIfCancelled(token);
    const Frame frame = stack.back();
    stack.pop_back();
    if (!frame.exit) pending.pop_back();
    if (frame.exit) {
      context.indentation = frame.saved;
      continue;
    }

    const NodeId id = frame.id;
    const std::int32_t initial = context.indentation;
    const bool hidden = cst[id].isHidden();
    const FormattingAction* prepend = actions.find(id, FormattingMode::Prepend);

    if (hidden) {
      const TextSpan gap = gap_before(context, lastLeaf, id);
      const auto level = [&](const FormattingAction* own) {
        if (own != nullptr)
          return checked_count(static_cast<std::int64_t>(context.indentation) +
                               tabs_of(gap, own));
        if (pendingAppend.target == id)
          return checked_count(
              static_cast<std::int64_t>(pendingAppend.indentation) +
              tabs_of(gap, actions.find(pendingAppend.source,
                                        FormattingMode::Append)));
        return context.indentation;
      };
      // The margin the comment is about to get, which is what
      // `HiddenNodeFormatter::indentation()` reports.
      visitHidden(id, level(prepend), context.newlineStyle);
      // The callback may have just registered a rule for this very record,
      // which moves the pool: re-read before the uses below.
      prepend = actions.find(id, FormattingMode::Prepend);
      emit_hidden_edits(lastLeaf, id, gap, level(prepend),
                        actions.replacement(id), context, sink);
    }

    // A level is set on the record and travels down its subtree; a childless
    // record has no inside to carry it.
    if (prepend != nullptr && !hidden) {
      const std::int32_t before = context.indentation;
      emit_gap_edits(lastLeaf, id, *prepend, context, sink);
      if (cst.childless(id)) context.indentation = before;
    }

    // The level an `append` sets starts past its source: at the source's exit
    // when the source has an inside.
    std::int32_t after = initial;
    if (const FormattingAction* append =
            actions.find(id, FormattingMode::Append);
        append != nullptr) {
      if (const NodeId next = next_node(); next == kNoNode) {
        // nothing follows: there is no gap to format
      } else if (cst[next].isHidden()) {
        pendingAppend = PendingAppend{
            .target = next, .source = id, .indentation = context.indentation};
      } else {
        const std::int32_t before = context.indentation;
        emit_gap_edits(id, next, *append, context, sink);
        if (cst.childless(next)) context.indentation = before;
        after = checked_count(static_cast<std::int64_t>(initial) +
                              context.indentation - before);
        if (!cst.childless(id)) context.indentation = before;
      }
    }

    if (cst.childless(id)) {
      lastLeaf = id;
      continue;
    }

    push(Frame{.id = id, .saved = after, .exit = true});
    // `reverseChildren` yields the last child first, so pushing in that order
    // pops them back in document order.
    for (const NodeId child : cst.reverseChildren(id))
      push(Frame{.id = child, .saved = 0, .exit = false});
  }

  const bool sorted = sink.sorted();
  return finalize_edits(document, std::move(edits), sorted, token);
}

}  // namespace cursiv::detail
