#include "cursiv/McpServer.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/execution/TaskQueue.hpp"
#include "cursiv/rpc/ActiveRequests.hpp"
#include "cursiv/rpc/ByteStream.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {

namespace {

constexpr const char* kVersions[] = {"2026-07-28", "2025-11-25", "2025-06-18",
                                     "2025-03-26", "2024-11-05"};
constexpr std::string_view kProtocol = kVersions[0];

constexpr std::string_view kVersionKey =
    "io.modelcontextprotocol/protocolVersion";
constexpr std::string_view kCapabilitiesKey =
    "io.modelcontextprotocol/clientCapabilities";

constexpr std::int32_t kUnsupportedVersion = -32022;

const JsonValue kNullId;

JsonValue::Array supported_versions() {
  return JsonValue::Array(std::begin(kVersions), std::end(kVersions));
}

const JsonValue* field(const JsonValue* object, std::string_view key) {
  return object ? object->field(key) : nullptr;
}

JsonValue error_response(const JsonValue* id, std::int32_t code,
                         const std::string& message, JsonValue data = {}) {
  return detail::error_answer(id, RequestError(message, code, std::move(data)));
}

JsonValue text_content(std::string&& text) {
  JsonValue::Object item{{"type", "text"}};
  item.append("text", std::move(text));
  JsonValue::Array content;
  content.emplace_back(std::move(item));
  return content;
}

bool has_type(const JsonValue& value, std::string_view type) {
  if (type == "string") return value.isString();
  if (type == "boolean") return value.isBoolean();
  if (type == "number") return value.isNumber();
  // `2.0` is an integer to JSON Schema.
  if (type == "integer")
    return value.isNumber() && std::trunc(value.number()) == value.number();
  if (type == "array") return value.isArray();
  if (type == "object") return value.isObject();
  return type != "null" || value.isNull();
}

// What a call must change to follow the top level of its tool's schema, for
// the model to read; empty when it follows it.
std::string argument_error(const JsonValue* schema,
                           const JsonValue::Object& arguments) {
  const auto* properties = field(schema, "properties");
  const auto text = [](const JsonValue* value) {
    return value && value->isString() ? std::string_view(value->string())
                                      : std::string_view{};
  };
  const auto quoted = [](std::string_view name) {
    return '\'' + std::string(name) + '\'';
  };
  if (const auto* more = field(schema, "additionalProperties");
      more && *more == JsonValue(false) && !field(schema, "patternProperties"))
    for (const auto& [name, value] : arguments) {
      if (field(properties, name)) continue;
      std::string known;
      if (properties && properties->isObject())
        for (const auto& [property, description] : properties->object())
          known += (known.empty() ? "" : ", ") + quoted(property);
      return "unknown argument " + quoted(name) + "; the tool takes " +
             (known.empty() ? "none" : known);
    }
  if (const auto* required = field(schema, "required");
      required && required->isArray())
    for (const JsonValue& entry : required->array()) {
      const std::string_view name = text(&entry);
      if (name.empty() || arguments.contains(name)) continue;
      const auto* property = field(properties, name);
      std::string error = "missing argument " + quoted(name);
      if (const auto type = text(field(property, "type")); !type.empty())
        error.append(" (").append(type).append(")");
      if (const auto what = text(field(property, "description")); !what.empty())
        error.append(": ").append(what);
      return error;
    }
  for (const auto& [name, value] : arguments) {
    const auto* property = field(properties, name);
    if (const auto type = text(field(property, "type")); !has_type(value, type))
      return quoted(name) + " must be of type " + std::string(type);
    if (!value.isNumber()) continue;
    if (const auto* least = field(property, "minimum");
        least && least->isNumber() && value.number() < least->number())
      return quoted(name) + " must be at least " + least->toJsonString();
    if (const auto* most = field(property, "maximum");
        most && most->isNumber() && value.number() > most->number())
      return quoted(name) + " must be at most " + most->toJsonString();
  }
  return {};
}

}  // namespace

McpServer::McpServer(std::string name, std::string version)
    : _name(std::move(name)), _version(std::move(version)) {}

void McpServer::registerTool(McpTool tool, McpToolFunction execute) {
  JsonValue::Object item{
      {"name", tool.name},
      {"annotations", JsonValue::Object{{"readOnlyHint", tool.readOnlyHint}}}};
  if (tool.inputSchema.isNull())
    tool.inputSchema = JsonValue::Object{{"type", "object"}};
  item.append("inputSchema", std::move(tool.inputSchema));
  if (!tool.title.empty()) item.append("title", std::move(tool.title));
  if (!tool.description.empty())
    item.append("description", std::move(tool.description));
  const auto [it, added] = _tools.try_emplace(
      std::move(tool.name), std::move(item), std::move(execute), _tools.size());
  if (!added)
    throw std::invalid_argument("cursiv: a tool named '" + it->first +
                                "' is already registered");
}

