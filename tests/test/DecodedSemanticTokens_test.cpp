

#include "cursiv/DecodedSemanticTokens.hpp"

#include "cursiv/Check.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void a_reference_is_coloured_as_one() {
  World world;
  const ct::DecodedSemanticTokensWithRanges highlighted =
      ct::highlightHelper(world.language, {.text = "datatype String\n"
                                                   "entity Person {\n"
                                                   "  name: <|String|>\n"
                                                   "}\n"});
  CHECK(!highlighted.tokens.empty());
  CHECK(highlighted.ranges.size() == 1);
  CHECK(passes([&] {
    ct::expectSemanticToken(highlighted, {.tokenType = "variable"});
  }));

  // ...and not a keyword: the check can fail.
  CHECK(!passes(
      [&] { ct::expectSemanticToken(highlighted, {.tokenType = "keyword"}); }));
}

// The markers are the caller's choice where the text needs the usual ones.
void a_coloured_text_can_hold_the_usual_markers() {
  World world;
  ct::expectSemanticToken(
      ct::highlightHelper(
          world.language,
          {.text = "/* <|> |> */ «datatype» String\n",
           .markers = {.rangeStart = "«", .rangeEnd = "»", .indexStart = {}}}),
      {.tokenType = "keyword"});
}

void a_marked_token_is_checked() {
  World world;
  auto tokens = ct::highlightHelper(
      world.language, {.text = "datatype String\n"
                               "entity É { y: <|String|> z: <|String|> }\n"});
  for (const unsigned modifiers : {0U, 7U})
    CHECK(passes([&] {
            ct::expectSemanticToken(
                tokens, {.tokenType = "variable", .tokenModifiers = modifiers});
          }) == (modifiers == 0));
  tokens.ranges.back().second++;
  CHECK(!passes([&] {
    ct::expectSemanticToken(tokens, {.rangeIndex = 1, .tokenType = "variable"});
  }));
}

}  // namespace

int main() {
  a_marked_token_is_checked();
  a_reference_is_coloured_as_one();
  a_coloured_text_can_hold_the_usual_markers();
  return cursiv::test::report("DecodedSemanticTokens_test");
}
