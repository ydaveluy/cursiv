// The JSON text a writer makes: its commas, strings and numbers, whatever the
// size of the text.

#include "cursiv/utils/JsonWriter.hpp"

#include <cfenv>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/utils/JsonValue.hpp"
namespace {

using cursiv::JsonValue;
using cursiv::detail::JsonWriter;

template <class T>
std::string written(const T& value) {
  JsonWriter writer;
  writer.write(value);
  return std::string(writer.text());
}

std::string string_of(std::string_view text) {
  const std::string quoted = written(text);
  CHECK(quoted.size() >= 2 && quoted.front() == '"' && quoted.back() == '"');
  return quoted.substr(1, quoted.size() - 2);
}

void members_and_elements_are_separated() {
  JsonWriter writer;
  const auto object = writer.begin();
  writer.plainKey("empty");
  writer.endObject(writer.begin());
  writer.key("a \"key\"");
  const auto array = writer.begin();
  writer.element();
  writer.write(1);
  writer.element();
  writer.endArray(writer.begin());
  writer.element();
  writer.write(nullptr);
  writer.endArray(array);
  writer.plainKey("flag");
  writer.write(true);
  writer.endObject(object);
  CHECK(writer.text() == R"({"empty":{},"a \"key\"":[1,[],null],"flag":true})");
}

void a_header_fits_before_the_text() {
  JsonWriter writer(4);
  writer.write("body");
  std::string_view("head").copy(writer.headroom(), 4);
  CHECK(std::string_view(writer.headroom(), 10) == "head\"body\"");
  CHECK(writer.text() == "\"body\"");
  // It stays when the text grows.
  writer.element();
  writer.write(std::string(5000, 'x'));
  CHECK(std::string_view(writer.headroom(), 10) == "head\"body\"");
}

void strings_escape_quotes_backslashes_and_control_characters() {
  CHECK(string_of("a\"\\\b\f\n\r\t\x01\x1f\x7fz") ==
        "a\\\"\\\\\\b\\f\\n\\r\\t\\u0001\\u001F\x7fz");
  CHECK(string_of(std::string_view("\0", 1)) == "\\u0000");
  CHECK(string_of("").empty());
}

// A character is found at any place of a block, and any distance from the end.
void every_position_is_looked_at() {
  const std::pair<std::string_view, std::string_view> cases[] = {
      {"\"", "\\\""},           {"\n", "\\n"},
      {"\x1f", "\\u001F"},      {"\xC3\xA9", "\xC3\xA9"},
      {"\xFF", "\xEF\xBF\xBD"}, {"\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80"}};
  for (const auto& [raw, escaped] : cases)
    for (std::size_t before = 0; before < 20; ++before)
      for (std::size_t after = 0; after < 20; ++after) {
        const std::string head(before, 'a');
        const std::string tail(after, '~');
        CHECK(string_of(head + std::string(raw) + tail) ==
              head + std::string(escaped) + tail);
      }
}

// A scalar is written as it stands, each maximal ill-formed subpart as one
// U+FFFD: here a lone continuation byte, a lead cut short and a surrogate.
void strings_stay_utf8() {
  CHECK(string_of("\xC3\xA9\x80|\xE2\x82|\xED\xA0\x80") ==
        "\xC3\xA9\xEF\xBF\xBD|\xEF\xBF\xBD|"
        "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");
}

void a_text_that_grows_is_kept() {
  const std::string controls(5000, '\x01');
  std::string expected;
  for (std::size_t i = 0; i < controls.size(); ++i) expected += "\\u0001";
  CHECK(string_of(controls) == expected);

  JsonValue::Array array;
  std::string text;
  for (int i = 0; i < 5000; ++i) {
    array.emplace_back(i);
    text += (i == 0 ? "[" : ",") + std::to_string(i);
  }
  CHECK(written(JsonValue(std::move(array))) == text + ']');
}

void integers_have_all_their_digits() {
  CHECK(written(0) == "0");
  for (std::int64_t power = 1; power <= 1'000'000'000'000; power *= 10)
    for (const std::int64_t value : {power - 1, power, power + 1, power * 5}) {
      CHECK(written(value) == std::to_string(value));
      CHECK(written(-value) == std::to_string(-value));
    }
  CHECK(written(std::numeric_limits<std::int64_t>::min()) ==
        "-9223372036854775808");
  CHECK(written(std::numeric_limits<std::uint64_t>::max()) ==
        "18446744073709551615");
  CHECK(written(static_cast<signed char>(-128)) == "-128");
}

void numbers_read_back_as_written() {
  CHECK(written(3.5) == "3.5" && written(0.1) == "0.1");
  CHECK(written(2.0) == "2" && written(-0x1p53) == "-9007199254740992");
  CHECK(written(1e300) == "1e+300");
  for (const double value : {0.1 + 0.2, 1.0 / 3, 5e-324, 0x1p53 + 2, 1e23,
                             std::numeric_limits<double>::max()})
    CHECK(JsonValue::parse(written(value)).number() == value);
}

// The digits do not depend on how the program rounds.
void numbers_ignore_the_rounding_mode() {
  constexpr double kValue = -1.0302929910412761e+85;
  const std::string nearest = written(kValue);
#ifdef FE_UPWARD
  std::fesetround(FE_UPWARD);
  const std::string upward = written(kValue);
  std::fesetround(FE_TONEAREST);
  CHECK(upward == nearest);
#endif
  CHECK(JsonValue::parse(nearest).number() == kValue);
}

void a_number_json_cannot_spell_is_null() {
  CHECK(written(std::numeric_limits<double>::quiet_NaN()) == "null");
  CHECK(written(-std::numeric_limits<double>::infinity()) == "null");
}

}  // namespace

int main() {
  members_and_elements_are_separated();
  a_header_fits_before_the_text();
  strings_escape_quotes_backslashes_and_control_characters();
  every_position_is_looked_at();
  strings_stay_utf8();
  a_text_that_grows_is_kept();
  integers_have_all_their_digits();
  numbers_read_back_as_written();
  numbers_ignore_the_rounding_mode();
  a_number_json_cannot_spell_is_null();
  return cursiv::test::report("JsonWriter_test");
}
