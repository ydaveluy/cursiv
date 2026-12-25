// The class syntax of `cr<>`: a std::regex bracket expression without its
// brackets, read among scalars.
#include "cursiv/engine/lexer/CharClass.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <type_traits>
#include <vector>

#include "core/syntax-tree/DualGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/grammar/word_final_in.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/ClassItem.hpp"
#include "cursiv/text/ClassRanges.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeRange.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "duallr/generated/D2/Module.hpp"

using namespace cursiv;
using namespace cursiv::engine;

namespace {

template <std::uint64_t M, bool N, str Sp>
constexpr std::string_view spelled(detail::CpSet<M, N, Sp>) {
  return Sp.view();
}
template <str S>
constexpr std::string_view key = spelled(GrammarSpec::cr<S>);
template <str S>
using CR = std::remove_cvref_t<decltype(GrammarSpec::cr<S>)>;

// The escapes.
static_assert(key<R"(\x41)"> == "A");
static_assert(key<R"(\u0041)"> == "A");
static_assert(key<R"(\u{41})"> == "A" && key<R"(\u{0000041})"> == "A");
static_assert(key<R"(\n)"> == "\\x0a");
static_assert(key<R"(\r)"> == "\\x0d");
static_assert(key<R"(\t)"> == "\\x09");
static_assert(key<R"(\f)"> == "\\x0c");
static_assert(key<R"(\v)"> == "\\x0b");
static_assert(key<R"(\b)"> == "\\x08");
static_assert(key<R"(\0)"> == "\\x00");
static_assert(key<R"(\cJ)"> == "\\x0a" && key<R"(\cj)"> == "\\x0a");
static_assert(key<R"(\d)"> == "0-9");
static_assert(key<R"(\w)"> == "0-9A-Z_a-z");
static_assert(
    key<R"(\s)"> ==
    key<R"(\t-\r \u00A0\u1680\u2000-\u200A\u2028\u2029\u202F\u205F\u3000\uFEFF)">);
static_assert(std::is_same_v<CR<R"(\D)">, detail::CpSet<0, true, "0-9">>);
static_assert(
    std::is_same_v<CR<R"(\W)">, detail::CpSet<0, true, "0-9A-Z_a-z">>);
static_assert(std::is_same_v<CR<R"(\S)">, CR<R"(^\s)">>);
static_assert(std::is_same_v<CR<R"(a\D)">, CR<R"(\D)">>);
static_assert(std::is_same_v<CR<R"(^\D)">, CR<"0-9">>);
static_assert(key<R"(\\)"> == "\\x5c");
static_assert(key<R"(\-)"> == "\\x2d");
static_assert(key<R"(\^)"> == "\\x5e");
static_assert(key<R"(\])"> == "]");
static_assert(key<R"(\[)"> == "[");
static_assert(key<R"(\")"> == "\"");
static_assert(key<R"(\')"> == "'");
static_assert(key<R"(\/)"> == "/");
static_assert(key<R"(\.)"> == ".");
static_assert(key<R"(\x80-\xff)"> == "\\x80-\\xff");
static_assert(std::is_same_v<CR<R"(\d)">, CR<"0-9">>);
static_assert(
    std::is_same_v<CR<R"(\w)">, std::remove_cvref_t<decltype(GrammarSpec::w)>>);
static_assert(
    std::is_same_v<CR<R"(\s)">, std::remove_cvref_t<decltype(GrammarSpec::s)>>);

// A `-` is a range operator between two atoms, itself anywhere else.
static_assert(key<"a-c"> == "a-c");
static_assert(key<"-a"> == "\\x2da");
static_assert(key<"a-"> == "\\x2da");
static_assert(std::is_same_v<CR<"^-a">, detail::CpSet<0, true, "\\x2da">>);
static_assert(key<"a-c-x"> == "\\x2da-cx");
static_assert(key<"a-c--0"> == "\\x2d-0a-c");
static_assert(key<R"(a\-c)"> == "\\x2dac");
static_assert(key<R"(\d-)"> == "\\x2d0-9");
static_assert(key<R"(\x2d-\x2f)"> == "\\x2d-/");
static_assert(key<R"(\n-\r)"> == "\\x0a-\\x0d");
static_assert(key<R"(\u0030-\u0039)"> == "0-9");

// A class is keyed on the set it holds, whichever way it is written, and two
// different sets never share a key.
static_assert(std::is_same_v<CR<"a-z">, CR<"za-y">>);
static_assert(std::is_same_v<CR<"a-z">, CR<"a-mn-z">>);
static_assert(std::is_same_v<CR<"a-zA-Z_">, CR<"_A-Za-z">>);
static_assert(std::is_same_v<CR<"0-9">, CR<"0123456789">>);
static_assert(!std::is_same_v<CR<"a-z">, CR<"a-y">>);
static_assert(!std::is_same_v<CR<"a-z">, CR<"A-Z">>);
static_assert(!std::is_same_v<CR<"a-z">, CR<"^a-z">>);
static_assert(!std::is_same_v<CR<R"(\x00)">, CR<"">>);

// The key is the text a compiler diagnostic shows. A two-character run spells
// its characters, a longer one a range; past ASCII, a scalar is spelled by its
// width.
static_assert(key<"za-y"> == "a-z");
static_assert(key<"a-zA-Z0-9_"> == "0-9A-Z_a-z");
static_assert(key<" \t\r\n\f\v"> == "\\x09-\\x0d ");
static_assert(key<"^\n\r"> == "\\x0a\\x0d");
static_assert(key<"ab"> == "ab");
static_assert(key<"abc"> == "a-c");
static_assert(key<"é"> == "\\xe9");
static_assert(key<"€"> == "\\u20ac");
static_assert(key<"😀"> == "\\u{1f600}");
static_assert(key<R"(\u{80}-\u{10FFFF})"> == "\\x80-\\u{10ffff}");

// A leading `^` negates; a lone one, or one further on, is itself.
static_assert(key<"^"> == "\\x5e");
static_assert(key<"a^"> == "\\x5ea");
static_assert(std::is_same_v<CR<"^^">, detail::CpSet<0, true, "\\x5e">>);
static_assert(std::is_same_v<CR<R"(^\n)">, detail::CpSet<0, true, "\\x0a">>);

// `\x` is U+00HH, whichever way a scalar is spelled.
static_assert(
    std::is_same_v<CR<R"(\u00e9)">, detail::CpSet<0, false, "\\xe9">>);
static_assert(std::is_same_v<CR<"é">, CR<R"(\xe9)">>);
static_assert(
    std::is_same_v<CR<R"(^\u00e9)">, detail::CpSet<0, true, "\\xe9">>);
static_assert(std::is_same_v<decltype(~GrammarSpec::cr<"é">), CR<"^é">>);
static_assert(std::is_same_v<decltype(~~GrammarSpec::cr<"a">), CR<"a">>);
static_assert(
    std::is_same_v<decltype(~~GrammarSpec::cr<R"(\D)">), CR<R"(\D)">>);

// Joining letters to a complement removes them from the excluded scalars.
static_assert(
    std::is_same_v<decltype(~GrammarSpec::cr<"a"> | GrammarSpec::uc::L),
                   detail::AnyChar>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::uc::L | ~GrammarSpec::cr<"a">),
                   detail::AnyChar>);
