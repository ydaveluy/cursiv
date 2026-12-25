
#include "cursiv/ReplacedIndices.hpp"

#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;

using Pairs = std::vector<std::pair<cursiv::TextOffset, cursiv::TextOffset>>;

void the_markers_become_offsets() {
  struct Case {
    std::string_view text, output;
    std::vector<cursiv::TextOffset> indices;
    Pairs ranges;
  };
  const Case cases[] = {
      {"a<|>b<|cd|>e", "abcde", {1}, {{2, 4}}},
      // A caret outranks a range at one place.
      {"<|ab<|>cd|>", "abcd", {2}, {{0, 4}}},
      // Nested ranges are sorted by where they open.
      {"<|a<|b|>c|>", "abc", {}, {{0, 3}, {1, 2}}},
      // The text on each side of a marker never joins into another marker.
      {"a<<|>|b", "a<|b", {2}, {}},
      {"x<|y<<|>|>z", "xy<z", {3}, {{1, 3}}},
      // These markers have no names.
      {"<|name: String|>", "name: String", {}, {{0, 12}}},
  };
  for (const Case& c : cases) {
    const auto marked = ct::replaceIndices({.text = std::string(c.text)});
    CHECK(marked.output == c.output);
    CHECK(marked.indices == c.indices);
    CHECK(marked.ranges == c.ranges);
  }

  // A text that spells `<|>` needs other markers, or none.
  const auto custom = ct::replaceIndices({.text = "x[!]<|y",
                                          .markers = {.rangeStart = {},
                                                      .rangeEnd = {},
                                                      .indexStart = "[!",
                                                      .indexEnd = "]"}});
  CHECK(custom.output == "x<|y" && custom.indices.size() == 1);

  CHECK(!passes([] { (void)ct::replaceIndices({.text = "ab|>c"}); }));
  CHECK(!passes([] { (void)ct::replaceIndices({.text = "a<|b<|c|>"}); }));

  // Each spelling is looked for past the last one, once: the reader costs the
  // length of the text.
  std::string many;
  for (unsigned i = 0; i < 100000; ++i) many += "<|x|>";
  const auto begin = std::chrono::steady_clock::now();
  CHECK(ct::replaceIndices({.text = many}).ranges.size() == 100000);
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2));
}

void a_named_marker_leaves_its_text_whole() {
  struct Marker {
    std::string_view label;
    cursiv::TextOffset begin, end;
    bool caret = false;
  };
  struct Case {
    std::string_view text, output;
    std::vector<Marker> markers;
    ct::MarkerSyntax syntax{};
  };
  const Case cases[] = {
      {"a <|at>b <|r:c|>", "a b c", {{"at", 2, 2, true}, {"r", 4, 5}}},
      // The text of a range may hold the characters of a caret.
      {"<|cond:a > b|>;", "a > b;", {{"cond", 0, 5}}},
      {"<|t:List<int>|> x", "List<int> x", {{"t", 0, 9}}},
      {"<|f:a -> <|at>b|>", "a -> b", {{"at", 5, 5, true}, {"f", 0, 6}}},
      {"<|out:a<|in:b|>c|>", "abc", {{"in", 1, 2}, {"out", 0, 3}}},
      // A range without a name is labelled by its text.
      {"<a> <|::=|> b", "<a> ::= b", {{"::=", 4, 7}}},
      {"[a=é][[p]][b]",
       "éb",
       {{"a", 0, 2}, {"p", 2, 2, true}, {"b", 2, 3}},
       {.rangeStart = "[",
        .rangeEnd = "]",
        .indexStart = "[[",
        .indexEnd = "]]",
        .delimiter = "="}},
  };
  for (const Case& c : cases) {
    std::vector<ct::NamedMarker> found;
    CHECK(ct::extractMarkers(c.text, found, c.syntax) == c.output);
    CHECK(std::ranges::equal(
        found, c.markers, [](const ct::NamedMarker& a, const Marker& b) {
          return a.label == b.label && a.range.begin == b.begin &&
                 a.range.end == b.end && a.caret == b.caret;
        }));
  }
  std::vector<ct::NamedMarker> found;
  CHECK(!passes([&] { (void)ct::extractMarkers("<|a:b", found); }));
  CHECK(!passes([&] { (void)ct::extractMarkers("a|>", found); }));
}

}  // namespace

int main() {
  the_markers_become_offsets();
  a_named_marker_leaves_its_text_whole();
  return cursiv::test::report("ReplacedIndices_test");
}
