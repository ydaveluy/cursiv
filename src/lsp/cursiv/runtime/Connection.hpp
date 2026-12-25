#pragma once

#include <optional>

#include "cursiv/rpc/ByteStream.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"

namespace cursiv::detail {

// The messages of a stream, each after a header that says its length.
class Connection {
 public:
  explicit Connection(ByteStream& stream) noexcept : _stream(stream) {}

  // The next message; nothing at the end of the input, or once a write failed.
  // Throws a `JsonError` for a message that is not JSON, after which the next
  // one can be read, and another exception when the stream is lost.
  [[nodiscard]] std::optional<JsonValue> read();

  // The writer of a message to send, with room for its header.
  [[nodiscard]] static JsonWriter message();
  // Sends it, from any thread.
  void write(JsonWriter& message);

 private:
  ByteStream& _stream;
};

}  // namespace cursiv::detail
