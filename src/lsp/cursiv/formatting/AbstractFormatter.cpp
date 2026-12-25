#include "cursiv/formatting/AbstractFormatter.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/formatting/FormattingEngine.hpp"
#include "cursiv/formatting/LineTerminator.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace {

[[nodiscard]] std::string_view trim_end(std::string_view text) noexcept {
  while (!text.empty() && detail::is_horizontal_whitespace(text.back()))
    text.remove_suffix(1);
  return text;
}

}  // namespace

std::vector<TextEdit> AbstractFormatter::formatDocument(
    const Document& document, const lsp::DocumentFormattingParams& params,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  // The tape of a repaired parse describes text the author did not write.
  if (document.parseRecovered()) return {};
  return doDocumentFormat(document, params.options, std::nullopt, token);
}

std::vector<TextEdit> AbstractFormatter::formatDocumentRange(
    const Document& document, const lsp::DocumentRangeFormattingParams& params,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!isFormatRangeErrorFree(document, params.range, token)) return {};
  return doDocumentFormat(document, params.options, params.range, token);
}

std::vector<TextEdit> AbstractFormatter::formatDocumentOnType(
    const Document& document, const lsp::DocumentOnTypeFormattingParams& params,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  // From the start of the caret's line to the caret. Edits are kept by line,
  // as for a selection, so the whole line is formatted, text past the caret
  // included.
  Range range{};
  range.start.line = params.position.line;
  range.start.character = 0;
  range.end = params.position;
  if (!isFormatRangeErrorFree(document, range, token)) return {};
  return doDocumentFormat(document, params.options, range, token);
}

bool AbstractFormatter::isFormatRangeErrorFree(
    const Document& document, const Range& range,
    const CancellationToken& token) const {
  const auto last = detail::RangeLines::lastLine(range);
  return std::ranges::none_of(
      document.parseResult.diagnostics, [&](const auto& d) {
        return d.isSyntax() &&
               document.textDocument().positionAt(d.begin, token).line <= last;
      });
}

void AbstractFormatter::format(FormattingBuilder& builder,
                               const AstNode* node) const {
  if (node == nullptr || node->type == nullptr) return;
  const auto it = _formatters.find(node->type);
  if (it == _formatters.end()) return;
  it->second(*this, builder, node);
}

void AbstractFormatter::formatHidden(HiddenNodeFormatter& hidden) const {
  const auto it = _hiddenFormatters.find(hidden.ruleName());
  if (it == _hiddenFormatters.end()) return;
  it->second(*this, hidden);
}

std::vector<TextEdit> AbstractFormatter::doDocumentFormat(
    const Document& document, const lsp::FormattingOptions& options,
    const std::optional<Range>& range, const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!document.hasAst()) return {};
  const ParseResult& parsed = document.parseResult;
  const Cst& cst = parsed.cst();
  if (!cst.hasEntry()) return {};

  detail::FormattingActions actions(cst.size(), token);
  const AstReflection& reflection = *services.astReflection;
  if (cst.grammar() == nullptr) return {};
  FormattingBuilder builder(document, actions);

  // Root first, each node before its descendants, so an inner construction's
  // rule wins a tie on a shared boundary. The root is always formatted; a
  // subtree that cannot shape the range is not entered.
  std::optional<detail::RangeLines> lines;
  if (range.has_value())
    lines.emplace(cst, document.textDocument(), *range, token);
  std::vector<const AstNode*> pending{parsed.value};
  std::vector<const AstNode*> children;
  while (!pending.empty()) {
    throwIfCancelled(token);
    const AstNode* const node = pending.back();
    pending.pop_back();
    if (node == nullptr) continue;
    const NodeId id = node->cstNodeId;
    const bool placed = id != kNoNode && id < cst.size();
    if (placed && lines.has_value() && node != parsed.value &&
        !lines->reaches(cst[id].begin, cst[id].end))
      continue;
    if (placed) format(builder, node);
    children.clear();
    reflection.visitProperties(
        *node, [&](std::string_view, std::uint32_t, const AstNode& child) {
          throwIfCancelled(token);
          children.push_back(&child);
        });
    pending.insert(pending.end(), children.rbegin(), children.rend());
  }

  return detail::run_formatting(
      document, cst, options, lines, actions,
      [&](HiddenNodeFormatter& hidden) { formatHidden(hidden); }, token);
}

FormattingAction AbstractFormatter::fitAll(
    std::initializer_list<const FormattingAction*> actions) {
  std::vector<FormattingMove> moves;
  for (const FormattingAction* const action : actions) {
    if (action->move.has_value()) moves.push_back(*action->move);
    moves.insert(moves.end(), action->looserMoves.begin(),
                 action->looserMoves.end());
  }
  if (moves.empty()) return keep;
  // Lines dominate, then indentation, then inline spacing.
  std::ranges::sort(moves, {}, [](const FormattingMove& move) {
    return std::array{move.lines.value_or(0), move.tabs.value_or(0),
                      move.characters.value_or(0)};
  });
  const FormattingMove tightest = moves.front();
  moves.erase(moves.begin());
  return {.move = tightest, .looserMoves = std::move(moves)};
}