static_assert(
    std::is_same_v<decltype(~GrammarSpec::cr<"a!"> | GrammarSpec::uc::L),
                   detail::CpSet<0, true, "!">>);
static_assert(
    std::is_same_v<decltype(GrammarSpec::uc::L | ~GrammarSpec::cr<"a!">),
                   detail::CpSet<0, true, "!">>);

constexpr bool difference_is(std::string_view a, std::string_view b,
                             std::initializer_list<unicode::Range> want) {
  const auto actual =
      detail::ClassRanges::of(a).minus(detail::ClassRanges::of(b));
  return std::equal(actual.r.begin(), actual.r.end(), want.begin(), want.end());
}

static_assert(difference_is("", "", {}));
static_assert(difference_is("", "a-z", {}));
static_assert(difference_is("a-z", "", {{U'a', U'z'}}));
static_assert(difference_is("a-f", "m-z", {{U'a', U'f'}}));
static_assert(difference_is("a-f", "a-c", {{U'd', U'f'}}));
static_assert(difference_is("a-f", "d-z", {{U'a', U'c'}}));
static_assert(difference_is("a-z", "d-f", {{U'a', U'c'}, {U'g', U'z'}}));
static_assert(difference_is("a-z", "a-z", {}));
static_assert(difference_is("a-cm-px-z", "b-y", {{U'a', U'a'}, {U'z', U'z'}}));
static_assert(difference_is("a-cm-px-z", "b-n",
                            {{U'a', U'a'}, {U'o', U'p'}, {U'x', U'z'}}));
