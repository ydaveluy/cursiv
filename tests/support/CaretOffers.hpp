// What a caret is offered: each terminal by its one spelling, or else by its
// name, sorted.
#pragma once

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"

namespace caret_offers {

using Offers = std::vector<std::string>;

inline Offers offered(const cursiv::Parser& parser, std::string_view source,
                      cursiv::TextOffset at, cursiv::TextOffset length = 0) {
  const cursiv::ParseResult parsed = parser.parse(source, cursiv::kNoCancel);
  std::vector<cursiv::NextFeature> next;
  parser.nextFeaturesAt(parsed.cst(), at, at + length, next, cursiv::kNoCancel);
  Offers out;
  for (const cursiv::NextFeature& f : next) {
    const auto spellings = parser.getGrammar().terminalSpellings(f.feature);
    out.emplace_back(spellings.size() == 1
                         ? spellings.front()
                         : parser.getGrammar().terminalName(f.feature));
  }
  std::ranges::sort(out);
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

// The same at the `<|>` of a text, or in place of what `<|` and `|>` enclose.
inline Offers offered(const cursiv::Parser& parser, std::string_view marked) {
  const auto text = cursiv::test::replaceIndices({.text = std::string(marked)});
  if (text.ranges.empty())
    return offered(parser, text.output, text.singleCaret());
  const auto [begin, end] = text.ranges.front();
  return offered(parser, text.output, begin, end - begin);
}

inline void check_offers(const cursiv::Parser& parser, std::string_view marked,
                         const Offers& expected) {
  const Offers got = offered(parser, marked);
  if (got != expected) {
    std::printf("  %.*s\n    offers", static_cast<int>(marked.size()),
                marked.data());
    for (const std::string& offer : got) std::printf(" [%s]", offer.c_str());
    std::printf("\n");
  }
  CHECK(got == expected);
}

}  // namespace caret_offers
