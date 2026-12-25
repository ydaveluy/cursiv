// `JsonValue::parse`: the values it reads, and the texts it refuses with the
// offset it stopped at.

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/utils/JsonValue.hpp"
namespace {

using cursiv::JsonError;
using cursiv::JsonValue;
using Array = JsonValue::Array;
using Object = JsonValue::Object;

std::string error_of(std::string_view text) {
  try {
    (void)JsonValue::parse(text);
  } catch (const JsonError& error) {
    return error.what();
  }
  return {};
}

void literals_and_numbers() {
  const std::pair<std::string_view, JsonValue> cases[] = {
      {"null", nullptr},
      {"true", true},
      {"false", false},
      {"0", 0},
      {"-0", 0},
      {"-42", -42},
      {"9223372036854775807", std::numeric_limits<std::int64_t>::max()},
      {"-9223372036854775808", std::numeric_limits<std::int64_t>::min()},
      {"18446744073709551616", 0x1p64},
      {"0.5", 0.5},
      {"-2.5", -2.5},
      {"1.0", 1},
      {"1E2", 100},
      {"1.5e+3", 1500},
      {"-1.5e-3", -0.0015}};
  for (const auto& [text, value] : cases)
    CHECK(JsonValue::parse(text) == value);
  CHECK(JsonValue::parse("7").isInteger());
  CHECK(!JsonValue::parse("1.0").isInteger());
}

void strings() {
  const std::pair<std::string_view, std::string_view> cases[] = {
      {R"("")", ""},
      {R"("hello, world: a long one")", "hello, world: a long one"},
      {R"("\b\t\n\f\r\"\\\/")", "\b\t\n\f\r\"\\/"},
      {R"("a\tb\nc\\d\"e")", "a\tb\nc\\d\"e"},
      {R"("\u0041\u00e9\u4E2d")", "A\xC3\xA9\xE4\xB8\xAD"},
      {R"("\u0000")", std::string_view("\0", 1)},
      {R"("\uD83D\uDE00")", "\xF0\x9F\x98\x80"},
      {R"("\uD800\uDC00\uDBFF\uDFFF")", "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF"},
      // A surrogate without its pair is no character.
      {R"("\uD800")", "\xEF\xBF\xBD"},
      {R"("\uD800\n")", "\xEF\xBF\xBD\n"},
      {R"("\uD800\u0041")",
       "\xEF\xBF\xBD"
       "A"},
      {R"("\uDC00\uD800")", "\xEF\xBF\xBD\xEF\xBF\xBD"},
      {R"("\uD800\uD83D\uDE00")", "\xEF\xBF\xBD\xF0\x9F\x98\x80"}};
  for (const auto& [text, value] : cases)
    CHECK(JsonValue::parse(text).string() == value);
}

// The end of a string is found at any place of a block.
void strings_of_every_length() {
  for (std::size_t size = 0; size < 40; ++size) {
    const std::string text(size, 'a');
    CHECK(JsonValue::parse('"' + text + '"').string() == text);
    CHECK(JsonValue::parse('"' + text + "\\n" + text + '"').string() ==
          text + '\n' + text);
    CHECK(error_of('"' + text) == "Unmatched '\"' at offset 0");
  }
}

void arrays_and_objects() {
  CHECK(JsonValue::parse("[]") == JsonValue(Array{}));
  CHECK(JsonValue::parse("{}") == JsonValue(Object{}));
  CHECK(JsonValue::parse(R"([1,"two",[true,null]])") ==
        JsonValue(Array{1, "two", JsonValue(Array{true, nullptr})}));
  CHECK(JsonValue::parse(" \t\n { \"a\" : 1 , \"b\" : [ 1 , 2 ] } \r\n") ==
        JsonValue(Object{{"a", 1}, {"b", Array{1, 2}}}));
  // The first member of a repeated key is the one found.
  CHECK(JsonValue::parse(R"({"a":1,"a":2})").field("a")->integer() == 1);
  const auto repeated = JsonValue::parse(R"({"a":1,"a":1})");
  const auto other = JsonValue::parse(R"({"a":1,"b":2})");
  CHECK(repeated != other && other != repeated);
}