static_assert(difference_is(R"(\u{0}-\u{10ffff})", R"(\u{0}\u{10ffff})",
                            {{1, 0x10fffe}}));
static_assert(difference_is(R"(\u{0}-\u{10ffff})", R"(\u{10ffff})",
                            {{0, 0x10fffe}}));
static_assert(difference_is(R"(\u{0}-\u{10ffff})", R"(\u{0})",
                            {{1, 0x10ffff}}));
static_assert(difference_is(R"(\u{0}\u{10ffff})", R"(\u{0}-\u{10ffff})", {}));
// A difference is a set of scalars: no bound lands on a surrogate.
static_assert(difference_is(R"(\u{80}-\u{10ffff})", R"(\u{e000}-\u{f8ff})",
                            {{0x80, 0xd7ff}, {0xf900, 0x10ffff}}));
static_assert(difference_is(R"(\u{0}-\u{10ffff})", R"(\u{0}-\u{d7ff})",
                            {{0xe000, 0x10ffff}}));

constexpr bool union_is(std::string_view a, std::string_view b,
                        std::initializer_list<unicode::Range> want) {
  const auto actual =
      detail::ClassRanges::of(a).united(detail::ClassRanges::of(b));
  return std::equal(actual.r.begin(), actual.r.end(), want.begin(), want.end());
}

static_assert(union_is("", "", {}));
static_assert(union_is("a-c", "", {{U'a', U'c'}}));
static_assert(union_is("", "a-c", {{U'a', U'c'}}));
static_assert(union_is("a-c", "d-f", {{U'a', U'f'}}));
static_assert(union_is("m", "a-z", {{U'a', U'z'}}));
static_assert(union_is("a-cx-z", "b-dm",
                       {{U'a', U'd'}, {U'm', U'm'}, {U'x', U'z'}}));
// A spelling read out of order, or with ranges that touch, still gives its
// ranges ascending and joined.
static_assert(union_is("ba", "", {{U'a', U'b'}}));
static_assert(union_is("zab-c", "", {{U'a', U'c'}, {U'z', U'z'}}));
static_assert(union_is("x-zc-fa-d", "", {{U'a', U'f'}, {U'x', U'z'}}));
static_assert(union_is(R"(\u{10ffff}\u{0}\x01)", "",
                       {{0, 1}, {0x10ffff, 0x10ffff}}));

// An intersection is what De Morgan's law gives, range for range.
constexpr bool intersection_is(std::string_view a, std::string_view b,
                               std::initializer_list<unicode::Range> want) {
  const auto x = detail::ClassRanges::of(a);
  const auto y = detail::ClassRanges::of(b);
  const auto actual = x.intersected(y);
  const auto law = x.complemented().united(y.complemented()).complemented();
  return actual.r == law.r && actual.holdsInvalid == law.holdsInvalid &&
         std::equal(actual.r.begin(), actual.r.end(), want.begin(), want.end());
}