void McpServer::addInstructions(std::string_view paragraph) {
  if (!_instructions.empty()) _instructions += '\n';
  _instructions += paragraph;
}

// One message, or the batch of messages one protocol version allows.
std::optional<JsonValue> McpServer::handle(
    const JsonValue& message, const CancellationToken& token,
    std::string_view transportVersion,
    const std::function<void()>& beforeTool) const {
  const auto session = std::atomic_ref(_negotiated);
  const auto* selected = session.load(std::memory_order_relaxed);
  const std::string_view wire =
      transportVersion.empty() && selected ? selected : transportVersion;
  if (!message.isArray() || wire != "2025-03-26" || message.array().empty())
    return handleMessage(message, token, wire, transportVersion.empty(),
                         beforeTool);
  JsonValue::Array answers;
  for (const JsonValue& item : message.array()) {
    if (token.stop_requested()) return std::nullopt;
    if (auto answer = handleMessage(item, token, wire, false, beforeTool))
      answers.push_back(std::move(*answer));
  }
  if (answers.empty()) return std::nullopt;
  return answers;
}

std::optional<JsonValue> McpServer::handleMessage(
    const JsonValue& message, const CancellationToken& token,
    std::string_view wire, bool rememberVersion,
    const std::function<void()>& beforeTool) const {
  const auto* id = field(&message, "id");
  const auto* protocol = field(&message, "jsonrpc");
  const auto* methodName = field(&message, "method");
  const auto* params = field(&message, "params");
  const auto* meta = field(params, "_meta");
  const auto* version = field(meta, kVersionKey);
  const auto* capabilities = field(meta, kCapabilitiesKey);
  const std::string_view method = methodName && methodName->isString()
                                      ? std::string_view(methodName->string())
                                      : std::string_view{};
  const bool modern =
      version || capabilities || method == "server/discover" ||
      wire == kProtocol ||
      (wire.empty() && method != "initialize" && method != "ping");
  const auto* unknownId = modern || wire.empty() ? nullptr : &kNullId;
  if (id && !detail::is_request_id(*id))
    return error_response(unknownId, ErrorCodes::InvalidRequest,
                          "invalid MCP request id");
  const bool jsonRpc = protocol && *protocol == JsonValue("2.0");
  if (!modern && jsonRpc && id && !methodName &&
      (field(&message, "result") != nullptr) !=
          (field(&message, "error") != nullptr))
    return std::nullopt;
  if (!jsonRpc || !methodName || !methodName->isString())
    return error_response(id ? id : unknownId, ErrorCodes::InvalidRequest,
                          "expected a JSON-RPC 2.0 request");
  if (!id) return std::nullopt;
  const auto unsupported = [&](const JsonValue& requested) {
    return error_response(
        id, kUnsupportedVersion, "unsupported MCP protocol version",
        JsonValue::Object{{"requested", requested},
                          {"supported", supported_versions()}});
  };
  if (modern) {
    if (!version || !version->isString() || !capabilities ||
        !capabilities->isObject())
      return error_response(id, ErrorCodes::InvalidParams,
                            "request metadata must include protocolVersion and "
                            "clientCapabilities");
    if (version->string() != kProtocol) return unsupported(*version);
  } else if (!wire.empty() &&
             std::ranges::find(kVersions, wire) == std::end(kVersions)) {
    return unsupported(wire);
  }
  const auto serverInfo = [&] {
    return JsonValue::Object{{"name", _name}, {"version", _version}};
  };
  const auto complete = [&](JsonValue::Object result) -> JsonValue {
    throwIfCancelled(token);
    if (modern) {
      result.append("resultType", "complete");
      result.append("_meta",
                    JsonValue::Object{
                        {"io.modelcontextprotocol/serverInfo", serverInfo()}});
      if (method != "tools/call") {
        result.append("ttlMs", 0);
        result.append("cacheScope", "private");
      }
    }
    JsonValue::Object answer{{"jsonrpc", "2.0"}, {"id", *id}};
    answer.append("result", std::move(result));
    return answer;
  };
  try {
    if (method == "server/discover" || (!modern && method == "initialize")) {
      JsonValue::Object result{
          {"capabilities", JsonValue::Object{{"tools", JsonValue::Object{}}}}};
      if (modern) {
        result.append("supportedVersions", supported_versions());
      } else {
        const auto* requested = field(params, "protocolVersion");
        const auto legacy = std::span(kVersions).subspan(1);
        const auto it = requested && requested->isString()
                            ? std::ranges::find(legacy, requested->string())
                            : legacy.end();
        const char* chosen = it == legacy.end() ? legacy.front() : *it;
        result.append("protocolVersion", chosen);
        result.append("serverInfo", serverInfo());
        if (rememberVersion)
          std::atomic_ref(_negotiated).store(chosen, std::memory_order_relaxed);
      }
      if (!_instructions.empty()) result.append("instructions", _instructions);
      return complete(std::move(result));
    }
    if (!modern && method == "ping") return complete({});
    if (method == "tools/list") {
      if (field(params, "cursor"))
        return error_response(id, ErrorCodes::InvalidParams,
                              "unknown pagination cursor");
      JsonValue::Array tools(_tools.size());
      for (const auto& [name, entry] : _tools)
        tools[entry.order] = entry.descriptor;
      JsonValue::Object result;
      result.append("tools", std::move(tools));
      return complete(std::move(result));
    }
    if (method == "tools/call") {
      const JsonValue* const name = field(params, "name");
      if (name == nullptr || !name->isString())
        return error_response(id, ErrorCodes::InvalidParams,
                              "tools/call names its tool");
      const auto entry = _tools.find(name->string());
      if (entry == _tools.end())
        return error_response(id, ErrorCodes::InvalidParams,
                              "unknown tool: " + name->string());
      const JsonValue* const arguments = field(params, "arguments");
      if (arguments != nullptr && !arguments->isObject())
        return error_response(id, ErrorCodes::InvalidParams,
                              "tool arguments must be an object");
      McpToolResult outcome;
      try {
        throwIfCancelled(token);
        const JsonValue empty(JsonValue::Object{});
        const JsonValue& call = arguments ? *arguments : empty;
        outcome.text = argument_error(
            entry->second.descriptor.find("inputSchema"), call.object());
        outcome.isError = !outcome.text.empty();
        if (!outcome.isError) {
          if (beforeTool) beforeTool();
          outcome = entry->second.handle(call, token);
        }
      } catch (const std::exception& error) {
        throwIfCancelled(token);
        outcome = {error.what(), true};
      }
      JsonValue::Object result;
      result.append("content", text_content(std::move(outcome.text)));
      if (outcome.isError) result.append("isError", true);
      return complete(std::move(result));
    }
    return error_response(id, ErrorCodes::MethodNotFound,
                          "unknown method: " + methodName->string());
  } catch (const OperationCancelled&) {
    return std::nullopt;
  } catch (...) {
    return detail::error_answer(
        id, detail::request_error(std::current_exception()));
  }
}

