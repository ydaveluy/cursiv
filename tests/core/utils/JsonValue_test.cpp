// A JSON value: its types and lookups, its comparison, and what an assignment
// may read from.

#include "cursiv/utils/JsonValue.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "cursiv/Check.hpp"
namespace {

using cursiv::JsonError;
using cursiv::JsonValue;

template <class Call>
std::string error_of(Call call) {
  try {
    call();
  } catch (const JsonError& error) {
    return error.what();
  }
  return {};
}

void a_value_keeps_the_type_it_is_built_from() {
  CHECK(JsonValue().isNull() && JsonValue(nullptr).isNull());
  CHECK(JsonValue(true).isBoolean() && !JsonValue(true).isNumber());
  CHECK(JsonValue(7).isInteger() && JsonValue(7).isNumber());
  CHECK(JsonValue(1.5).isNumber() && !JsonValue(1.5).isInteger());
  CHECK(JsonValue("a").isString() && JsonValue(std::string("a")).isString());
  CHECK(JsonValue(std::string_view("ab", 1)).string() == "a");
  CHECK(JsonValue(JsonValue::Array{1, "b"}).array().size() == 2);
  CHECK(JsonValue(JsonValue::Object{{"a", 1}}).object().at("a").integer() == 1);
  // No pointer becomes a boolean.
  static_assert(!std::is_constructible_v<JsonValue, const int*>);
}

void an_integer_past_64_signed_bits_becomes_a_double() {
  constexpr auto max = std::numeric_limits<std::int64_t>::max();
  CHECK(JsonValue(max).integer() == max);
  CHECK(JsonValue(static_cast<std::uint64_t>(max)).isInteger());
  const JsonValue past(std::numeric_limits<std::uint64_t>::max());
  CHECK(!past.isInteger() && past.number() == 0x1p64);
}

void reading_another_type_throws() {
  const JsonValue text("a");
  CHECK(error_of([&] { (void)text.boolean(); }) ==
        "JSON value is not a boolean");
  CHECK(error_of([&] { (void)text.integer(); }) ==
        "JSON value is not an integer");
  CHECK(error_of([&] { (void)text.number(); }) == "JSON value is not a number");
  CHECK(error_of([&] { (void)text.array(); }) == "JSON value is not an array");
  CHECK(error_of([&] { (void)text.object(); }) ==
        "JSON value is not an object");
  CHECK(error_of([&] { (void)JsonValue(1).string(); }) ==
        "JSON value is not a string");
  CHECK(JsonValue(2).number() == 2.0);
}

void an_object_keeps_the_order_of_its_members() {
  JsonValue::Object object;
  CHECK(object.empty());
  object["b"] = 1;
  object["a"] = 2;
  object["b"] = 3;
  CHECK(object.size() == 2);
  CHECK(JsonValue(object).toJsonString() == R"({"b":3,"a":2})");
  CHECK(object.contains("a") && !object.contains("c"));
}

void a_missing_key_is_null_or_an_error() {
  const JsonValue value(JsonValue::Object{{"a", 1}});
  CHECK(value.field("a") && value.field("a")->integer() == 1);
  CHECK(!value.field("b") && !JsonValue(1).field("a"));
  CHECK(!value.object().find("b"));
  CHECK(error_of([&] { (void)value.object().at("b"); }) ==
        "JSON object does not contain key 'b'");
}

void numbers_compare_by_value() {
  CHECK(JsonValue(1) == JsonValue(1.0) && JsonValue(1.0) == JsonValue(1));
  CHECK(JsonValue(1) != JsonValue(1.5) && JsonValue(1) != JsonValue(true));
  // The double nearest to this integer is the next one.
  constexpr std::int64_t wide = (std::int64_t{1} << 53) + 1;
  CHECK(JsonValue(wide) != JsonValue(static_cast<double>(wide)));
  CHECK(JsonValue(std::numeric_limits<std::int64_t>::max()) !=
        JsonValue(0x1p63));
}

void the_order_of_members_does_not_count_in_a_comparison() {
  using Object = JsonValue::Object;
  CHECK(Object({{"a", 1}, {"b", 2}}) == Object({{"b", 2}, {"a", 1}}));
  CHECK(Object({{"a", 1}, {"b", 2}}) != Object({{"b", 1}, {"a", 2}}));
  CHECK(Object({{"a", 1}}) != Object({{"a", 1}, {"b", 2}}));
  CHECK(JsonValue(JsonValue::Array{1, 2}) != JsonValue(JsonValue::Array{2, 1}));
}

void assignment_can_extract_an_owned_child() {
  JsonValue integer(JsonValue::Object{{"child", 7}});
  integer = integer.object().at("child");
  CHECK(integer.isInteger() && integer.integer() == 7);

  JsonValue object(
      JsonValue::Object{{"child", JsonValue::Object{{"leaf", 9}}}});
  object = object.object().at("child");
  CHECK(object.toJsonString() == R"({"leaf":9})");

  const std::string payload(128, 'x');
  const JsonValue::Object child{{"leaf", 9}, {"next", payload}};
  JsonValue::Object members{{"child", child}, {"other", 1}};
  members = members.at("child").object();
  CHECK(members == child);

  JsonValue text(JsonValue::Object{{"child", payload}});
  text = std::move(text.object().at("child"));
  CHECK(text.isString() && text.string() == payload);

  JsonValue array(JsonValue::Array{JsonValue::Array{1, 2}});
  array = std::move(array.array().front());
  CHECK(array.toJsonString() == "[1,2]");

  JsonValue copy = array;
  array = copy;
  CHECK(array.toJsonString() == "[1,2]");
  array = std::move(copy);
  CHECK(array.toJsonString() == "[1,2]");
}

}  // namespace

int main() {
  a_value_keeps_the_type_it_is_built_from();
  an_integer_past_64_signed_bits_becomes_a_double();
  reading_another_type_throws();
  an_object_keeps_the_order_of_its_members();
  a_missing_key_is_null_or_an_error();
  numbers_compare_by_value();
  the_order_of_members_does_not_count_in_a_comparison();
  assignment_can_extract_an_owned_child();
  return cursiv::test::report("JsonValue_test");
}