static_assert(intersection_is("", "", {}));
static_assert(intersection_is("a-z", "", {}));
static_assert(intersection_is("", "a-z", {}));
static_assert(intersection_is("a-z", "a-z", {{U'a', U'z'}}));
static_assert(intersection_is("a-f", "m-z", {}));
static_assert(intersection_is("a-f", "g-z", {}));
static_assert(intersection_is("a-m", "f-z", {{U'f', U'm'}}));
static_assert(intersection_is("d-f", "a-z", {{U'd', U'f'}}));
static_assert(intersection_is("a-cm-px-z", "b-n",
                              {{U'b', U'c'}, {U'm', U'n'}}));
static_assert(intersection_is("a-cm-px-z", "b-y",
                              {{U'b', U'c'}, {U'm', U'p'}, {U'x', U'y'}}));
static_assert(intersection_is(R"(\D)", "0-9a", {{U'a', U'a'}}));
static_assert(intersection_is(R"(\u{0}\u{10ffff})", R"(\u{0}-\u{10ffff})",
                              {{0, 0}, {0x10ffff, 0x10ffff}}));
static_assert(intersection_is(R"(\u{10fffe}-\u{10ffff})", R"(\u{10ffff})",
                              {{0x10ffff, 0x10ffff}}));
// Two runs only surrogates part are one range.
static_assert(intersection_is(R"(\u{0}-\u{d7ff}\u{e000}-\u{10ffff})",
                              R"(\u{0}-\u{10ffff})", {{0, 0x10ffff}}));
static_assert(intersection_is(R"(\u{d7ff}\u{e000})", R"(\u{d000}-\u{f000})",
                              {{0xd7ff, 0xe000}}));
static_assert(intersection_is(R"(\u{d7fe}-\u{e001})", R"(\u{d7ff}-\u{e000})",
                              {{0xd7ff, 0xe000}}));
static_assert(intersection_is(R"(\u{d000}-\u{d7ff})", R"(\u{d7ff}-\u{e000})",
                              {{0xd7ff, 0xd7ff}}));
static_assert(intersection_is(R"(\u{e000}-\u{f000})", R"(\u{d000}-\u{e000})",
                              {{0xe000, 0xe000}}));

template <std::uint64_t M, bool N, str S>
constexpr bool has(detail::CpSet<M, N, S> /*set*/, char32_t cp) {
  return detail::class_holds(M, N, detail::ClassRanges::of(S.view()), cp);
}
template <str S>
consteval bool holds(char32_t cp) {
  return has(CR<S>{}, cp);
}
static_assert(holds<R"(\u00e8-\u00ea)">(0xE9) &&
              !holds<R"(\u00e8-\u00ea)">(0xEB));
static_assert(holds<R"(\u{e8}-\u{ea})">(0xE9) &&
              !holds<R"(\u{e8}-\u{ea})">(0xEB));
static_assert(holds<R"(\u{1F600})">(0x1F600) &&
              holds<R"(\u{10FFFF})">(0x10FFFF));
static_assert(holds<R"(é\x41)">(U'A') && holds<R"(é\xff)">(0xFF) &&
              !holds<R"(é\xff)">(0x7FF));
static_assert(holds<R"(é\s)">(U' ') && holds<R"(é\s)">(U'\v') &&
              holds<R"(é\s)">(0xA0) && holds<R"(é\s)">(0x2028) &&
              holds<R"(é\s)">(0x3000) && holds<R"(é\s)">(0xFEFF) &&
              !holds<R"(é\s)">(0x85) && !holds<R"(é\s)">(U'a'));
static_assert(holds<R"(é\S)">(U'a') && holds<R"(é\S)">(0x10FFFF) &&
              holds<R"(é\S)">(0x85) && !holds<R"(é\S)">(0x3000) &&
              !holds<R"(é\S)">(U' '));
