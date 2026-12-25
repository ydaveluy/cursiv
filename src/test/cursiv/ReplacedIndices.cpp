#include "cursiv/ReplacedIndices.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/text/TextOffset.hpp"

namespace cursiv::test {

namespace {

constexpr std::string_view kUnpaired =
    "the expectation's range markers do not pair";

// `kind` names one marker: "index marker" or "range".
template <class Marker>
const Marker* marker(const std::vector<Marker>& markers, std::size_t index,
                     std::string_view kind, const std::source_location& at) {
  if (index < markers.size()) return &markers[index];
  expectedFunction(std::to_string(markers.size()) + " " + std::string(kind) +
                       (markers.size() == 1 ? "" : "s"),
                   std::string(kind) + " " + std::to_string(index),
                   "the expectation's text has no such marker (they count "
                   "from 0)",
                   at);
  return nullptr;
}

// Caches a spelling's next place while the cursor moves forward.
struct Spelling {
  std::string_view text;
  std::size_t next = 0;
  std::size_t find(std::string_view input, std::size_t from) {
    if (text.empty()) return std::string_view::npos;
    if (next < from || next == 0) next = input.find(text, from);
    return next;
  }
};

bool in_name(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

// One pass over the text as written, the output built as it goes: the text on
// each side of a marker never joins into a marker of its own. The markers come
// in the order they close.
std::string read_markers(std::string_view text, const MarkerSyntax& syntax,
                         bool named, std::vector<NamedMarker>& markers,
                         const std::source_location& at) {
  Spelling index{syntax.indexStart};
  Spelling open{syntax.rangeStart};
  Spelling close{syntax.rangeEnd};
  std::vector<NamedMarker> opened;
  std::string output;
  std::size_t from = 0;
  while (true) {
    const std::size_t indexAt = index.find(text, from);
    const std::size_t openAt = open.find(text, from);
    const std::size_t closeAt = close.find(text, from);
    const std::size_t next = std::min({indexAt, openAt, closeAt});
    if (next == std::string_view::npos) break;
    output.append(text.substr(from, next - from));
    const auto here = static_cast<TextOffset>(output.size());

    // The name between `start` and `end`, read when both are there.
    const auto name =
        [&](std::string_view start,
            std::string_view end) -> std::optional<std::string_view> {
      const std::size_t first = next + start.size();
      std::size_t last = first;
      while (named && last < text.size() && in_name(text[last])) ++last;
      if (!text.substr(last).starts_with(end)) return std::nullopt;
      from = last + end.size();
      return text.substr(first, last - first);
    };

    // A caret outranks a range at one place: `<|>` opens with `<|`.
    if (indexAt == next) {
      if (const auto label = name(syntax.indexStart, syntax.indexEnd)) {
        markers.push_back({std::string(*label), {here, here}, true});
        continue;
      }
    }
    if (openAt == next) {
      const auto label = name(syntax.rangeStart, syntax.delimiter);
      if (!label || label->empty()) from = next + syntax.rangeStart.size();
      opened.push_back({std::string(label.value_or("")), {here, here}, false});
    } else if (closeAt == next) {
      from = next + syntax.rangeEnd.size();
      if (opened.empty()) {
        expectedFunction("an unopened '" + std::string(syntax.rangeEnd) +
                             "' at offset " + std::to_string(here),
                         "balanced range markers", kUnpaired, at);
        continue;
      }
      NamedMarker& range = markers.emplace_back(std::move(opened.back()));
      opened.pop_back();
      range.range.end = here;
      if (named && range.label.empty())
        range.label = output.substr(range.range.begin);
    } else {
      output += syntax.indexStart;
      from = next + syntax.indexStart.size();
    }
  }
  output.append(text.substr(from));
  if (!opened.empty())
    expectedFunction("an unclosed '" + std::string(syntax.rangeStart) +
                         "' at offset " +
                         std::to_string(opened.back().range.begin),
                     "balanced range markers", kUnpaired, at);
  return output;
}

}  // namespace

TextOffset ReplacedIndices::singleCaret() const {
  if (indices.size() != 1)
    throw ExpectationError("expected one caret marker, found " +
                           std::to_string(indices.size()));
  return indices.front();
}

ReplacedIndices replaceIndices(const ExpectedBase& base,
                               const std::source_location& at) {
  ReplacedIndices replaced;
  std::vector<NamedMarker> markers;
  replaced.output = read_markers(base.text, base.markers, false, markers, at);
  for (const NamedMarker& marker : markers) {
    if (marker.caret)
      replaced.indices.push_back(marker.range.begin);
    else
      replaced.ranges.emplace_back(marker.range.begin, marker.range.end);
  }
  std::ranges::stable_sort(replaced.ranges, {},
                           &std::pair<TextOffset, TextOffset>::first);
  return replaced;
}

std::string extractMarkers(std::string_view text,
                           std::vector<NamedMarker>& markers,
                           const MarkerSyntax& syntax,
                           const std::source_location& at) {
  markers.clear();
  return read_markers(text, syntax, true, markers, at);
}

const TextOffset* detail::markerAt(const std::vector<TextOffset>& indices,
                                   std::size_t index,
                                   const std::source_location& at) {
  return marker(indices, index, "index marker", at);
}

const std::pair<TextOffset, TextOffset>* detail::markerAt(
    const std::vector<std::pair<TextOffset, TextOffset>>& ranges,
    std::size_t index, const std::source_location& at) {
  return marker(ranges, index, "range", at);
}

}  // namespace cursiv::test
