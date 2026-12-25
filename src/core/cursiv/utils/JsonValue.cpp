#include "cursiv/utils/JsonValue.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "cursiv/utils/JsonWriter.hpp"

namespace cursiv {
namespace {

template <class T, class Variant>
auto& get(Variant& value, const char* type) {
  if (auto* const held = std::get_if<T>(&value)) return *held;
  throw JsonError(std::string("JSON value is not ") + type);
}

bool same_number(std::int64_t integer, double number) noexcept {
  return number >= -0x1p63 && number < 0x1p63 && std::trunc(number) == number &&
         static_cast<std::int64_t>(number) == integer;
}

}  // namespace

JsonObject::JsonObject() noexcept = default;
JsonObject::JsonObject(std::initializer_list<JsonMember> members)
    : _members(members) {}
JsonObject::JsonObject(const JsonObject&) = default;
JsonObject::JsonObject(JsonObject&&) noexcept = default;
JsonObject& JsonObject::operator=(JsonObject other) noexcept {
  _members = std::move(other._members);
  return *this;
}
JsonObject::~JsonObject() = default;

void JsonObject::reserve(std::size_t size) { _members.reserve(size); }

const JsonValue* JsonObject::find(std::string_view key) const noexcept {
  const auto it = std::ranges::find(_members, key, &JsonMember::key);
  return it == _members.end() ? nullptr : &it->value;
}

JsonValue* JsonObject::find(std::string_view key) noexcept {
  return const_cast<JsonValue*>(std::as_const(*this).find(key));
}

const JsonValue& JsonObject::at(std::string_view key) const {
  if (const auto* const value = find(key)) return *value;
  throw JsonError("JSON object does not contain key '" + std::string(key) +
                  '\'');
}

JsonValue& JsonObject::at(std::string_view key) {
  return const_cast<JsonValue&>(std::as_const(*this).at(key));
}

JsonValue& JsonObject::operator[](std::string_view key) {
  auto* const value = find(key);
  return value ? *value : append(std::string(key), {});
}

JsonValue& JsonObject::append(std::string key, JsonValue value) {
  return _members.emplace_back(std::move(key), std::move(value)).value;
}

bool JsonObject::operator==(const JsonObject& other) const noexcept {
  return std::is_permutation(
      begin(), end(), other.begin(), other.end(),
      [](const JsonMember& left, const JsonMember& right) {
        return left.key == right.key && left.value == right.value;
      });
}

bool JsonValue::boolean() const { return get<bool>(_value, "a boolean"); }
std::int64_t JsonValue::integer() const {
  return get<std::int64_t>(_value, "an integer");
}
double JsonValue::number() const {
  return isInteger() ? static_cast<double>(integer())
                     : get<double>(_value, "a number");
}
const std::string& JsonValue::string() const {
  return get<std::string>(_value, "a string");
}
std::string& JsonValue::string() {
  return get<std::string>(_value, "a string");
}
const JsonValue::Array& JsonValue::array() const {
  return get<Array>(_value, "an array");
}
JsonValue::Array& JsonValue::array() { return get<Array>(_value, "an array"); }
const JsonValue::Object& JsonValue::object() const {
  return get<Object>(_value, "an object");
}
JsonValue::Object& JsonValue::object() {
  return get<Object>(_value, "an object");
}

bool JsonValue::operator==(const JsonValue& other) const noexcept {
  if (_value.index() == other._value.index()) return _value == other._value;
  if (!isNumber() || !other.isNumber()) return false;
  return isInteger() ? same_number(integer(), other.number())
                     : same_number(other.integer(), number());
}

std::string JsonValue::toJsonString() const {
  detail::JsonWriter writer;
  writer.write(*this);
  return std::string(writer.text());
}

}  // namespace cursiv