static_assert(holds<R"(é\d)">(U'5') && !holds<R"(é\d)">(0x0660));
static_assert(holds<R"(é\W)">(0x4E00) && !holds<R"(é\W)">(U'_'));
static_assert(holds<R"(é\-)">(U'-') && holds<R"(é-)">(U'-'));
static_assert(holds<R"(^é)">(U'a') && !holds<R"(^é)">(0xE9));
static_assert(holds<R"(\é)">(0xE9));

// A letter as the C library's `iswalpha` sees it: letters, letter numbers and
// the signs that spell a sound, such as a Devanagari vowel sign, but no digit
// and no virama.
using Alphabetic = std::remove_cvref_t<decltype(GrammarSpec::uc::Alphabetic)>;
static_assert(has(Alphabetic{}, U'a') && has(Alphabetic{}, 0x2160) &&
              has(Alphabetic{}, 0x093E) && has(Alphabetic{}, 0x24B6));
static_assert(!has(Alphabetic{}, U'1') && !has(Alphabetic{}, U'_') &&
              !has(Alphabetic{}, 0x094D));

using Space = std::remove_cvref_t<decltype(GrammarSpec::uc::White_Space)>;
static_assert(has(Space{}, U'\t') && has(Space{}, U'\r') &&
              has(Space{}, U' ') && has(Space{}, 0x85) && has(Space{}, 0xA0) &&
              has(Space{}, 0x1680) && has(Space{}, 0x2000) &&
              has(Space{}, 0x200A) && has(Space{}, 0x2028) &&
              has(Space{}, 0x2029) && has(Space{}, 0x202F) &&
              has(Space{}, 0x205F) && has(Space{}, 0x3000));
static_assert(!has(Space{}, 0x08) && !has(Space{}, 0x0E) &&
              !has(Space{}, 0x1C) && !has(Space{}, 0x1F) &&
              !has(Space{}, 0x21) && !has(Space{}, 0x180E) &&
              !has(Space{}, 0x200B) && !has(Space{}, 0x2060) &&
              !has(Space{}, 0x3001) && !has(Space{}, 0xFEFF));

using Other = std::remove_cvref_t<decltype(GrammarSpec::uc::C)>;
static_assert(has(Other{}, 0x0378));
static_assert(has(Other{}, 0x10FFFF));
static_assert(has(Other{}, 0x0000));
static_assert(has(Other{}, 0xE000));
static_assert(!has(Other{}, U'A'));
static_assert(!has(Other{}, 0xD800));

static_assert(detail::scalar_start("a\x80"
                                   "b",
                                   1) == 1);
static_assert(detail::scalar_start("a\xc3\x80", 2) == 1);
static_assert(detail::scalar_start("a\xe0\x80\x80", 3) == 3);
static_assert(detail::scalar_start("a\xf0\x9f\x98\x80", 4) == 1);
static_assert(detail::last_scalar("a\x80") == kNoScalar &&
              detail::last_scalar("aé") == U'é');