FormattingAction AbstractFormatter::spaces(std::int32_t count,
                                           FormattingActionOptions options) {
  return {.options = options, .move = FormattingMove{.characters = count}};
}

FormattingAction AbstractFormatter::newLines(std::int32_t count,
                                             FormattingActionOptions options) {
  return {.options = options, .move = FormattingMove{.lines = count}};
}

void AbstractFormatter::formatBlock(FormattingRegion open,
                                    FormattingRegion close,
                                    FormattingRegion content,
                                    const FormattingAction& contentIndent) {
  if (open.empty() || close.empty()) return;
  open.prepend(oneSpace);
  // An empty block `{}` stays on one line.
  const FormattingAction& inside = content.empty() ? noSpace : newLine;
  open.append(inside);
  close.prepend(inside);
  content.prepend(contentIndent);
}

void AbstractFormatter::formatSeparatedList(FormattingRegion separators) {
  separators.prepend(noSpace).append(oneSpace);
}

std::string AbstractFormatter::formatLineComment(
    const HiddenNodeFormatter& comment, std::string_view start) {
  std::string_view body = comment.text();
  if (!body.starts_with(start)) return {};
  // A comment over several lines has another shape.
  if (const auto terminator = detail::find_next_line_terminator(body, 0);
      terminator.has_value() &&
      terminator->position + terminator->length < body.size())
    return {};
  body = trim_end(body.substr(start.size()));
  std::string result(start);
  // A marker written longer, such as `///`, is not split.
  if (!body.empty() && !detail::is_horizontal_whitespace(body.front()) &&
      !start.ends_with(body.front()))
    result.push_back(' ');
  result += body;
  return result;
}

std::string AbstractFormatter::formatMultilineComment(
    const HiddenNodeFormatter& comment,
    const MultilineCommentFormatOptions& options) {
  std::string_view body = comment.text();
  if (body.size() < options.start.size() + options.end.size() ||
      !body.starts_with(options.start) || !body.ends_with(options.end))
    return {};
  body.remove_prefix(options.start.size());
  body.remove_suffix(options.end.size());
  // A marker written longer is a banner.
  if (body.starts_with(options.start.back()) ||
      body.ends_with(options.end.front()))
    return {};

  const std::string_view newLineStart = trim_end(options.newLineStart);
  const std::string_view margin = newLineStart.substr(
      0, std::min(newLineStart.find_first_not_of(" \t"), newLineStart.size()));
  const std::string_view prefix = newLineStart.substr(margin.size());
  // A prefix written longer is text.
  const auto startsWithPrefix = [&](std::string_view text) {
    return !prefix.empty() && text.starts_with(prefix) &&
           !text.substr(prefix.size()).starts_with(prefix.back());
  };

  // The line of the opening marker, those with the prefix and those without
  // each drop the indentation their own lines share.
  enum Kind : std::uint8_t { Opening, Prefixed, Bare };
  struct Line {
    std::string_view text;
    Kind kind;
    std::int32_t indentation;
  };
  std::array<std::int32_t, 3> shared;
  shared.fill(std::numeric_limits<std::int32_t>::max());
  std::vector<Line> lines;
  // Whether the comment uses the prefix: its first line of text after the
  // opening marker tells.
  std::optional<bool> prefixed;
  bool oneLine = true;
  for (Kind kind = Opening;; kind = Bare) {
    const auto terminator = detail::find_next_line_terminator(body, 0);
    std::string_view text = body.substr(
        0, terminator.has_value() ? terminator->position : body.size());
    std::int32_t indentation = detail::take_margin(text, comment.options());
    if (kind == Bare && !text.empty() && !prefixed.has_value())
      prefixed = startsWithPrefix(text);
    if (kind == Bare && prefixed.value_or(false) && startsWithPrefix(text)) {
      kind = Prefixed;
      text.remove_prefix(prefix.size());
      const auto column =
          indentation + static_cast<std::int32_t>(prefix.size());
      // Text glued to the prefix is one space short of the others.
      indentation =
          std::max(detail::take_margin(text, comment.options(), column), 1);
    }
    text = trim_end(text);
    if (!text.empty()) shared[kind] = std::min(shared[kind], indentation);
    if (!text.empty() || !lines.empty())
      lines.push_back({.text = text, .kind = kind, .indentation = indentation});
    if (!terminator.has_value()) break;
    oneLine = false;
    body.remove_prefix(terminator->position + terminator->length);
  }
  while (!lines.empty() && lines.back().text.empty()) lines.pop_back();

  std::string result = options.start;
  if (oneLine || lines.empty()) {
    result.push_back(' ');
    if (!lines.empty()) result.append(lines.front().text).push_back(' ');
    return result += options.end;
  }
  for (const Line& line : lines) {
    result += comment.newlineStyle();
    if (line.text.empty()) {
      result += newLineStart;
      continue;
    }
    result += options.newLineStart;
    if (options.newLineStart.size() == newLineStart.size() && !prefix.empty())
      result.push_back(' ');
    result.append(
        static_cast<std::size_t>(line.indentation - shared[line.kind]), ' ');
    result += line.text;
  }
  result += comment.newlineStyle();
  result += margin;
  return result += options.end;
}

}  // namespace cursiv
