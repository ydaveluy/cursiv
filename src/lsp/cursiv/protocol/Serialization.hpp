#pragma once

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::lsp {

// Lists the properties of a structure to a visitor.
template <class T>
struct Properties;

// How a type goes to JSON and back:
//   write    writes a value
//   read     fills a value just made, or throws a `JsonError`
//   accepts  whether JSON has the shape of the type, to choose the
//            alternative of a union
// This one is for the structures.
template <class T>
struct Serializer;

template <class T>
void writeJson(const T& value, detail::JsonWriter& writer) {
  Serializer<T>::write(value, writer);
}

template <class T>
void readJson(JsonValue&& json, T& value) {
  Serializer<T>::read(std::move(json), value);
}

}  // namespace cursiv::lsp

namespace cursiv::detail {

// What an empty property is left out for.
template <class T>
struct Omittable : std::false_type {};
template <class T>
struct Omittable<std::optional<T>> : std::true_type {
  using Value = T;
  static T& make(std::optional<T>& property) { return property.emplace(); }
};
template <class T>
struct Omittable<std::unique_ptr<T>> : std::true_type {
  using Value = T;
  static T& make(std::unique_ptr<T>& property) {
    property = std::make_unique<T>();
    return *property;
  }
};

// The visitors of `Properties`. They get the key and the member of each
// property: a `nullable` one is written as null when it is empty, and a
// `literal` one has a single value.

template <class Struct>
struct PropertyWriter {
  const Struct& value;
  JsonWriter& writer;

  template <class T>
  void operator()(std::string_view key, T Struct::* member) {
    const T& property = value.*member;
    if constexpr (Omittable<T>::value) {
      if (property) write(key, *property);
    } else {
      write(key, property);
    }
  }
  template <class T>
  void nullable(std::string_view key, T Struct::* member) {
    write(key, value.*member);
  }
  void literal(std::string_view key, std::string_view only) {
    writer.plainKey(key);
    writer.write(only);
  }

 private:
  template <class T>
  void write(std::string_view key, const T& property) {
    writer.plainKey(key);
    lsp::writeJson(property, writer);
  }
};

[[noreturn]] inline void refuse(const char* reason) { throw JsonError(reason); }

// The whole number from `min` to `max` that JSON holds, as 1 or as 1.0.
inline std::int64_t whole_number(const JsonValue& json, std::int64_t min,
                                 std::int64_t max) {
  if (json.isInteger()) {
    const std::int64_t integer = json.integer();
    if (integer >= min && integer <= max) return integer;
  } else {
    const double number = json.number();
    if (number >= static_cast<double>(min) &&
        number <= static_cast<double>(max) && std::trunc(number) == number)
      return static_cast<std::int64_t>(number);
  }
  refuse("JSON number is outside the expected range");
}

inline bool holds_literal(const JsonValue& json, std::string_view only) {
  return json.isString() && json.string() == only;
}

// Reads a property of any structure, out of line: one function per type of
// property.
template <class T>
CURSIV_NOINLINE void read_property(JsonValue::Object& json,
                                   std::string_view key, T& property) {
  if constexpr (Omittable<T>::value) {
    using Value = typename Omittable<T>::Value;
    auto* const found = json.find(key);
    // A null leaves the property out, unless null is one of its values.
    if (found == nullptr ||
        (found->isNull() && !lsp::Serializer<Value>::accepts(*found)))
      return;
    lsp::readJson(std::move(*found), Omittable<T>::make(property));
  } else {
    lsp::readJson(std::move(json.at(key)), property);
  }
}

template <class Struct>
struct PropertyReader {
  JsonValue::Object& json;
  Struct& value;

  template <class T>
  void operator()(std::string_view key, T Struct::* member) {
    read_property(json, key, value.*member);
  }
  template <class T>
  void nullable(std::string_view key, T Struct::* member) {
    read_property(json, key, value.*member);
  }
  void literal(std::string_view key, std::string_view only) {
    if (holds_literal(json.at(key), only)) return;
    std::string reason = "JSON value of '";
    reason.append(key).append("' is not '").append(only).append("'");
    refuse(reason.c_str());
  }
};

// Only the properties a structure must have tell it from another.
struct PropertyMatcher {
  const JsonValue::Object& json;
  bool matches = true;