// What the compile-time refusals of `cr<>` stand on.
using detail::ClassFault;
constexpr ClassFault fault(std::string_view spec) {
  return detail::ClassRanges::of(spec).fault;
}
static_assert(fault(R"(a\)") == ClassFault::lone_backslash);
static_assert(fault(R"(\q)") == ClassFault::unknown_escape);
static_assert(fault(R"(\a)") == ClassFault::unknown_escape);
static_assert(fault(R"(\1)") == ClassFault::unknown_escape);
static_assert(fault(R"(\01)") == ClassFault::unknown_escape);
static_assert(fault(R"(\x4)") == ClassFault::unknown_escape);
static_assert(fault(R"(\x4g)") == ClassFault::unknown_escape);
static_assert(fault(R"(\u004)") == ClassFault::unknown_escape);
static_assert(fault(R"(\u{})") == ClassFault::unknown_escape);
static_assert(fault(R"(\u{41)") == ClassFault::unknown_escape);
static_assert(fault(R"(\u{4g})") == ClassFault::unknown_escape);
static_assert(fault(R"(\c1)") == ClassFault::unknown_escape);
static_assert(fault(R"(a-\d)") == ClassFault::class_endpoint);
static_assert(fault(R"(\w-z)") == ClassFault::class_endpoint);
static_assert(fault("z-a") == ClassFault::reversed_range);
static_assert(fault(R"(\u00e9)") == ClassFault::none);
static_assert(fault(R"(\u{e9})") == ClassFault::none);
static_assert(fault(R"(a-\u{e9})") == ClassFault::none);
static_assert(fault("é") == ClassFault::none);
static_assert(fault("a-é") == ClassFault::none);
static_assert(fault(R"(\u{41}\x80-\xff)") == ClassFault::none);
static_assert(fault(R"(\u{80}-\u{10FFFF})") == ClassFault::none);
static_assert(fault(R"(\u{0}-\u{10FFFF})") == ClassFault::none);
static_assert(fault(R"(\u{D800})") == ClassFault::not_scalar);
static_assert(fault(R"(\uDFFF)") == ClassFault::not_scalar);
static_assert(fault(R"(\u{110000})") == ClassFault::not_scalar);
static_assert(fault(R"(\u{FFFFFFFFFF})") == ClassFault::not_scalar);
static_assert(fault(R"(\u{10FFFF}\u{000000041})") == ClassFault::none);
static_assert(fault("\xff") == ClassFault::malformed);
static_assert(fault("\xc3") == ClassFault::malformed);
static_assert(fault(R"(\d\-x-)") == ClassFault::none);

bool same_ranges(const detail::ClassRanges& c,
                 std::initializer_list<unicode::Range> want) {
  if (c.r.size() != want.size()) return false;
  std::size_t i = 0;
  for (const unicode::Range& r : want) {
    if (c.r[i].lo != r.lo || c.r[i].hi != r.hi) return false;
    ++i;
  }
  return true;
}

void utf8_ranges_cover_the_scalars_in_order() {
  for (const auto [first, last] : {unicode::Range{0, 0x10FFFF},
                                   {0x809, 0x274B},
                                   {0xD813, 0xE041},
                                   {0x46FFF, 0x87002}}) {
    char32_t next = first;
    auto check = [&](const gen::ByteRange* bytes, unsigned length) {
      char lo[4], hi[4];
      unsigned count = 1;
      for (unsigned i = 0; i < length; ++i) {
        lo[i] = static_cast<char>(bytes[i].lo);
        hi[i] = static_cast<char>(bytes[i].hi);
        count *= bytes[i].hi - bytes[i].lo + 1;
      }
      if (next >= 0xD800 && next <= 0xDFFF) next = 0xE000;
      std::size_t size = 0;
      CHECK(scalarAt(lo, length, size) == next && size == length);
      next += count;
      CHECK(scalarAt(hi, length, size) == next - 1 && size == length);
    };
    gen::utf8_sequences(first, last, check);
    CHECK(next == last + 1);
  }
}

