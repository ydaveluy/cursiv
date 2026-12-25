#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "cursiv/rpc/ByteStream.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"

// The MCP endpoint: tools registered by a service, one JSON-RPC
// message in, at most one response out. A stream, an LSP tunnel and a test all
// use the same entry.

namespace cursiv {

// `inputSchema` is the JSON Schema of the call's arguments; null means "any
// object". The server refuses a call whose arguments break its top level:
// `required`, `additionalProperties: false`, each `type`, `minimum`, `maximum`.
// `readOnlyHint` defaults to true: every default tool, `validate` included,
// leaves the workspace as it found it.
struct McpTool {
  std::string name;
  std::string title = {};
  std::string description = {};
  JsonValue inputSchema = {};
  bool readOnlyHint = true;
};

// A tool failure is a result, not a protocol error: the model reads it.
struct McpToolResult {
  std::string text;
  bool isError = false;
};

// Omitted arguments reach the tool as an empty object.
using McpToolFunction = std::function<McpToolResult(const JsonValue& arguments,
                                                    const CancellationToken&)>;

class McpServer {
 public:
  McpServer(std::string name, std::string version);

  // One entry per tool name: a second registration throws
  // `std::invalid_argument`. A service replaces a default tool by overriding
  // its register method.
  void registerTool(McpTool tool, McpToolFunction execute);

  // Appends a paragraph to the instructions returned by server/discover.
  void addInstructions(std::string_view paragraph);

  // Answers one message. A notification and a cancelled request have no answer.
  // A transport sharing the server between clients gives the request's version.
  // `beforeTool` runs before each tool, on its thread; an exception it throws
  // is the tool's.
  [[nodiscard]] std::optional<JsonValue> handle(
      const JsonValue& message, const CancellationToken& token,
      std::string_view transportVersion = {},
      const std::function<void()>& beforeTool = {}) const;

  // Answers the messages of `stream`, one a line, until its end, then waits for
  // the last answers. False when an answer could not be written; throws when
  // the input fails.
  [[nodiscard]] bool serve(ByteStream& stream,
                           const std::function<void()>& beforeTool = {}) const;

 private:
  struct Entry {
    JsonValue::Object descriptor;
    McpToolFunction handle;
    std::size_t order;
  };

  std::string _name;
  std::string _version;
  std::string _instructions;
  // The handshake selects a static version for unversioned messages on this
  // connection.
  alignas(std::atomic_ref<const char*>::required_alignment) mutable const
      char* _negotiated = nullptr;
  std::unordered_map<std::string, Entry, detail::TransparentStringHash,
                     std::equal_to<>>
      _tools;

  [[nodiscard]] std::optional<JsonValue> handleMessage(
      const JsonValue& message, const CancellationToken& token,
      std::string_view wire, bool rememberVersion,
      const std::function<void()>& beforeTool) const;
};

}  // namespace cursiv