// The items read so far stay right while an array or an object grows.
void arrays_and_objects_of_every_length() {
  std::string array;
  std::string object;
  for (int size = 1; size < 20; ++size) {
    const auto number = std::to_string(size);
    const auto item =
        "[" + number + ",{\"key\":\"the text of " + number + "\"}]";
    array += (size == 1 ? "" : ",") + item;
    object += (size == 1 ? "\"" : ",\"") + number + "\":" + item;
    CHECK(JsonValue::parse('[' + array + ']').toJsonString() ==
          '[' + array + ']');
    CHECK(JsonValue::parse('{' + object + '}').toJsonString() ==
          '{' + object + '}');
  }
}

void refused_texts_name_their_offset() {
  const std::pair<std::string_view, std::string_view> cases[] = {
      {"", "Unexpected end of input at offset 0"},
      {"{", "Unexpected end of input at offset 1"},
      {"[", "Unexpected end of input at offset 1"},
      {"\"a\nb\"", "Unmatched '\"' at offset 0"},
      {"\"a\tb\"", "Unescaped control character at offset 2"},
      {std::string_view("\"a\0b\"", 5),
       "Unescaped control character at offset 2"},
      {R"({"a" 1})", "Expected ':' at offset 5"},
      {R"({"key")", "Expected ':' at offset 6"},
      {R"({"a":1 "b":2})", "Expected ',' at offset 7"},
      {R"({"a":1,})", "Trailing ',' at offset 6"},
      {"[1 2]", "Expected ',' at offset 3"},
      {"[1,]", "Trailing ',' at offset 2"},
      {"{a:1}", "Expected string at offset 1"},
      {"true false", "Trailing characters at offset 5"},
      {std::string_view("true\0", 5), "Trailing characters at offset 4"},
      {"#", "Unexpected '#' at offset 0"},
      {"nul", "Unexpected 'nul' at offset 0"},
      {"True", "Unexpected 'True' at offset 0"},
      {"truefoo", "Unexpected 'truefoo' at offset 0"},
      {"\vtrue", "Unexpected '\v' at offset 0"},
      {"1.2.3", "Invalid number value '1.2.3' at offset 0"},
      {"1e", "Invalid number value '1e' at offset 0"},
      {"1e+", "Invalid number value '1e+' at offset 0"},
      {"-", "Invalid number value '-' at offset 0"},
      {"01", "Invalid number value '01' at offset 0"},
      {"-01", "Invalid number value '-01' at offset 0"},
      {"-.1", "Invalid number value '-.1' at offset 0"},
      {"1.", "Invalid number value '1.' at offset 0"},
      {"1e999", "Invalid number value '1e999' at offset 0"},
      {R"("\q")", R"(Invalid escape sequence '\q' at offset 1)"},
      {R"("\u12")", R"(Invalid escape sequence '\u12' at offset 1)"},
      {R"("\u12zz")", R"(Invalid escape sequence '\u12zz' at offset 1)"},
      {R"("\u+123")", R"(Invalid escape sequence '\u+123' at offset 1)"},
      {"\"\\", R"(Invalid escape sequence '\' at offset 1)"}};
  for (const auto& [text, error] : cases) CHECK(error_of(text) == error);
}

void nesting_has_a_limit() {
  const auto nested = [](std::size_t depth) {
    return std::string(depth, '[') + std::string(depth, ']');
  };
  CHECK(error_of(nested(512)).empty());
  CHECK(error_of(nested(513)) ==
        "Maximum JSON nesting depth exceeded at offset 513");
}

}  // namespace

int main() {
  literals_and_numbers();
  strings();
  strings_of_every_length();
  arrays_and_objects();
  arrays_and_objects_of_every_length();
  refused_texts_name_their_offset();
  nesting_has_a_limit();
  return cursiv::test::report("JsonParser_test");
}
