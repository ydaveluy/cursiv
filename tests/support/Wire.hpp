// The client's end of a session: whole JSON messages over a stream in memory.
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "cursiv/protocol/Messages.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"
#include "support/MemoryStream.hpp"

namespace support {

struct Wire {
  Channel requests;
  Channel responses;
  MemoryStream server{requests, responses};
  MemoryStream client{responses, requests};

  void send(const cursiv::JsonValue& message) {
    const std::string text = message.toJsonString();
    client.send("Content-Length: " + std::to_string(text.size()) + "\r\n\r\n" +
                text);
  }
  // The server's next message; nothing once `responses` is closed.
  std::optional<cursiv::JsonValue> read() {
    constexpr std::string_view length = "Content-Length: ";
    std::string text;
    for (std::string line; client.readLine(line);) {
      if (line.starts_with(length))
        text.resize(std::stoul(line.substr(length.size())));
      if (line != "\r") continue;
      if (!client.read(text)) break;
      return cursiv::JsonValue::parse(text);
    }
    return std::nullopt;
  }
};

// The JSON of a value of the protocol.
template <class T>
[[nodiscard]] cursiv::JsonValue to_json(const T& value) {
  cursiv::detail::JsonWriter writer;
  cursiv::lsp::writeJson(value, writer);
  return cursiv::JsonValue::parse(writer.text());
}

}  // namespace support
