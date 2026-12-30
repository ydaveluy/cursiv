
#include "cursiv/completion/DefaultFuzzyMatcher.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedCompletion.hpp"

namespace {

void a_query_anchors_on_a_word_boundary() {
  const cursiv::DefaultFuzzyMatcher matcher;

  CHECK(matcher.match("grammar", "Grammar"));    // whole, case folded
  CHECK(matcher.match("gr", "Grammar"));         // prefix
  CHECK(matcher.match("gmr", "Grammar"));        // subsequence from the start
  CHECK(matcher.match("GK", "GrammarKeyword"));  // camel case
  CHECK(matcher.match("dsp", "documentSymbolProvider"));
  CHECK(matcher.match("", "Grammar"));  // nothing typed answers all

  // `r`, `a`, `m` appear in order in `Grammar`, but none starts a word: a plain
  // subsequence match would let almost any query match almost any candidate.
  CHECK(!matcher.match("ram", "Grammar"));
  CHECK(!matcher.match("xyz", "Grammar"));
}

// The sooner a name is done with the query the nearer it is, then the shorter.
void a_distance_tells_how_near_a_name_is() {
  const cursiv::DefaultFuzzyMatcher matcher;
  CHECK(matcher.match("item", "Item") == 0);
  CHECK(matcher.match("", "Grammar") == 0);
  std::optional<std::uint64_t> nearer = 0;
  for (const std::string_view name : {"Items", "ItemList", "I_tem", "MyItem",
                                      "MyItemList", "InternalTemplate"}) {
    const auto distance = matcher.match("item", name);
    CHECK(distance > nearer);
    nearer = distance;
  }
}

void a_separator_opens_a_word() {
  const cursiv::DefaultFuzzyMatcher matcher;
  CHECK(matcher.match("sp", "symbol_provider"));
  CHECK(matcher.match("p", "symbol_provider"));
  CHECK(!matcher.match("rov", "symbol_provider"));
  CHECK(matcher.match("invoice", "shop.orders.Invoice"));
  CHECK(matcher.match("orders", "shop::orders"));
  CHECK(matcher.match("name", "first-name"));
  CHECK(!matcher.match("rders", "shop.orders"));
  // A repeated separator is one.
  CHECK(!matcher.match(":", "shop::orders"));
  // A simple name is nearer than a qualified one.
  CHECK(matcher.match("invoice", "Invoice") <
        matcher.match("invoice", "shop.Invoice"));
}

void unicode_characters_are_not_matched_in_separate_byte_fragments() {
  const cursiv::DefaultFuzzyMatcher matcher;
  CHECK(matcher.match("é", "éclair"));
  CHECK(matcher.match("é", "nom_éclair"));
  CHECK(!matcher.match("é", "Ã©"));
  CHECK(!matcher.match("é", "nom_Ã©"));
  CHECK(!matcher.match("😀", "😁À"));
  CHECK(matcher.match("😀", "😀"));
  CHECK(!matcher.match("😀", "\U0001F601\U0001FA00"));
  CHECK(!matcher.match("aA", "aŁ"));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_query_anchors_on_a_word_boundary();
  a_distance_tells_how_near_a_name_is();
  a_separator_opens_a_word();
  unicode_characters_are_not_matched_in_separate_byte_fragments();
  return cursiv::test::report("DefaultFuzzyMatcher_test");
}
