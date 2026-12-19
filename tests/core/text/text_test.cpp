// The class syntax of `cr<>`, a std::regex bracket expression without its
// brackets read among scalars, and a text lowered as a client lowers it.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/parser/TranslationGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/lexer/CharClass.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/grammar/word_final_in.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/text/ClassItem.hpp"
#include "cursiv/text/TextBuilder.hpp"
#include "cursiv/text/lower_case.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeRange.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/Throws.hpp"
#include "translatelr/generated/Base/Module.hpp"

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

template <str S>
consteval bool holds(char32_t cp) {
  return detail::word_class<CR<S>>::has(cp);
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
static_assert(detail::word_class<Alphabetic>::has(U'a') &&
              detail::word_class<Alphabetic>::has(0x2160) &&
              detail::word_class<Alphabetic>::has(0x093E) &&
              detail::word_class<Alphabetic>::has(0x24B6));
static_assert(!detail::word_class<Alphabetic>::has(U'1') &&
              !detail::word_class<Alphabetic>::has(U'_') &&
              !detail::word_class<Alphabetic>::has(0x094D));

using Space = std::remove_cvref_t<decltype(GrammarSpec::uc::White_Space)>;
static_assert(detail::word_class<Space>::has(U'\t') &&
              detail::word_class<Space>::has(U'\r') &&
              detail::word_class<Space>::has(U' ') &&
              detail::word_class<Space>::has(0x85) &&
              detail::word_class<Space>::has(0xA0) &&
              detail::word_class<Space>::has(0x1680) &&
              detail::word_class<Space>::has(0x2000) &&
              detail::word_class<Space>::has(0x200A) &&
              detail::word_class<Space>::has(0x2028) &&
              detail::word_class<Space>::has(0x2029) &&
              detail::word_class<Space>::has(0x202F) &&
              detail::word_class<Space>::has(0x205F) &&
              detail::word_class<Space>::has(0x3000));
static_assert(!detail::word_class<Space>::has(0x08) &&
              !detail::word_class<Space>::has(0x0E) &&
              !detail::word_class<Space>::has(0x1C) &&
              !detail::word_class<Space>::has(0x1F) &&
              !detail::word_class<Space>::has(0x21) &&
              !detail::word_class<Space>::has(0x180E) &&
              !detail::word_class<Space>::has(0x200B) &&
              !detail::word_class<Space>::has(0x2060) &&
              !detail::word_class<Space>::has(0x3001) &&
              !detail::word_class<Space>::has(0xFEFF));

using Other = std::remove_cvref_t<decltype(GrammarSpec::uc::C)>;
static_assert(detail::word_class<Other>::has(0x0378));
static_assert(detail::word_class<Other>::has(0x10FFFF));
static_assert(detail::word_class<Other>::has(0x0000));
static_assert(detail::word_class<Other>::has(0xE000));
static_assert(!detail::word_class<Other>::has(U'A'));
static_assert(!detail::word_class<Other>::has(0xD800));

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
  return detail::for_class_ranges(spec, [](char32_t, char32_t) {});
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

bool same_ranges(const gen::CharClass& c,
                 std::initializer_list<unicode::Range> want) {
  if (c.ranges.size() != want.size()) return false;
  std::size_t i = 0;
  for (const unicode::Range& r : want) {
    if (c.ranges[i].lo != r.lo || c.ranges[i].hi != r.hi) return false;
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

// As a client's `toLowerCase` lowers: each scalar by its full mapping, and a
// capital sigma by whether it closes a word.
void a_text_lowers_as_a_client_lowers_it() {
  CHECK(cursiv::detail::lower_case("MixedCASE_9") == "mixedcase_9");
  CHECK(cursiv::detail::lower_case("ÉCOLE Ŀ") == "école ŀ");
  CHECK(cursiv::detail::lower_case("İ") == "i̇");
  CHECK(cursiv::detail::lower_case("ΟΔΟΣ ΣΑ") == "οδος σα");
  CHECK(cursiv::detail::lower_case("ΑΣ'") == "ας'");
  CHECK(cursiv::detail::lower_case("Σ") == "σ");
  // The ordinal indicators are cased letters with no other case.
  CHECK(cursiv::detail::lower_case("ªΣ") == "ªς");
  CHECK(cursiv::detail::lower_case("ΑΣº") == "ασº");
  CHECK(cursiv::detail::lower_case("\U00010400") == "\U00010428");
  CHECK(cursiv::detail::lower_case(std::string("A\xFF"
                                               "B")) == std::string("a\xFF"
                                                                    "b"));
}

// A control byte is spelled in octal, which no digit after it extends.
void a_text_is_quoted_as_messages_show_it() {
  CHECK(cursiv::quote(std::string_view("a\0b\1771\n'\\", 8)) ==
        R"('a\000b\1771\n\'\\')");
  CHECK(cursiv::quote("x`y", '`') == R"(`x\`y`)");
}

}  // namespace

void a_builder_lays_out_its_parts() {
  TextBuilder w;
  w.line("int a = ", 42, ';');
  w.line(std::numeric_limits<long long>::min(), ' ', std::int8_t{-128}, ' ',
         std::uint64_t{18446744073709551615u}, ' ', true, ' ', 1.5);
  {
    const auto in = w.indented();
    w.line("first");
    w.write("second");
    w.write(" go on\nthird \t\r\n\n");
    w.line("fourth   ");
  }
  w.line();
  w.open("if (x) {");
  w.line("y();");
  w.close("}");
  CHECK(w.take() ==
        "int a = 42;\n"
        "-9223372036854775808 -128 18446744073709551615 true 1.5\n"
        "    first\n"
        "    second go on\n"
        "    third\n"
        "\n"
        "    fourth\n"
        "\n"
        "if (x) {\n"
        "    y();\n"
        "}\n");
}

void a_builder_joins_a_list() {
  struct Item {
    std::string_view name;
  };
  const std::string_view names[] = {"a", "b", "c"};
  const Item items[] = {{"x"}, {"y"}};
  TextBuilder w;
  w.line("f(", joined(names, ", "), ");");
  w.line(joined(names, "|", [](std::string_view n) { return n.size(); }));
  w.line(joined(items, ", ", &Item::name));
  w.line(joined(std::span<const std::string_view>{}, ", "));
  CHECK(w.text() == "f(a, b, c);\n1|1|1\nx, y\n\n");
}

void a_builder_stays_within_its_indentation() {
  TextBuilder w({.step = 4, .maxIndent = 6});
  w.open();
  w.open();
  w.line("deep");
  w.close();
  w.line("back");
  w.close();
  CHECK(w.text() == "      deep\n    back\n");
  CHECK(support::throws<std::logic_error>([&] { w.close(); }));
}

void a_builder_goes_back_to_a_place() {
  TextBuilder w;
  w.open();
  w.write("kept ");
  const std::size_t at = w.size();
  w.write("gone\nmore");
  CHECK(w.cutFrom(at) == "gone\n    more");
  w.line("on");
  const std::size_t next = w.size();
  w.line("gone");
  CHECK(w.cutFrom(next) == "    gone\n");
  w.line("next");
  CHECK(w.text() == "    kept on\n    next\n");
}

void a_builder_hands_over_its_text() {
  TextBuilder w;
  w.write("a ");
  CHECK(w.take() == "a ");
  CHECK(w.text().empty());
  w.open();
  w.line("b");
  CHECK(w.take() == "    b\n");
}

// A part may view the builder's own text, which a part twice its size moves:
// every part, a list's separator too, reads the text the call started from.
void a_builder_writes_its_own_text() {
  TextBuilder w;
  const std::string first(100, 'a');
  w.line(first);
  w.line("b");
  w.write(w.text());
  std::string want = first + "\nb\n" + first + "\nb\n";
  CHECK(w.text() == want);
  const std::string grows(2 * w.size(), 'c');
  w.line(grows, std::string_view(w.text()).substr(0, 3), w.text()[101]);
  CHECK(w.text() == (want += grows + "aaab\n"));
  w.write("x", w.text());
  CHECK(w.text() == (want += "x" + want));
  const std::string more(2 * w.size(), 'd');
  w.line(joined(std::vector<std::string>{more, "e"},
                std::string_view(w.text()).substr(99, 3)));
  CHECK(w.text() == (want += more + "a\nbe\n"));
}

namespace {

// `$` spells `class `.
class ClassSigilTranslator final : public SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 SourceTranslation& out,
                 const CancellationToken& /*cancelToken*/) const override {
    for (auto at = source.find('$'); at != std::string_view::npos;
         at = source.find('$', at + 1))
      out.replace(at, at + 1, "class ");
  }
};

// The translation test grammar as a language.
struct TraceLanguage {
  SharedCoreServices shared;
  CoreServices services{shared};
  explicit TraceLanguage(
      std::unique_ptr<const SourceTranslator> translator = nullptr) {
    services.parser = ttrans::generated::Base::createParser();
    services.sourceTranslator = std::move(translator);
  }
};

// A document read as a workspace reads it.
struct ParsedUnit {
  Document document;
  ParsedUnit(const CoreServices& language, std::string text)
      : document(TextDocument::create("file:///t.trans", "ttrans", 0,
                                      std::move(text))) {
    document.parseResult = parseDocumentText(
        language, document.uri, document.textDocument().getText(), kNoCancel);
    document.parseResult.value->parent = &document;
  }
  [[nodiscard]] const ttrans::Unit& unit() const {
    return *document.parseResult.valueAs<ttrans::Unit>();
  }
  [[nodiscard]] std::string_view text() const {
    return document.textDocument().getText();
  }
};

// The regions, each before those inside it, with their depth.
using Flat = std::vector<std::pair<std::size_t, const TraceRegion*>>;

void flatten(const std::vector<TraceRegion>& regions, std::size_t depth,
             Flat& out) {
  for (const TraceRegion& r : regions) {
    out.emplace_back(depth, &r);
    flatten(r.children, depth + 1, out);
  }
}

using Pieces =
    std::vector<std::tuple<std::size_t, std::string_view, std::string_view>>;

// Each region as its depth, the generated text it covers and the source text
// it names.
Pieces pieces(const TextTrace& trace, std::string_view text,
              std::string_view source) {
  Flat flat;
  flatten(trace.regions, 0, flat);
  Pieces out;
  for (const auto& [depth, r] : flat)
    out.emplace_back(depth,
                     text.substr(r->targetSpan.begin,
                                 r->targetSpan.end - r->targetSpan.begin),
                     source.substr(r->sourceSpan.begin,
                                   r->sourceSpan.end - r->sourceSpan.begin));
  return out;
}

using Places = std::vector<std::pair<Range, Range>>;

// Each region as its source and generated ranges.
Places places(const TextTrace& trace) {
  Flat flat;
  flatten(trace.regions, 0, flat);
  Places out;
  for (const auto& [depth, r] : flat)
    out.emplace_back(r->sourceRange, r->targetRange);
  return out;
}

}  // namespace

