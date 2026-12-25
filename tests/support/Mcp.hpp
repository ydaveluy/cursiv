// Requests to an MCP server without a transport, and what they answer.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/McpServer.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace support {

inline std::optional<cursiv::JsonValue> send_request(
    const cursiv::McpServer& server, std::string_view text,
    const cursiv::CancellationToken& token) {
  auto message = cursiv::JsonValue::parse(text);
  auto& params = message.object()["params"];
  if (params.isNull()) params = cursiv::JsonValue::Object{};
  if (!params.object().contains("_meta"))
    params.object()["_meta"] = cursiv::JsonValue::Object{
        {"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
        {"io.modelcontextprotocol/clientCapabilities",
         cursiv::JsonValue::Object{}}};
  return server.handle(message, token);
}

inline cursiv::JsonValue ask(const cursiv::McpServer& server,
                             std::string_view text) {
  const auto answer = send_request(server, text, cursiv::kNoCancel);
  CHECK(answer.has_value());
  return answer.value_or(nullptr);
}

inline const cursiv::JsonValue* find(const cursiv::JsonValue& value,
                                     std::string_view key) {
  return value.isObject() ? value.object().find(key) : nullptr;
}

// The result of a request that takes no parameter.
inline cursiv::JsonValue::Object result_of(const cursiv::McpServer& server,
                                           std::string_view method) {
  const cursiv::JsonValue reply =
      ask(server, R"({"jsonrpc":"2.0","id":1,"method":")" +
                      std::string(method) + R"("})");
  const cursiv::JsonValue* const result = find(reply, "result");
  CHECK(result != nullptr);
  return result == nullptr ? cursiv::JsonValue::Object{} : result->object();
}

struct Answer {
  std::string text;
  bool isError = false;
  bool operator==(const Answer&) const = default;
};

inline std::optional<cursiv::JsonValue> send_tool(
    const cursiv::McpServer& server, std::string_view name,
    std::string_view argumentsJson, const cursiv::CancellationToken& token) {
  std::string request = R"({"jsonrpc":"2.0","id":1,"method":"tools/call",)";
  request += R"("params":{"name":")";
  request += name;
  request += R"(","arguments":)";
  request += argumentsJson;
  request += "}}";
  return send_request(server, request, token);
}

// One text answers a call, and only a failure carries `isError`.
inline Answer call_tool(
    const cursiv::McpServer& server, std::string_view name,
    std::string_view argumentsJson,
    const cursiv::CancellationToken& token = cursiv::kNoCancel) {
  const auto reply = send_tool(server, name, argumentsJson, token);
  CHECK(reply.has_value());
  if (!reply.has_value()) return {};
  const cursiv::JsonValue* const result = find(*reply, "result");
  CHECK(result != nullptr);
  if (result == nullptr) return {};
  const cursiv::JsonValue* const isError = find(*result, "isError");
  CHECK(isError == nullptr || isError->boolean());
  const cursiv::JsonValue* const content = find(*result, "content");
  const bool one =
      content != nullptr && content->isArray() && content->array().size() == 1;
  CHECK(one);
  return {one ? content->array().front().object().at("text").string() : "",
          isError != nullptr};
}

// The arguments that name a position, from 1, in the document `uri`.
inline std::string at(std::string_view uri, std::size_t line,
                      std::size_t column) {
  return R"({"file":")" + std::string(uri) + R"(","line":)" +
         std::to_string(line) + R"(,"column":)" + std::to_string(column) + "}";
}

inline bool contains(const std::string& text, std::string_view needle) {
  return text.find(needle) != std::string::npos;
}

inline bool says(const Answer& answer, std::string_view needle) {
  return !answer.isError && contains(answer.text, needle);
}

inline bool fails(const Answer& answer, std::string_view needle) {
  return answer.isError && contains(answer.text, needle);
}

// Creates the documents and builds them, in one write.
inline void build(
    const cursiv::SharedCoreServices& shared,
    const std::vector<std::pair<std::string_view, std::string_view>>&
        documents) {
  shared.workspaceLock->write([&](const cursiv::CancellationToken& token) {
    std::vector<std::string_view> changed;
    for (const auto& [uri, text] : documents) {
      (void)shared.documents->createDocument(uri, std::string(text), token);
      changed.push_back(uri);
    }
    shared.documentBuilder->update(changed, {}, token);
  });
}

}  // namespace support