void the_escapes_name_their_classes() {
  CHECK(same_ranges(gen::class_of(0, false, R"(\s)"), {{0x09, 0x0D},
                                                       {0x20, 0x20},
                                                       {0xA0, 0xA0},
                                                       {0x1680, 0x1680},
                                                       {0x2000, 0x200A},
                                                       {0x2028, 0x2029},
                                                       {0x202F, 0x202F},
                                                       {0x205F, 0x205F},
                                                       {0x3000, 0x3000},
                                                       {0xFEFF, 0xFEFF}}));
  CHECK(same_ranges(gen::class_of(0, false, R"(\S)"), {{0, 0x08},
                                                       {0x0E, 0x1F},
                                                       {0x21, 0x9F},
                                                       {0xA1, 0x167F},
                                                       {0x1681, 0x1FFF},
                                                       {0x200B, 0x2027},
                                                       {0x202A, 0x202E},
                                                       {0x2030, 0x205E},
                                                       {0x2060, 0x2FFF},
                                                       {0x3001, 0xD7FF},
                                                       {0xE000, 0xFEFE},
                                                       {0xFF00, 0x10FFFF}}));
  CHECK(same_ranges(gen::class_of(0, false, R"(\D)"),
                    {{0, 0x2F}, {0x3A, 0xD7FF}, {0xE000, 0x10FFFF}}));
  CHECK(same_ranges(gen::class_of(0, false, R"(\u00e9-\u00ff\cA)"),
                    {{0x01, 0x01}, {0xE9, 0xFF}}));
  CHECK(same_ranges(gen::class_of(0, false, R"(\u{e9}-\u{ff}\x41)"),
                    {{0x41, 0x41}, {0xE9, 0xFF}}));
  CHECK(same_ranges(gen::class_of(0, true, R"(\w)"), {{0, 0x2F},
                                                      {0x3A, 0x40},
                                                      {0x5B, 0x5E},
                                                      {0x60, 0x60},
                                                      {0x7B, 0xD7FF},
                                                      {0xE000, 0x10FFFF}}));
  CHECK(!gen::class_of(0, false, R"(\w)").holdsInvalid);
  CHECK(gen::class_of(0, true, R"(\w)").holdsInvalid);
  CHECK(gen::class_of(0, true, R"(\u{0}-\u{10FFFF})").r.empty());
  CHECK(gen::class_of(0, true, R"(\u{0}-\u{10FFFF})").holdsInvalid);
  CHECK(same_ranges(
      gen::class_of(detail::cp_bit(unicode::Property::WhiteSpace), false, ""),
      {{0x09, 0x0D},
       {0x20, 0x20},
       {0x85, 0x85},
       {0xA0, 0xA0},
       {0x1680, 0x1680},
       {0x2000, 0x200A},
       {0x2028, 0x2029},
       {0x202F, 0x202F},
       {0x205F, 0x205F},
       {0x3000, 0x3000}}));
}

}  // namespace