// A region covers what was written for a node, or for a member, with the
// regions written inside it as children.
void a_builder_traces_text_to_its_nodes() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;\nclass Bc;");
  TextTrace trace;
  TextBuilder w(trace);
  for (const ttrans::Decl* const decl : parsed.unit().decls)
    w.traced(*decl, [&] {
      w.open("struct ", traced<&ttrans::Decl::name>(*decl, decl->name), " {");
      w.close("};");
    });
  const std::string text = w.take();
  CHECK(text == "struct A {\n};\nstruct Bc {\n};\n");
  CHECK(trace.sources == std::vector<std::string>{"file:///t.trans"});
  CHECK(pieces(trace, text, parsed.text()) ==
        Pieces{{0, "struct A {\n};", "class A;"},
               {1, "A", "A"},
               {0, "struct Bc {\n};", "class Bc;"},
               {1, "Bc", "Bc"}});
  CHECK(places(trace) == Places{{{{0, 0}, {0, 8}}, {{0, 0}, {1, 2}}},
                                {{{0, 6}, {0, 7}}, {{0, 7}, {0, 8}}},
                                {{{1, 0}, {1, 9}}, {{2, 0}, {3, 2}}},
                                {{{1, 6}, {1, 8}}, {{2, 7}, {2, 9}}}});
}

