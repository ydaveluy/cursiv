// The same spelling rules apply across word boundaries and partial tails.

#include "cursiv/utils/CaseFold.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/workspace/NameQuery.hpp"
#include "support/Slowdown.hpp"

namespace {

// At every length and every byte, a case change keeps the name and any other
// change loses it.
void every_byte_is_compared_folded() {
  using cursiv::detail::name_match;
  using cursiv::detail::NameMatch;
  CHECK(name_match({}, {}) == NameMatch::Exact);
  for (std::size_t size = 1; size <= 24; ++size) {
    std::string name;
    for (std::size_t i = 0; i < size; ++i)
      name += static_cast<char>('a' + static_cast<char>(i % 26));
    const cursiv::NameQuery exact{name, true};
    CHECK(exact.matches(std::string(name)));
    CHECK(!exact.matches(name.substr(1)));
    for (std::size_t at = 0; at < size; ++at) {
      std::string upper = name;
      upper[at] = static_cast<char>(upper[at] - 'a' + 'A');
      CHECK(!exact.matches(upper));
      CHECK(cursiv::foldedEqual(name, upper));
      CHECK(name_match(name, upper) == NameMatch::Folded);
      CHECK(name_match(name, std::string(name)) == NameMatch::Exact);
      CHECK(cursiv::foldedHash(name) == cursiv::foldedHash(upper));
      std::string other = name;
      other[at] = '_';
      CHECK(!cursiv::foldedEqual(name, other));
      CHECK(!cursiv::foldedEqual(other, upper));
    }
  }
}

// Beyond ASCII, a letter matches each of its cases as long in UTF-8, and
// nothing else.
void every_case_of_a_letter_is_one_name() {
  const auto same = [](std::string_view a, std::string_view b) {
    const cursiv::NameQuery exact{a, true};
    CHECK(exact.matches(b) == (a == b));
    CHECK(cursiv::foldedEqual(a, b));
    CHECK(cursiv::foldedEqual(b, a));
    CHECK(cursiv::foldedHash(a) == cursiv::foldedHash(b));
  };
  const auto apart = [](std::string_view a, std::string_view b) {
    CHECK(!cursiv::foldedEqual(a, b));
    CHECK(!cursiv::foldedEqual(b, a));
  };
  same("École", "éCOLE");
  same("abcdefgΣ1234567z", "ABCDEFGς1234567Z");
  same("aaaaaaaAabcdefghΣ", "AAAAAAAaABCDEFGHς");
  apart("abcdefgh@ABCDEFG", "ABCDEFGH`abcdefg");
  apart("abcdefgh[ABCDEFG", "ABCDEFGH{abcdefg");
  same("ΣΟΦΊΑ", "σοφία");
  same("ΤΈΛΟΣ", "τέλοσ");  // a final sigma is a sigma
  // Cases starting on different bytes, past the first eight.
  same("ΣΣΣΣΣxyz", "σσσσςXYZ");
  same("abcdefghΣ", "ABCDEFGHς");
  same("\U00010400\U00010401abc", "\U00010428\U00010429ABC");
  same(
      "\xff\xfe"
      "A",
      "\xff\xfe"
      "a");  // bytes that are no letter stay
  apart("abcdefgxΣ", "ABCDEFGHς");
  apart("STRASSE", "straße");  // one letter never matches two
  // Cases of another length in UTF-8 match only themselves.
  apart("Straße", "STRAẞE");
  apart("Ωmega", "\u2126MEGA");    // the Ohm sign
  apart("\u212Aelvin", "kelvin");  // the Kelvin sign
  apart("cla\u017F\u017F", "class");
  apart("\u023A\u023Axyz", "\u2C65\u2C65XYZ");
  apart("İstanbul", "istanbul");
  apart("ı", "i");
  apart("e\u0301", "é");  // no normalization
  apart(
      "\xff"
      "A",
      "\xfe"
      "a");
}

// A scalar's other cases are every other scalar that folds as it does: the
// one it folds to first.
void other_cases_are_every_scalar_folding_alike() {
  using cursiv::detail::fold_scalar;
  std::unordered_map<char32_t, std::vector<char32_t>> folding_to;
  for (char32_t x = 0; x <= 0x10FFFF; ++x)
    if (fold_scalar(x) != x) folding_to[fold_scalar(x)].push_back(x);
  std::size_t wrong = 0;
  std::vector<char32_t> want;
  std::vector<char32_t> got;
  for (char32_t cp = 0; cp <= 0x10FFFF; ++cp) {
    if (cp >= 0xD800 && cp <= 0xDFFF) continue;
    const char32_t to = fold_scalar(cp);
    want.clear();
    if (to != cp) want.push_back(to);
    if (const auto it = folding_to.find(to); it != folding_to.end())
      for (const char32_t x : it->second)
        if (x != cp) want.push_back(x);
    got.clear();
    cursiv::detail::for_each_other_case(
        cp, [&got](char32_t other) { got.push_back(other); });
    std::ranges::sort(got | std::views::drop(to != cp ? 1 : 0));
    if (got != want || cursiv::detail::has_other_case(cp) != !want.empty())
      ++wrong;
  }
  CHECK(wrong == 0);
  CHECK(!cursiv::detail::has_other_case(0xAA));  // the ordinal indicators
  CHECK(!cursiv::detail::has_other_case(0xBA));
}

// A long text without a letter that has another case is read fast.
void a_text_without_cased_letters_is_read_fast() {
  std::string han;
  for (std::size_t i = 0; i < 250000; ++i) han += "漢字書文";
  const auto begin = std::chrono::steady_clock::now();
  CHECK(!cursiv::detail::has_cased_letter(han));
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::seconds(support::kSlowdown));
}

}  // namespace

int main() {
  every_byte_is_compared_folded();
  every_case_of_a_letter_is_one_name();
  a_text_without_cased_letters_is_read_fast();
  other_cases_are_every_scalar_folding_alike();
  return cursiv::test::report("CaseFold_test");
}