bool McpServer::serve(ByteStream& stream,
                      const std::function<void()>& beforeTool) const {
  detail::ActiveRequests active;
  const auto send = [&stream](const JsonValue& answer) {
    stream.send(answer.toJsonString() + '\n');
  };
  {
    // Answers in the order of the messages, and is done at the end of the
    // block.
    detail::TaskQueue answers(1);
    for (std::string line; !stream.sendFailed() && stream.readLine(line);) {
      if (line.empty()) continue;
      JsonValue message;
      std::optional<RequestError> malformed;
      try {
        message = JsonValue::parse(line);
      } catch (const JsonError& error) {
        malformed.emplace(error.what(), ErrorCodes::ParseError);
      }
      const JsonValue* const id = message.field("id");
      const JsonValue* const method = message.field("method");
      const JsonValue* const protocol = message.field("jsonrpc");
      if (!id && method && *method == JsonValue("notifications/cancelled") &&
          protocol && *protocol == JsonValue("2.0")) {
        const auto* target = field(message.field("params"), "requestId");
        if (target && detail::is_request_id(*target))
          active.cancel(target->toJsonString());
        continue;
      }
      std::string key;
      CancellationToken token;
      if (id && detail::is_request_id(*id)) {
        key = id->toJsonString();
        std::optional<CancellationToken> added = active.add(key);
        if (!added) {
          send(error_response(id, ErrorCodes::InvalidRequest,
                              "request id is already in use"));
          continue;
        }
        token = std::move(*added);
      }
      answers.add([&, key = std::move(key), token = std::move(token),
                   malformed = std::move(malformed),
                   message = std::move(message)] {
        std::optional<JsonValue> answer;
        if (malformed)
          answer = detail::error_answer(
              std::atomic_ref(_negotiated).load(std::memory_order_relaxed)
                  ? &kNullId
                  : nullptr,
              *malformed);
        else if (!token.stop_requested() && !stream.sendFailed())
          answer = handle(message, token, {}, beforeTool);
        // The request can still be cancelled while its answer is written as
        // text.
        std::string text;
        if (answer && !token.stop_requested())
          text = answer->toJsonString() + '\n';
        if (!key.empty()) active.remove(key);
        if (!text.empty() && !token.stop_requested()) stream.send(text);
      });
    }
  }
  return !stream.sendFailed();
}

}  // namespace cursiv