// A class is a set of scalars, whatever it is spelled with.
namespace spec_scalar {

namespace {

using namespace cursiv;
using cursiv::detail::ClassRanges;
using cursiv::engine::gen::class_of;

bool holds(const ClassRanges& c, char32_t cp) {
  return unicode::within(c.r.data(), c.r.size(), cp);
}

template <std::uint64_t M, bool N, str S>
ClassRanges points(detail::CpSet<M, N, S>) {
  return class_of(M, N, S.view());
}

bool same_below(const ClassRanges& a, const ClassRanges& b, char32_t end) {
  for (char32_t cp = 0; cp < end; ++cp)
    if (holds(a, cp) != holds(b, cp)) return false;
  return true;
}

void a_spelling_reads_as_scalars() {
  const auto wide = class_of(0, true, R"('\\\r\n\u2028)");
  CHECK(!holds(wide, U'\\') && !holds(wide, U'\r') && holds(wide, U'r') &&
        !holds(wide, 0x2028));
  CHECK(wide.holdsInvalid);
  const auto wideSign = class_of(0, false, R"(\u00e9+\\-)");
  CHECK(holds(wideSign, U'\\') && holds(wideSign, U'-') &&
        holds(wideSign, 0xE9));
  CHECK(!wideSign.holdsInvalid);
}

// A union reads as the spelling that holds them all.
void a_union_reads_as_one_spelling() {
  CHECK(same_below(points(GrammarSpec::cr<R"(+\\-)"> | GrammarSpec::cr<R"(é)">),
                   points(GrammarSpec::cr<R"(é+\\-)">), 0x100));
  CHECK(same_below(points(GrammarSpec::cr<R"(\\-^a)"> | GrammarSpec::uc::Nd),
                   points(GrammarSpec::cr<R"(\\-^aé)"> | GrammarSpec::uc::Nd),
                   0xE9));
  const auto outside = points(~GrammarSpec::cr<R"(-\\^)">);
  CHECK(!holds(outside, U'\\') && !holds(outside, U'-') &&
        !holds(outside, U'^') && holds(outside, U'a'));
}

// Whether a class of code points holds exactly `in` among `probe`.
template <std::uint64_t M, bool N, str S>
bool holds_exactly(detail::CpSet<M, N, S> set, std::u32string_view probe,
                   std::u32string_view in) {
  const ClassRanges c = points(set);
  for (const char32_t cp : probe)
    if (holds(c, cp) != (in.find(cp) != std::u32string_view::npos))
      return false;
  return true;
}

// Each side of a union reads as it did alone: a literal `-` at the seam opens
// no range, and a `\0` before a digit stays NUL.
void a_union_reads_each_side_as_alone() {
  CHECK(holds_exactly(GrammarSpec::cr<R"(é\0)"> | GrammarSpec::cr<"1ü">,
                      std::u32string_view(U"\u00e9\0\u00011\u00fc", 5),
                      std::u32string_view(U"\u00e9\0\u00fc1", 4)));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é-)"> | GrammarSpec::cr<R"(ü)">,
                      U"\u00e9-\u00ea\u00fc", U"\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é)"> | GrammarSpec::cr<R"(-ü)">,
                      U"\u00e9-\u00ea\u00fc", U"\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é-)"> | GrammarSpec::cr<R"(-ü)">,
                      U"\u00e9-\u00ea\u00fc", U"\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(aé-)"> | GrammarSpec::cr<"z">,
                      U"a\u00e9-mz", U"a\u00e9-z"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(é\\)"> | GrammarSpec::cr<R"(x41ü)">,
                      U"\u00e9\\x41A\u00fc", U"\u00e9\\x41\u00fc"));
  using Joined = decltype(GrammarSpec::cr<R"(é-)"> | GrammarSpec::cr<R"(ü)">);
  CHECK(has(Joined{}, U'-'));
  CHECK(!has(Joined{}, U'\u00ea'));
  // A dash after a range already read alone: the seam leaves it as spelled.
  CHECK(holds_exactly(GrammarSpec::cr<R"(à-é)"> | GrammarSpec::cr<R"(-ü)">,
                      U"\u00e0\u00e5\u00e9-\u00ea\u00fc",
                      U"\u00e0\u00e5\u00e9-\u00fc"));
  CHECK(holds_exactly(GrammarSpec::cr<R"(à-é-)"> | GrammarSpec::cr<R"(ü)">,
                      U"\u00e0\u00e5\u00e9-\u00ea\u00fc",
                      U"\u00e0\u00e5\u00e9-\u00fc"));
}

// `'\'` escapes its closing quote and stays open; `'\\'` closes.
void a_wide_string_body_excludes_the_backslash(const Parser& parser) {
  const ParseResult open = parser.parse("'\\'", cursiv::kNoCancel);
  CHECK(!(open.accepted && open.diagnostics.empty()));
  const ParseResult closed = parser.parse("'\\\\'", cursiv::kNoCancel);
  CHECK(closed.accepted && closed.diagnostics.empty());
}

}  // namespace

void run() {
  a_spelling_reads_as_scalars();
  a_union_reads_as_one_spelling();
  a_union_reads_each_side_as_alone();
  a_wide_string_body_excludes_the_backslash(
      *tdual::generated::D2::createParser());
}

}  // namespace spec_scalar

int main() {
  the_escapes_name_their_classes();
  utf8_ranges_cover_the_scalars_in_order();
  spec_scalar::run();
  return cursiv::test::report("CharClass_test");
}
