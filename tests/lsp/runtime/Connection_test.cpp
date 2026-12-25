#include "cursiv/runtime/Connection.hpp"

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"
#include "support/MemoryStream.hpp"
#include "support/Throws.hpp"

namespace {

// A connection whose input holds `bytes` and then ends.
struct World {
  support::Channel input, output;
  support::MemoryStream stream{input, output};
  cursiv::detail::Connection connection{stream};

  explicit World(std::string bytes) {
    input.bytes = std::move(bytes);
    input.close();
  }
};

void send_text(cursiv::detail::Connection& connection, std::string_view text) {
  cursiv::detail::JsonWriter message = cursiv::detail::Connection::message();
  message.write(text);
  connection.write(message);
}

void a_message_is_written_after_its_length_in_bytes() {
  World world("");
  send_text(world.connection, "h\xC3\xA9");
  CHECK(world.output.bytes == "Content-Length: 5\r\n\r\n\"h\xC3\xA9\"");
  const std::string large(100'000, 'x');
  World second("");
  send_text(second.connection, large);
  CHECK(second.output.bytes ==
        "Content-Length: 100002\r\n\r\n\"" + large + '"');
}

// The name of a field is read in any case, and the fields other than the length
// are ignored.
void messages_are_read_one_by_one() {
  World world(
      "Content-Length: 2\r\n\r\n[]"
      "Content-Type: application/vscode-jsonrpc; charset=utf-8\r\n"
      "content-length:4  \r\n\r\nnull");
  CHECK(world.connection.read() ==
        cursiv::JsonValue(cursiv::JsonValue::Array{}));
  CHECK(world.connection.read() == cursiv::JsonValue(nullptr));
  CHECK(!world.connection.read().has_value());
}

void the_message_after_one_that_is_not_json_is_read() {
  World world("Content-Length: 1\r\n\r\n{Content-Length: 1\r\n\r\n1");
  CHECK(support::throws<cursiv::JsonError>(
      [&] { (void)world.connection.read(); }));
  CHECK(world.connection.read() == cursiv::JsonValue(1));
}

void an_input_that_ends_early_gives_nothing() {
  for (const char* const bytes :
       {"", "Content-Length: 2", "Content-Length: 2\r\n",
        "Content-Length: 2\r\n\r\n["})
    CHECK(!World(bytes).connection.read().has_value());
}

void a_header_without_a_length_loses_the_stream() {
  for (const char* const bytes :
       {"\r\n", "Content-Type: x\r\n\r\n", "nothing\r\n\r\n",
        "Content-Length: two\r\n\r\n", "Content-Length: -2\r\n\r\n",
        "Content-Length: 2x\r\n\r\n", "Content-Length:\r\n\r\n",
        "Content-Length: 99999999999999999999999\r\n\r\n"})
    CHECK(support::throws<std::runtime_error>(
        [&] { (void)World(bytes).connection.read(); }));
}

void nothing_is_read_once_a_write_failed() {
  World world("Content-Length: 2\r\n\r\n[]");
  world.output.close();
  send_text(world.connection, "lost");
  CHECK(!world.connection.read().has_value());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_message_is_written_after_its_length_in_bytes();
  messages_are_read_one_by_one();
  the_message_after_one_that_is_not_json_is_read();
  an_input_that_ends_early_gives_nothing();
  a_header_without_a_length_loses_the_stream();
  nothing_is_read_once_a_write_failed();
  return cursiv::test::report("Connection_test");
}