// A list member is traced to its item at the index, the last one past the
// end. Columns count UTF-16 code units, as a client does.
void a_trace_follows_a_list_member() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;\nclass Bc;");
  const ttrans::Unit& unit = parsed.unit();
  TextTrace trace;
  TextBuilder w(trace);
  w.write("\u00e9 ", traced<&ttrans::Unit::decls>(unit, 'a'), ' ',
          traced<&ttrans::Unit::decls>(unit, "b", 1), ' ',
          traced<&ttrans::Unit::decls>(unit, "c", 9));
  const std::string text = w.take();
  CHECK(pieces(trace, text, parsed.text()) == Pieces{{0, "a", "class A;"},
                                                     {0, "b", "class Bc;"},
                                                     {0, "c", "class Bc;"}});
  CHECK(places(trace) == Places{{{{0, 0}, {0, 8}}, {{0, 2}, {0, 3}}},
                                {{{1, 0}, {1, 9}}, {{0, 4}, {0, 5}}},
                                {{{1, 0}, {1, 9}}, {{0, 6}, {0, 7}}}});
}

// No indentation, blank or line end at a region's edges, and no region for
// what writes nothing visible.
void a_traced_region_holds_what_shows() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;");
  const ttrans::Decl& decl = *parsed.unit().decls.front();
  TextTrace trace;
  TextBuilder w(trace);
  w.open("{");
  w.traced(decl, [&] {
    w.write("x  \t");
    w.line();
    w.line("y ");
  });
  w.traced(decl, [&] {
    w.write("  ");
    w.line();
  });
  w.traced(decl, [] {});
  w.close("}");
  const std::string text = w.take();
  CHECK(text == "{\n    x\n    y\n\n}\n");
  CHECK(pieces(trace, text, parsed.text()) ==
        Pieces{{0, "x\n    y", "class A;"}});
}

