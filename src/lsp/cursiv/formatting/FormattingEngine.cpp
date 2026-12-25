#include "cursiv/formatting/FormattingEngine.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/formatting/FormattingAction.hpp"
#include "cursiv/formatting/LineTerminator.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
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
  mutable std::optional<Range> lines;
  const TextDocument* text = nullptr;
  const CancellationToken& token;

  [[nodiscard]] const Range& range() const {
    if (!lines.has_value()) lines = text->rangeAt(begin, end, token);
    return *lines;
  }
};

// An edit in bytes. Most are dropped as no-ops, so only a kept one is given
// lines and columns, when it is published.
struct PendingEdit {
  TextOffset begin = 0;
  TextOffset end = 0;
  std::string newText;
  // The record whose rule wrote the edit, and the priority of that rule.
  NodeId source = kNoNode;
  std::int32_t priority = 0;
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

// A margin `columns` wide, in the characters the options ask for.
[[nodiscard]] std::string margin_text(std::int64_t columns,
                                      const lsp::FormattingOptions& options) {
  const auto width = static_cast<std::size_t>(
      checked_count(std::max<std::int64_t>(columns, 0)));
  if (options.insertSpaces) return std::string(width, ' ');
  const auto tabSize = effective_tab_size(options);
  std::string margin(width / tabSize, '\t');
  margin.append(width % tabSize, ' ');
  return margin;
}

[[nodiscard]] std::int64_t indentation_columns(
    std::int32_t level, const lsp::FormattingOptions& options) {
  return static_cast<std::int64_t>(level) * effective_tab_size(options);
}

[[nodiscard]] std::string indentation_text(const FormatContext& context) {
  return margin_text(indentation_columns(context.indentation, context.options),
                     context.options);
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

[[nodiscard]] std::int32_t column_count(const Range& range) {
  return checked_count(static_cast<std::int64_t>(range.end.character) -
                       range.start.character);
}

[[nodiscard]] std::int32_t line_count(const Range& range) {
  return checked_count(static_cast<std::int64_t>(range.end.line) -
                       range.start.line);
}

// Where a format's edits go, in document order. The rules over one gap follow
// each other, so an edit is held until the next gap settles it.
class EditSink {
 public:
  EditSink(const FormatContext& context,
           const std::optional<RangeLines>& range) noexcept
      : _context(context), _range(range) {}

  // Over one gap, the higher priority wins; on a tie, the rule of a record
  // inside the other's does, or else the later one.
  void push(PendingEdit&& edit) {
    if (_range.has_value() && !_range->keeps(edit.begin, edit.end)) return;
    if (!_held.has_value() || _held->begin != edit.begin ||
        _held->end != edit.end)
      publish();
    else if (_held->priority > edit.priority ||
             (_held->priority == edit.priority &&
              _held->source != edit.source &&
              _context.cst.contains(edit.source, _held->source)))
      return;
    _held = std::move(edit);
  }

  [[nodiscard]] std::vector<TextEdit> take() {
    publish();
    return std::move(_edits);
  }

 private:
  // An edit that changes nothing is dropped.
  void publish() {
    if (!_held.has_value()) return;
    const TextDocument& text = _context.document.textDocument();
    if (_held->newText ==
        text.getText().substr(_held->begin, _held->end - _held->begin))
      return;
    _edits.push_back(TextEdit{
        .range = text.rangeAt(_held->begin, _held->end, _context.token),
        .newText = std::move(_held->newText)});
  }

  const FormatContext& _context;
  const std::optional<RangeLines>& _range;
  std::optional<PendingEdit> _held;
  std::vector<TextEdit> _edits;
};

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
  if (!action.move.has_value()) return nullptr;
  if (action.looserMoves.empty()) return &*action.move;

  const std::int32_t lines = line_count(gap.range());
  const std::int32_t columns = column_count(gap.range());
  const FormattingMove* found = nullptr;
  for (std::size_t at = 0; at <= action.looserMoves.size(); ++at) {
    const FormattingMove& move =
        at == 0 ? *action.move : action.looserMoves[at - 1];
    if (lines > move.lines.value_or(0)) continue;
    // Too few spaces are kept unless the next candidate has more of them.
    if (found != nullptr && !move.characters) break;
    found = &move;
    if (!move.characters || columns <= *move.characters) break;
  }
  return found != nullptr ? found : &action.looserMoves.back();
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
      gap.range().start.line == gap.range().end.line)
    spaces = fit_into_options(spaces, column_count(gap.range()), options);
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

// After a leading comment, a rule adds no break to those already there: it
// never parts the comment from its token.
[[nodiscard]] PendingEdit create_line_edit(
    const TextSpan& gap, bool leading, std::int32_t lines,
    const FormatContext& context, const FormattingActionOptions& options) {
  if (options.allowMore || options.allowLess)
    lines = fit_into_options(lines, line_count(gap.range()), options);
  if (leading) lines = std::max(1, std::min(lines, line_count(gap.range())));
  std::string newText = repeat_newlines(lines, context.newlineStyle);
  newText += indentation_text(context);
  return PendingEdit{
      .begin = gap.begin, .end = gap.end, .newText = std::move(newText)};
}

[[nodiscard]] PendingEdit create_tab_edit(const TextSpan& gap, bool hasPrevious,
                                          const FormatContext& context) {
  const std::int32_t lines =
      std::max(line_count(gap.range()), hasPrevious ? 1 : 0);
  std::string newText = repeat_newlines(lines, context.newlineStyle);
  newText += indentation_text(context);
  return PendingEdit{
      .begin = gap.begin, .end = gap.end, .newText = std::move(newText)};
}

// The margin of the comment at `begin`, when it starts its line. The blanks
// before `from`, the end of the record before it, are that record's.
[[nodiscard]] std::optional<std::string_view> leading_margin(
    std::string_view text, TextOffset from, TextOffset begin) {
  constexpr std::string_view kBreaks = "\r\n";
  if (from > begin) return std::nullopt;
  std::string_view margin = text.substr(from, begin - from);
  if (const auto at = margin.find_last_of(kBreaks); at != margin.npos)
    margin.remove_prefix(at + 1);
  else if (from != 0 && kBreaks.find(text[from - 1]) == kBreaks.npos)
    return std::nullopt;
  if (!whitespace_only(margin)) return std::nullopt;
  return margin;
}

// Appends `text` with the margin of each line after the first moved by `shift`
// columns; a blank line stays empty.
void append_shifted(std::string& out, std::string_view text, std::int64_t shift,
                    const lsp::FormattingOptions& options) {
  while (const auto terminator = find_next_line_terminator(text, 0)) {
    const std::size_t next = terminator->position + terminator->length;
    out.append(text.substr(0, next));
    text.remove_prefix(next);
    const std::int64_t columns = take_margin(text, options) + shift;
    if (!text.empty() && text.front() != '\r' && text.front() != '\n')
      out += margin_text(columns, options);
  }
  out.append(text);
}

// Moves a comment to `level` as a block, in one edit that also writes its
// replacement, if any. Without a margin it follows code and keeps its column;
// only a replacement, whose lines carry none, is then written.
void emit_hidden_edit(NodeId hidden, std::optional<std::string_view> margin,
                      std::int32_t level, std::string_view replacement,
                      const FormatContext& context, EditSink& sink) {
  if (!margin.has_value() && replacement.empty()) return;
  const std::string_view text = context.cst.text();
  const CstNode& node = context.cst[hidden];
  const TextOffset end = outside_crlf(text, node.end);
  const std::int64_t columns = indentation_columns(level, context.options);
  PendingEdit edit{
      .begin = node.begin, .end = end, .newText = {}, .source = hidden};
  if (margin.has_value()) {
    edit.begin -= static_cast<TextOffset>(margin->size());
    edit.newText = margin_text(columns, context.options);
  }
  if (!replacement.empty())
    append_shifted(edit.newText, replacement, columns, context.options);
  else
    append_shifted(edit.newText, text.substr(node.begin, end - node.begin),
                   columns - take_margin(*margin, context.options),
                   context.options);
  sink.push(std::move(edit));
}

// The gap between two records, rewritten. `context.indentation` is mutated by a
// move carrying tabs and the caller restores it: that is how an `indent` on a
// composite record reaches everything inside it. `source` is the record of the
// two that has the rule; `leading` is for a gap that follows a leading comment.
void emit_gap_edits(NodeId previous, NodeId node, NodeId source, bool leading,
                    const FormattingAction& action, FormatContext& context,
                    EditSink& sink) {
  if (previous != kNoNode &&
      context.cst[previous].end > context.cst[node].begin)
    return;

  const TextSpan gap = gap_before(context, previous, node);
  const auto push = [&](PendingEdit&& edit) {
    edit.source = source;
    edit.priority = action.options.priority;
    sink.push(std::move(edit));
  };
  const FormattingMove* move = find_fitting_move(gap, action);
  if (move && move->tabs.has_value())
    context.indentation = checked_count(
        static_cast<std::int64_t>(context.indentation) + *move->tabs);
  const auto text = gap.text->getText().substr(gap.begin, gap.end - gap.begin);
  // Only blanks are rewritten, and never before a token a repair supplied.
  if (!whitespace_only(text) ||
      context.cst[context.cst.subtreeBegin(node)].isRecovered())
    return;
  // A rule with no move, or one whose options keep a gap without a break, keeps
  // the gap, at its priority, against a rule on the gap's other side.
  if (move == nullptr ||
      (move->lines.value_or(0) > 0 && line_count(gap.range()) == 0 &&
       fit_into_options(*move->lines, 0, action.options) == 0)) {
    push(PendingEdit{
        .begin = gap.begin, .end = gap.end, .newText = std::string(text)});
    return;
  }

  if (move->characters.has_value()) {
    // The break ending a line comment must not be replaced by spaces.
    if (previous == kNoNode || !context.cst[previous].isHidden())
      push(create_space_edit(gap, *move->characters, action.options));
  } else if (move->lines.has_value()) {
    push(create_line_edit(gap, leading, *move->lines, context, action.options));
  } else if (move->tabs.has_value()) {
    push(create_tab_edit(gap, previous != kNoNode, context));
  }
}

}  // namespace

