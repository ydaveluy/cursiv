#include "cursiv/utils/JsonWriter.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string_view>
#include <utility>

#include "cursiv/utils/JsonString.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Utf8.hpp"

namespace cursiv::detail {
namespace {

// What a string holds in place of a quote, a backslash or a control character.
char* write_escape(char* out, char c) {
  // The letter of each control character, `u` for those written as a number.
  constexpr std::string_view letters = "uuuuuuuubtnufruuuuuuuuuuuuuuuuuu";
  constexpr std::string_view hex = "0123456789ABCDEF";
  const auto code = static_cast<unsigned char>(c);
  const char letter = code < letters.size() ? letters[code] : c;
  *out++ = '\\';
  *out++ = letter;
  if (letter == 'u') {
    *out++ = '0';
    *out++ = '0';
    *out++ = hex[code >> 4];
    *out++ = hex[code & 15];
  }
  return out;
}

}  // namespace

void JsonWriter::grow(std::size_t count) {
  const std::size_t size = begin();
  // Four times larger, so that at most a third of the text is copied again.
  const std::size_t capacity = std::max(
      static_cast<std::size_t>(_end - _buffer.get()) * 4, size + count);
  auto larger = std::make_unique_for_overwrite<char[]>(capacity);
  std::memcpy(larger.get(), _buffer.get(), size);
  _buffer = std::move(larger);
  _next = _buffer.get() + size;
  _end = _buffer.get() + capacity;
}

char* JsonWriter::write_digits(char* out, std::uint64_t value) {
  if (value >= 100) out = write_digits(out, value / 100);
  const auto last = static_cast<unsigned>(value % 100);
  if (value >= 10) *out++ = static_cast<char>('0' + last / 10);
  *out++ = static_cast<char>('0' + last % 10);
  return out;
}

void JsonWriter::write(std::string_view value) {
  constexpr std::size_t slack = 16;  // The quotes, and one block or escape.
  const char* in = value.data();
  const char* const end = in + value.size();
  char* out = room(value.size() + slack);
  *out++ = '"';
  while (true) {
    // A block is copied whole, and kept up to its first special byte.
    for (int plain = 8; plain == 8 && end - in >= 8;) {
      std::memcpy(out, in, 8);
      plain = json_special_byte<true>(in);
      in += plain;
      out += plain;
    }
    while (in != end && !json_special<true>(*in)) *out++ = *in++;
    if (in == end) break;
    const Utf8Step step = utf8_step(in, static_cast<std::size_t>(end - in));
    if (step.bytes == 1 && step.wellFormed)
      out = write_escape(out, *in);
    else if (step.wellFormed)
      out = std::copy_n(in, step.bytes, out);
    else
      out += std::string_view("\xEF\xBF\xBD").copy(out, 3);
    in += step.bytes;
    _next = out;
    out = room(static_cast<std::size_t>(end - in) + slack);
  }
  *out++ = '"';
  _next = out;
}

void JsonWriter::write(double value) {
  if (!std::isfinite(value)) return write(nullptr);
  // A whole number is written as one, as far as doubles tell each from the
  // next.
  if (std::trunc(value) == value && std::abs(value) <= 0x1p53)
    return write(static_cast<long long>(value));
  // The fewest digits, from 15 on, that read back as the same value.
  char text[32];
  int size = 0;
  for (int digits = 15; digits <= 17; ++digits) {
    size = std::snprintf(text, sizeof text, "%.*g", digits, value);
    if (std::strtod(text, nullptr) == value) break;
  }
  // The program's locale may have another decimal point.
  std::replace(text, text + size, ',', '.');
  put(std::string_view(text, static_cast<std::size_t>(size)));
}

void JsonWriter::write_value(const JsonValue& value) {
  if (value.isString()) {
    write(value.string());
  } else if (value.isObject()) {
    const auto start = begin();
    for (const auto& [name, member] : value.object()) {
      key(name);
      write_value(member);
    }
    endObject(start);
  } else if (value.isArray()) {
    const auto start = begin();
    for (const JsonValue& item : value.array()) {
      element();
      write_value(item);
    }
    endArray(start);
  } else if (value.isInteger()) {
    write(value.integer());
  } else if (value.isNumber()) {
    write(value.number());
  } else if (value.isBoolean()) {
    write(value.boolean());
  } else {
    write(nullptr);
  }
}

}  // namespace cursiv::detail