// A cut takes its regions out and ends those that went on past it; a region
// whose text was cut starts again at its next character.
void a_cut_takes_its_regions_out() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;");
  const ttrans::Decl& decl = *parsed.unit().decls.front();
  TextTrace trace;
  TextBuilder w(trace);
  w.traced(decl,
           [&] { w.write("a", traced<&ttrans::Decl::name>(decl, "bc")); });
  w.write(traced(decl, "d"));
  w.traced(decl, [&] {
    w.write("e");
    CHECK(w.cutFrom(2) == "cde");
    w.write(" f");
  });
  const std::string text = w.take();
  CHECK(text == "ab f");
  CHECK(pieces(trace, text, parsed.text()) ==
        Pieces{{0, "ab", "class A;"}, {1, "b", "A"}, {0, "f", "class A;"}});
}

// Taking the text ends the open regions, and the trace gets nothing more.
// Neither a node no document holds nor a member never written adds one.
void a_trace_ends_with_its_text() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;");
  const ParsedUnit empty(language.services, "");
  const ParseResult loose =
      language.services.parser->parse("class B;", kNoCancel);
  const ttrans::Decl& alone = *loose.valueAs<ttrans::Unit>()->decls.front();
  TextTrace trace;
  TextBuilder w(trace);
  std::string text;
  w.traced(parsed.unit(), [&] {
    w.write("u", traced<&ttrans::Unit::decls>(empty.unit(), traced(alone, 7)));
    text = w.take();
    w.write(traced(parsed.unit(), "w"));
  });
  CHECK(text == "u7");
  CHECK(pieces(trace, text, parsed.text()) == Pieces{{0, "u7", "class A;"}});
  CHECK(w.take() == "w");
  CHECK(trace.regions.size() == 1);
  TextBuilder untraced;
  untraced.traced(parsed.unit(),
                  [&] { untraced.write(traced(parsed.unit(), "x")); });
  CHECK(untraced.take() == "x");
}