std::int32_t take_margin(std::string_view& line,
                         const lsp::FormattingOptions& options,
                         std::int32_t from) {
  const std::int64_t tabSize = effective_tab_size(options);
  std::int64_t columns = from;
  for (; !line.empty() && is_horizontal_whitespace(line.front());
       line.remove_prefix(1))
    columns += line.front() == '\t' ? tabSize - columns % tabSize : 1;
  return checked_count(columns - from);
}

RangeLines::RangeLines(const Cst& cst, const TextDocument& text,
                       const Range& range, const CancellationToken& token) {
  const std::uint32_t lines = text.lineCount(token);
  const auto start = [&](std::uint32_t line) -> std::uint64_t {
    if (line >= lines) return std::uint64_t{text.getText().size()} + 1;
    return text.offsetAt(Position{line, 0}, token);
  };
  _first = start(range.start.line);
  const auto last = lastLine(range);
  _last = start(last);
  _afterLast = start(last + 1);
  NodeId next = cst.leafAfter(static_cast<TextOffset>(_afterLast));
  while (next < cst.size() && cst[next].isHidden()) next = cst.nextLeaf(next);
  _next = next < cst.size() ? cst[next].begin : _afterLast;
  NodeId previous = cst.leafAfter(static_cast<TextOffset>(_first));
  do previous = previous == 0 ? kNoNode : cst.leafBefore(previous);
  while (previous != kNoNode && (cst[previous].isHidden() ||
                                 cst[previous].begin == cst[previous].end));
  _previous = previous == kNoNode ? 0 : cst[previous].end;
}

