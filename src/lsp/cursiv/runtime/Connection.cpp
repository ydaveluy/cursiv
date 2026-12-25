#include "cursiv/runtime/Connection.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "cursiv/rpc/ByteStream.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"

namespace cursiv::detail {
namespace {

// The longest header `write` puts before a message.
constexpr std::size_t kHeaderRoom = 40;

std::string_view trimmed(std::string_view text) {
  constexpr std::string_view spaces = " \t\r";
  text.remove_prefix(std::min(text.find_first_not_of(spaces), text.size()));
  return text.substr(0, text.find_last_not_of(spaces) + 1);
}

bool is_content_length(std::string_view name) {
  return std::ranges::equal(
      name, std::string_view("content-length"), {}, [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
      });
}

// Reads a header, of which only the length counts. Nothing when the input ends
// before it does.
std::optional<std::size_t> read_header(ByteStream& stream) {
  std::optional<std::size_t> length;
  for (std::string line; stream.readLine(line);) {
    const std::string_view field = trimmed(line);
    if (field.empty()) {
      if (!length) throw std::runtime_error("a message header has no length");
      return length;
    }
    const std::size_t colon = field.find(':');
    if (colon == std::string_view::npos)
      throw std::runtime_error("a message header has a line without ':'");
    if (!is_content_length(trimmed(field.substr(0, colon)))) continue;
    const std::string_view digits = trimmed(field.substr(colon + 1));
    const char* const end = digits.data() + digits.size();
    const auto [stop, error] =
        std::from_chars(digits.data(), end, length.emplace());
    if (error != std::errc{} || stop != end)
      throw std::runtime_error("a message header has an invalid length");
  }
  return std::nullopt;
}

}  // namespace

std::optional<JsonValue> Connection::read() {
  const std::optional<std::size_t> length = read_header(_stream);
  if (!length) return std::nullopt;
  const auto text = std::make_unique_for_overwrite<char[]>(*length);
  if (!_stream.read({text.get(), *length}) || _stream.sendFailed())
    return std::nullopt;
  return JsonValue::parse({text.get(), *length});
}

JsonWriter Connection::message() { return JsonWriter(kHeaderRoom); }

// The header ends where the text starts: both are one write.
void Connection::write(JsonWriter& message) {
  const std::string_view text = message.text();
  const std::string header =
      "Content-Length: " + std::to_string(text.size()) + "\r\n\r\n";
  char* const start = message.headroom() + kHeaderRoom - header.size();
  std::ranges::copy(header, start);
  _stream.send({start, header.size() + text.size()});
}

}  // namespace cursiv::detail
