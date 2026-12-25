#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "cursiv/formatting/FormattingAction.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/Document.hpp"

// The engine: rules in, minimal edits out. It knows the CST and the document,
// never a grammar.

namespace cursiv::detail {

// Takes the blanks `line` starts with off it and gives their width in columns;
// `from` is the column `line` starts at.
[[nodiscard]] std::int32_t take_margin(std::string_view& line,
                                       const lsp::FormattingOptions& options,
                                       std::int32_t from = 0);

// The lines of a range format, held as the offsets where they start: a test on
// lines compares offsets and converts no span to a position.
class RangeLines {
 public:
  RangeLines(const Cst& cst, const TextDocument& text, const Range& range,
             const CancellationToken& token);

  [[nodiscard]] static std::uint32_t lastLine(const Range& range) {
    return range.end.character == 0 && range.end.line > range.start.line
               ? range.end.line - 1
               : range.end.line;
  }

  // Whether the rules of a record over `[begin, end]` can shape the range: it
  // does not end before the last token in front of the range, and has a line
  // there or opens with the first token after it.
  [[nodiscard]] bool reaches(TextOffset begin, TextOffset end) const noexcept {
    return end >= _previous && (begin < _afterLast || begin == _next);
  }

  // Whether a range format keeps an edit over `[begin, end]`, by lines: it
  // holds the range's lines, lies within them, or runs from inside them past
  // their end. An edit that only covers the start of the range is left out.
  [[nodiscard]] bool keeps(TextOffset begin, TextOffset end) const noexcept {
    return begin < _afterLast && (begin >= _first || end >= _last);
  }

 private:
  // Line starts, or past the text for a line it does not have.
  std::uint64_t _first;
  std::uint64_t _last;
  std::uint64_t _afterLast;
  // Where the last token before the range ends, 0 without one, and the first
  // after it starts.
  std::uint64_t _previous;
  std::uint64_t _next;
};

// Runs the walk and makes the edits. `formatHidden` may give each hidden record
// a replacement text.
[[nodiscard]] std::vector<TextEdit> run_formatting(
    const Document& document, const Cst& cst,
    const lsp::FormattingOptions& options,
    const std::optional<RangeLines>& range, FormattingActions& actions,
    cursiv::FunctionRef<void(HiddenNodeFormatter&)> formatHidden,
    const CancellationToken& token);

}  // namespace cursiv::detail