  template <class Struct, class T>
  void operator()(std::string_view key, T Struct::* member) {
    if constexpr (!Omittable<T>::value) nullable(key, member);
  }
  template <class Struct, class T>
  void nullable(std::string_view key, T Struct::*) {
    const auto* const found = matches ? json.find(key) : nullptr;
    matches = found && lsp::Serializer<T>::accepts(*found);
  }
  void literal(std::string_view key, std::string_view only) {
    const auto* const found = matches ? json.find(key) : nullptr;
    matches = found && holds_literal(*found, only);
  }
};

}  // namespace cursiv::detail

namespace cursiv::lsp {

template <class T>
struct Serializer {
  static void write(const T& value, detail::JsonWriter& writer) {
    const auto object = writer.begin();
    detail::PropertyWriter<T> properties{value, writer};
    Properties<T>::visit(properties);
    writer.endObject(object);
  }
  static void read(JsonValue&& json, T& value) {
    detail::PropertyReader<T> properties{json.object(), value};
    Properties<T>::visit(properties);
  }
  static bool accepts(const JsonValue& json) {
    if (!json.isObject()) return false;
    detail::PropertyMatcher properties{json.object()};
    Properties<T>::visit(properties);
    return properties.matches;
  }
};

template <>
struct Serializer<std::nullptr_t> {
  static void write(std::nullptr_t, detail::JsonWriter& writer) {
    writer.write(nullptr);
  }
  static void read(JsonValue&& json, std::nullptr_t&) {
    if (!json.isNull()) detail::refuse("JSON value is not null");
  }
  static bool accepts(const JsonValue& json) { return json.isNull(); }
};

template <>
struct Serializer<bool> {
  static void write(bool value, detail::JsonWriter& writer) {
    writer.write(value);
  }
  static void read(JsonValue&& json, bool& value) { value = json.boolean(); }
  static bool accepts(const JsonValue& json) { return json.isBoolean(); }
};

template <std::integral T>
  requires(sizeof(T) <= 4)
struct Serializer<T> {
  static void write(T value, detail::JsonWriter& writer) {
    writer.write(value);
  }
  static void read(JsonValue&& json, T& value) {
    using Limits = std::numeric_limits<T>;
    value = static_cast<T>(
        detail::whole_number(json, Limits::min(), Limits::max()));
  }
  static bool accepts(const JsonValue& json) { return json.isNumber(); }
};

template <class T>
  requires std::is_enum_v<T>
struct Serializer<T> {
  using Number = std::underlying_type_t<T>;
  static void write(T value, detail::JsonWriter& writer) {
    writer.write(static_cast<Number>(value));
  }
  static void read(JsonValue&& json, T& value) {
    Number number{};
    readJson(std::move(json), number);
    value = static_cast<T>(number);
  }
  static bool accepts(const JsonValue& json) { return json.isNumber(); }
};

template <>
struct Serializer<double> {
  static void write(double value, detail::JsonWriter& writer) {
    writer.write(value);
  }
  static void read(JsonValue&& json, double& value) { value = json.number(); }
  static bool accepts(const JsonValue& json) { return json.isNumber(); }
};

template <>
struct Serializer<std::string> {
  static void write(const std::string& value, detail::JsonWriter& writer) {
    writer.write(value);
  }
  static void read(JsonValue&& json, std::string& value) {
    value = std::move(json.string());
  }
  static bool accepts(const JsonValue& json) { return json.isString(); }
};

template <>
struct Serializer<JsonValue> {
  static void write(const JsonValue& value, detail::JsonWriter& writer) {
    writer.write(value);
  }
  static void read(JsonValue&& json, JsonValue& value) {
    value = std::move(json);
  }
  static bool accepts(const JsonValue&) { return true; }
};

template <>
struct Serializer<JsonValue::Object> {
  static void write(const JsonValue::Object& values,
                    detail::JsonWriter& writer) {
    const auto object = writer.begin();
    for (const auto& [key, value] : values) {
      writer.key(key);
      writer.write(value);
    }
    writer.endObject(object);
  }
  static void read(JsonValue&& json, JsonValue::Object& values) {
    values = std::move(json.object());
  }
  static bool accepts(const JsonValue& json) { return json.isObject(); }
};

template <class T>
struct Serializer<std::vector<T>> {
  static void write(const std::vector<T>& values, detail::JsonWriter& writer) {
    const auto array = writer.begin();
    for (const T& value : values) {
      writer.element();
      writeJson(value, writer);
    }
    writer.endArray(array);
  }
  static void read(JsonValue&& json, std::vector<T>& values) {
    auto& array = json.array();
    values = std::vector<T>(array.size());
    auto value = values.begin();
    for (JsonValue& item : array) readJson(std::move(item), *value++);
  }
  static bool accepts(const JsonValue& json) {
    return json.isArray() &&
           std::ranges::all_of(json.array(), Serializer<T>::accepts);
  }
};

template <class T>
struct Serializer<std::unordered_map<std::string, T>> {
  using Map = std::unordered_map<std::string, T>;
  static void write(const Map& values, detail::JsonWriter& writer) {
    const auto object = writer.begin();
    for (const auto& [key, value] : values) {
      writer.key(key);
      writeJson(value, writer);
    }
    writer.endObject(object);
  }
  static void read(JsonValue&& json, Map& values) {
    auto& object = json.object();
    values.reserve(object.size());
    for (auto& [key, value] : object)
      readJson(std::move(value), values[std::move(key)]);
  }
  static bool accepts(const JsonValue& json) { return json.isObject(); }
};

template <class... Ts>
struct Serializer<std::tuple<Ts...>> {
  static void write(const std::tuple<Ts...>& values,
                    detail::JsonWriter& writer) {
    const auto array = writer.begin();
    std::apply(
        [&writer](const Ts&... items) {
          ((writer.element(), writeJson(items, writer)), ...);
        },
        values);
    writer.endArray(array);
  }
  static void read(JsonValue&& json, std::tuple<Ts...>& values) {
    auto& array = json.array();
    if (array.size() != sizeof...(Ts))
      detail::refuse("JSON array has not the expected size");
    std::apply(
        [item = array.begin()](Ts&... items) mutable {
          (readJson(std::move(*item++), items), ...);
        },
        values);
  }
  static bool accepts(const JsonValue& json) {
    if (!json.isArray() || json.array().size() != sizeof...(Ts)) return false;
    auto item = json.array().begin();
    return (Serializer<Ts>::accepts(*item++) && ...);
  }
};

// JSON is read as the first alternative that accepts it.
template <class... Ts>
struct Serializer<std::variant<Ts...>> {
  static void write(const std::variant<Ts...>& value,
                    detail::JsonWriter& writer) {
    std::visit([&writer](const auto& held) { writeJson(held, writer); }, value);
  }
  static void read(JsonValue&& json, std::variant<Ts...>& value) {
    if (!(readAs<Ts>(json, value) || ...))
      detail::refuse("JSON value is of none of the expected types");
  }
  static bool accepts(const JsonValue& json) {
    return (Serializer<Ts>::accepts(json) || ...);
  }

 private:
  template <class T>
  static bool readAs(JsonValue& json, std::variant<Ts...>& value) {
    if (!Serializer<T>::accepts(json)) return false;
    readJson(std::move(json), value.template emplace<T>());
    return true;
  }
};

// A value or null.
template <class T>
struct Serializer<std::optional<T>> {
  static void write(const std::optional<T>& value, detail::JsonWriter& writer) {
    if (value)
      writeJson(*value, writer);
    else
      writer.write(nullptr);
  }
  static void read(JsonValue&& json, std::optional<T>& value) {
    if (json.isNull())
      value.reset();
    else
      readJson(std::move(json), value.emplace());
  }
  static bool accepts(const JsonValue& json) {
    return json.isNull() || Serializer<T>::accepts(json);
  }
};

}  // namespace cursiv::lsp
