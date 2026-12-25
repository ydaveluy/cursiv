// The markers taken back out of an expectation's text, and where they were --
// the offsets are into the text the parser is then handed, markers gone. A
// range end with no open range, or a range left open, fails the expectation.
#pragma once

#include <cstddef>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/text/TextOffset.hpp"
#include "cursiv/text/TextRange.hpp"

namespace cursiv::test {

struct ExpectedBase;

// How a text spells its markers. An empty spelling marks nothing, so a text
// that needs `<|` or `|>` for itself can turn the ranges off.
struct MarkerSyntax {
  std::string_view rangeStart = "<|", rangeEnd = "|>";
  std::string_view indexStart = "<|", indexEnd = ">", delimiter = ":";
};

struct ReplacedIndices {
  std::string output;
  std::vector<TextOffset> indices;
  // Sorted by start, so a pair opened inside another comes after it; pairs
  // that open at one offset keep the order they close in, innermost first.
  std::vector<std::pair<TextOffset, TextOffset>> ranges;

  [[nodiscard]] TextOffset singleCaret() const;
};

[[nodiscard]] ReplacedIndices replaceIndices(
    const ExpectedBase& base,
    const std::source_location& at = std::source_location::current());

struct NamedMarker {
  std::string label;
  TextRange range{};
  bool caret = false;
};

// Reads named markers too: a caret is `<|name>`, a range `<|name:`...`|>`. A
// name is a word of letters, digits and `_`. A range without a name is labelled
// by the text it covers. The markers come in the order they close.
[[nodiscard]] std::string extractMarkers(
    std::string_view text, std::vector<NamedMarker>& markers,
    const MarkerSyntax& syntax = {},
    const std::source_location& at = std::source_location::current());

namespace detail {

// Marker `index` of a text, counted from 0. A text with fewer markers fails
// the expectation, saying which marker was asked for and how many there are,
// and answers null.
[[nodiscard]] const TextOffset* markerAt(const std::vector<TextOffset>& indices,
                                         std::size_t index,
                                         const std::source_location& at);
[[nodiscard]] const std::pair<TextOffset, TextOffset>* markerAt(
    const std::vector<std::pair<TextOffset, TextOffset>>& ranges,
    std::size_t index, const std::source_location& at);

}  // namespace detail

}  // namespace cursiv::test