std::vector<TextEdit> run_formatting(
    const Document& document, const Cst& cst,
    const lsp::FormattingOptions& options,
    const std::optional<RangeLines>& range, FormattingActions& actions,
    cursiv::FunctionRef<void(HiddenNodeFormatter&)> formatHidden,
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

  // A record to visit, or to leave once its content is behind: `outside` is
  // the level in front of it, `inside` the one its content has.
  struct Frame {
    NodeId id;
    bool exit = false;
    std::int32_t outside = 0;
    std::int32_t inside = 0;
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
    push(Frame{.id = past - 1});
  // The node after the one just popped, its children not yet pushed: its next
  // sibling, or the nearest ancestor's -- what an `append` targets.
  const auto next_node = [&]() {
    return pending.empty() ? kNoNode : stack[pending.back()].id;
  };

  // The level an `append` that changes it gives the hidden record after it, for
  // the record's own visit. Of several nested ones, the innermost stays.
  struct PendingAppend {
    NodeId target = kNoNode;
    std::int32_t level = 0;
  };
  PendingAppend pendingAppend;
  // The level of the comments before the next token that have no rule of their
  // own, once one of them needs it.
  std::optional<std::int32_t> commentLevel;
  // Whether a comment that starts its line leads the next token.
  bool led = false;

  const auto level_after = [&](std::int32_t level, const TextSpan& gap,
                               const FormattingAction* action) {
    return checked_count(static_cast<std::int64_t>(level) +
                         tabs_of(gap, action));
  };
  // The level of the token after the comment `id`: the rules in front of it are
  // its own and those of the constructions it opens.
  const auto next_level = [&](NodeId id) {
    std::int32_t level = context.indentation;
    for (const Frame& frame : stack | std::views::reverse) {
      if (frame.exit) {
        level = frame.outside;
      } else if (cst[frame.id].isHidden()) {
        id = frame.id;
      } else {
        const TextSpan gap = gap_before(context, id, frame.id);
        for (NodeId at = frame.id; at != kNoNode;) {
          level = level_after(level, gap,
                              actions.find(at, FormattingMode::Prepend));
          const NodeId parent = std::exchange(at, kNoNode);
          for (const NodeId child : cst.reverseChildren(parent)) at = child;
        }
        break;
      }
    }
    return level;
  };

  EditSink sink(context, range);
  // Runs the `append` of a record whose content is behind, and gives the level
  // of what follows: the one in front of the record, moved by that rule when
  // its target has an inside to carry it.
  const auto close = [&](NodeId id, std::int32_t outside, bool leading) {
    const FormattingAction* const append =
        actions.find(id, FormattingMode::Append);
    const NodeId next = append != nullptr ? next_node() : kNoNode;
    if (next == kNoNode) return outside;
    const std::int32_t before = context.indentation;
    if (cst[next].isHidden()) {
      if (const auto level =
              level_after(before, gap_before(context, id, next), append);
          level != before && pendingAppend.target != next)
        pendingAppend = PendingAppend{.target = next, .level = level};
      return outside;
    }
    emit_gap_edits(id, next, id, leading, *append, context, sink);
    if (cst.childless(next)) return outside;
    return checked_count(static_cast<std::int64_t>(outside) +
                         context.indentation - before);
  };

  NodeId lastLeaf = kNoNode;
  while (!stack.empty()) {
    throwIfCancelled(token);
    const Frame frame = stack.back();
    stack.pop_back();
    const NodeId id = frame.id;
    if (frame.exit) {
      context.indentation = frame.inside;
      context.indentation = close(id, frame.outside, false);
      continue;
    }
    pending.pop_back();

    const std::int32_t outside = context.indentation;
    const bool hidden = cst[id].isHidden();
    // Out of the range's reach, a record only sets the level of what follows.
    const bool reached = !range || range->reaches(cst[id].begin, cst[id].end);
    const FormattingAction* const prepend =
        actions.find(id, FormattingMode::Prepend);

    if (hidden && reached) {
      const TextSpan gap = gap_before(context, lastLeaf, id);
      const auto margin = leading_margin(cst.text(), gap.begin, cst[id].begin);
      led = led || margin.has_value();
      if (pendingAppend.target == id) commentLevel = pendingAppend.level;
      std::int32_t level = context.indentation;
      if (prepend != nullptr) {
        level = level_after(level, gap, prepend);
      } else {
        if (margin.has_value() && !commentLevel.has_value())
          commentLevel = next_level(id);
        level = commentLevel.value_or(level);
      }
      HiddenNodeFormatter comment(cst, id, options, context.newlineStyle);
      formatHidden(comment);
      emit_hidden_edit(id, margin, level, comment.replacement(), context, sink);
    }

    // A level is set on the record and travels down its subtree; a childless
    // record has no inside to carry it.
    if (prepend != nullptr && !hidden) {
      emit_gap_edits(lastLeaf, id, id, led, *prepend, context, sink);
      if (cst.childless(id)) context.indentation = outside;
    }

    if (const bool leaf = cst.childless(id); leaf || !reached) {
      lastLeaf = leaf ? id : cst.leafBefore(id);
      context.indentation = close(id, outside, hidden && led);
      if (!hidden) {
        commentLevel.reset();
        led = false;
      }
      continue;
    }

    push(Frame{.id = id,
               .exit = true,
               .outside = outside,
               .inside = context.indentation});
    // `reverseChildren` yields the last child first, so pushing in that order
    // pops them back in document order.
    for (const NodeId child : cst.reverseChildren(id)) push(Frame{.id = child});
  }
  return sink.take();
}

}  // namespace cursiv::detail