// Through a translator, the ranges are the document's.
void a_trace_names_the_document_text() {
  const TraceLanguage language(std::make_unique<ClassSigilTranslator>());
  const ParsedUnit parsed(language.services, "$A;");
  const ttrans::Decl& decl = *parsed.unit().decls.front();
  TextTrace trace;
  TextBuilder w(trace);
  w.write(traced(decl, traced<&ttrans::Decl::name>(decl, decl.name)));
  const std::string text = w.take();
  CHECK(pieces(trace, text, parsed.text()) ==
        Pieces{{0, "A", "$A;"}, {1, "A", "A"}});
  CHECK(places(trace) == Places{{{{0, 0}, {0, 3}}, {{0, 0}, {0, 1}}},
                                {{{0, 1}, {0, 2}}, {{0, 0}, {0, 1}}}});
}

// A traced part can not be written with a view of the builder's text.
void a_traced_part_is_not_written_with_the_text() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;");
  TextBuilder w;
  w.write("ab");
  CHECK(support::throws<std::logic_error>([&] {
    w.write(std::string_view(w.text()), traced(parsed.unit(), "c"));
  }));
  CHECK(w.text() == "ab");
}

int main() {
  CHECK(same_ranges(gen::CharClass::of(0, false, R"(\s)"), {{0x09, 0x0D},
                                                            {0x20, 0x20},
                                                            {0xA0, 0xA0},
                                                            {0x1680, 0x1680},
                                                            {0x2000, 0x200A},
                                                            {0x2028, 0x2029},
                                                            {0x202F, 0x202F},
                                                            {0x205F, 0x205F},
                                                            {0x3000, 0x3000},
                                                            {0xFEFF, 0xFEFF}}));
  CHECK(
      same_ranges(gen::CharClass::of(0, false, R"(\S)"), {{0, 0x08},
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
  CHECK(same_ranges(gen::CharClass::of(0, false, R"(\D)"),
                    {{0, 0x2F}, {0x3A, 0xD7FF}, {0xE000, 0x10FFFF}}));
  CHECK(same_ranges(gen::CharClass::of(0, false, R"(\u00e9-\u00ff\cA)"),
                    {{0x01, 0x01}, {0xE9, 0xFF}}));
  CHECK(same_ranges(gen::CharClass::of(0, false, R"(\u{e9}-\u{ff}\x41)"),
                    {{0x41, 0x41}, {0xE9, 0xFF}}));
  CHECK(
      same_ranges(gen::CharClass::of(0, true, R"(\w)"), {{0, 0x2F},
                                                         {0x3A, 0x40},
                                                         {0x5B, 0x5E},
                                                         {0x60, 0x60},
                                                         {0x7B, 0xD7FF},
                                                         {0xE000, 0x10FFFF}}));
  CHECK(!gen::CharClass::of(0, false, R"(\w)").invalid);
  CHECK(gen::CharClass::of(0, true, R"(\w)").invalid);
  CHECK(gen::CharClass::of(0, true, R"(\u{0}-\u{10FFFF})").ranges.empty());
  CHECK(gen::CharClass::of(0, true, R"(\u{0}-\u{10FFFF})").invalid);
  CHECK(
      same_ranges(gen::CharClass::of(
                      detail::cp_bit(unicode::Property::WhiteSpace), false, ""),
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
  utf8_ranges_cover_the_scalars_in_order();
  a_text_lowers_as_a_client_lowers_it();
  a_text_is_quoted_as_messages_show_it();
  a_builder_lays_out_its_parts();
  a_builder_joins_a_list();
  a_builder_hands_over_its_text();
  a_builder_writes_its_own_text();
  a_builder_stays_within_its_indentation();
  a_builder_goes_back_to_a_place();
  a_builder_traces_text_to_its_nodes();
  a_trace_follows_a_list_member();
  a_traced_region_holds_what_shows();
  a_cut_takes_its_regions_out();
  a_trace_ends_with_its_text();
  a_trace_names_the_document_text();
  a_traced_part_is_not_written_with_the_text();
  return test::report("text_test");
}
