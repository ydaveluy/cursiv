// The MCP server without a transport.

#include "cursiv/McpServer.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/DefaultMcpService.hpp"
#include "cursiv/McpToolKit.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "support/Mcp.hpp"
#include "support/MemoryStream.hpp"
#include "support/Throws.hpp"

namespace {

using support::Answer;
using support::ask;
using support::call_tool;
using support::find;
using support::result_of;
using support::send_request;
using support::send_tool;

// The code of the error `reply` holds, 0 without one.
int error_code(const cursiv::JsonValue& reply) {
  const cursiv::JsonValue* const error = find(reply, "error");
  const cursiv::JsonValue* const code =
      error == nullptr ? nullptr : find(*error, "code");
  return code != nullptr && code->isInteger()
             ? static_cast<int>(code->integer())
             : 0;
}

}  // namespace

namespace {

cursiv::McpServer make() { return {"test-server", "1.0.0"}; }

const cursiv::JsonValue::Array kSupportedVersions{
    "2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

void discovery_describes_the_server() {
  auto server = make();
  server.addInstructions("read the grammar");
  auto reply =
      ask(server, R"({"jsonrpc":"2.0","id":"a","method":"server/discover"})");
  const auto& result = reply.object().at("result").object();
  CHECK(result.at("supportedVersions").array() == kSupportedVersions);
  CHECK(result.at("capabilities").toJsonString() == R"({"tools":{}})");
  CHECK(result.at("instructions").string() == "read the grammar");
  CHECK(result.at("resultType").string() == "complete");
  CHECK(result.at("ttlMs").integer() >= 0);
  CHECK(result.at("cacheScope").string() == "private");
  const auto& info = result.at("_meta")
                         .object()
                         .at("io.modelcontextprotocol/serverInfo")
                         .object();
  CHECK(info.at("name").string() == "test-server" &&
        info.at("version").string() == "1.0.0");
}

void metadata_is_checked_on_each_request() {
  auto server = make();
  const auto wrong =
      ask(server,
          R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":{"_meta":{
    "io.modelcontextprotocol/protocolVersion":"1999-01-01","io.modelcontextprotocol/clientCapabilities":{}}}})");
  CHECK(error_code(wrong) == -32022);
  const auto& data = wrong.object().at("error").object().at("data").object();
  CHECK(data.at("requested").string() == "1999-01-01");
  CHECK(data.at("supported").array() == kSupportedVersions);
  for (
      auto text :
      {R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})",
       R"({"jsonrpc":"2.0","id":2,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28"}}})"})
    CHECK(error_code(*server.handle(cursiv::JsonValue::parse(text),
                                    cursiv::kNoCancel)) == -32602);
  const auto badId =
      ask(server, R"({"jsonrpc":"2.0","id":null,"method":"tools/list"})");
  CHECK(error_code(badId) == -32600);
  CHECK(!badId.object().contains("id"));
}

void legacy_handshakes_share_tools_with_modern_requests() {
  auto server = make();
  const auto ping =
      cursiv::JsonValue::parse(R"({"jsonrpc":"2.0","id":2,"method":"ping"})");
  const auto batch = cursiv::JsonValue::parse(
      R"([{"jsonrpc":"2.0","id":2,"method":"ping"},{"jsonrpc":"2.0","method":"notifications/initialized"}])");
  const auto list = cursiv::JsonValue::parse(
      R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})");
  auto init = cursiv::JsonValue::parse(
      R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
  const auto answered = [&](const cursiv::JsonValue& message) {
    return server.handle(message, cursiv::kNoCancel)
        ->object()
        .at("result")
        .object();
  };
  for (const auto& version : std::span(kSupportedVersions).subspan(1)) {
    init.object().at("params").object()["protocolVersion"] = version;
    const cursiv::JsonValue::Object result = answered(init);
    CHECK(result.at("protocolVersion") == version);
    CHECK(result.at("serverInfo").object().at("name").string() ==
          "test-server");
    CHECK(result.at("capabilities").object().contains("tools"));
    CHECK(!result.contains("resultType"));
    CHECK(answered(ping).empty());
    CHECK(answered(list).contains("tools"));
    CHECK(!server.handle(
        cursiv::JsonValue::parse(R"({"jsonrpc":"2.0","id":3,"result":{}})"),
        cursiv::kNoCancel));
    const auto answer = server.handle(batch, cursiv::kNoCancel);
    if (version.string() == "2025-03-26") {
      CHECK(answer->array().size() == 1 &&
            answer->array().front().object().at("id").integer() == 2);
      CHECK(!server.handle(cursiv::JsonValue::Array{batch.array().back()},
                           cursiv::kNoCancel));
      CHECK(server.handle(cursiv::JsonValue::Array{batch}, cursiv::kNoCancel)
                ->array()
                .front()
                .object()
                .at("id")
                .isNull());
    } else {
      CHECK(error_code(*answer) == -32600);
    }
  }
  init.object().at("params").object()["protocolVersion"] = "2099-01-01";
  CHECK(answered(init).at("protocolVersion") == "2025-11-25");
  CHECK(result_of(server, "server/discover").at("supportedVersions").array() ==
        kSupportedVersions);
  CHECK(result_of(server, "tools/list").contains("resultType"));
  CHECK(server.handle(batch, cursiv::kNoCancel, "2025-03-26")->isArray());
  CHECK(server.handle(batch, cursiv::kNoCancel)->object().contains("error"));
  CHECK(answered(ping).empty());
}

void an_unregistered_server_lists_no_tools() {
  cursiv::McpServer server = make();
  CHECK(result_of(server, "tools/list").at("tools").array().empty());
  CHECK(
      error_code(ask(server, R"({"jsonrpc":"2.0","id":4,"method":"tools/list",)"
                             R"("params":{"cursor":"old"}})")) == -32602);
}

void a_registered_tool_is_listed_and_called() {
  cursiv::McpServer server = make();
  server.registerTool(
      {.name = "echo", .title = "Echo", .description = "answers its argument"},
      [](const cursiv::JsonValue& arguments, const cursiv::CancellationToken&) {
        CHECK(arguments.isObject());
        const cursiv::JsonValue* const text = find(arguments, "text");
        return cursiv::McpToolResult{
            text != nullptr && text->isString() ? text->string() : ""};
      });

  const cursiv::JsonValue::Object list = result_of(server, "tools/list");
  const cursiv::JsonValue::Array& tools = list.at("tools").array();
  CHECK(tools.size() == 1);
  const cursiv::JsonValue::Object& tool = tools.front().object();
  CHECK(tool.at("name") == "echo" && tool.at("title") == "Echo");
  CHECK(tool.at("inputSchema").object().at("type") == "object");
  CHECK(tool.at("annotations").object().at("readOnlyHint") == true);

  CHECK(call_tool(server, "echo", R"({"text":"hi"})") == Answer{"hi"});
  CHECK(
      ask(server,
          R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"echo"}})")
          .object()
          .contains("result"));
  for (const std::string value : {"null", "[]", "1"})
    CHECK(
        error_code(ask(
            server,
            R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"echo","arguments":)" +
                value + "}}")) == -32602);
}

// A call that does not follow its tool's schema never reaches the tool, and
// the answer says what to change.
void a_call_is_checked_against_the_schema_of_its_tool() {
  cursiv::McpServer server = make();
  int runs = 0;
  const auto counted = [&](const cursiv::JsonValue&,
                           const cursiv::CancellationToken&) {
    ++runs;
    return cursiv::McpToolResult{"ran"};
  };
  server.registerTool({.name = "typed",
                       .inputSchema = cursiv::toolObjectSchema(
                           {{"text", "string", "what to read"},
                            {"level", "integer", "how deep", false, 1},
                            {"ratio", "number", "how much", false},
                            {"flag", "boolean", "whether", false}})},
                      counted);
  for (const std::string_view arguments :
       {R"({"text":""})", R"({"text":"a","level":1})",
        R"({"text":"a","level":2.0,"ratio":0.5,"flag":false})",
        R"({"text":"a","level":2147483647,"ratio":3})"})
    CHECK(call_tool(server, "typed", arguments) == Answer{"ran"});
  CHECK(runs == 4);
  for (const auto& [arguments, reason] :
       {std::pair{"{}", "missing argument 'text' (string): what to read"},
        std::pair{R"({"txt":"a"})",
                  "unknown argument 'txt'; the tool takes 'text', 'level', "
                  "'ratio', 'flag'"},
        std::pair{R"({"text":null})", "'text' must be of type string"},
        std::pair{R"({"text":"a","level":1.5})",
                  "'level' must be of type integer"},
        std::pair{R"({"text":"a","level":"1"})",
                  "'level' must be of type integer"},
        std::pair{R"({"text":"a","level":0})", "'level' must be at least 1"},
        std::pair{R"({"text":"a","level":3e9})",
                  "'level' must be at most 2147483647"},
        std::pair{R"({"text":"a","ratio":true})",
                  "'ratio' must be of type number"},
        std::pair{R"({"text":"a","flag":"no"})",
                  "'flag' must be of type boolean"}})
    CHECK(call_tool(server, "typed", arguments) == Answer{reason, true});
  CHECK(runs == 4);

  // A tool that takes nothing refuses any argument.
  server.registerTool(
      {.name = "bare", .inputSchema = cursiv::toolObjectSchema({})}, counted);
  CHECK(call_tool(server, "bare", "{}") == Answer{"ran"});
  CHECK(call_tool(server, "bare", R"({"file":"a"})") ==
        Answer{"unknown argument 'file'; the tool takes none", true});

  // A schema of the author's own refuses only what it says, and none at all
  // takes any object.
  server.registerTool(
      {.name = "own",
       .inputSchema = cursiv::JsonValue::parse(
           R"({"type":"object","required":["a"],"properties":)"
           R"({"a":{"type":["string","null"]},"b":{"enum":[1]},"c":true}})")},
      counted);
  server.registerTool({.name = "open"}, counted);
  server.registerTool({.name = "patterned",
                       .inputSchema = cursiv::JsonValue::parse(
                           R"({"type":"object","patternProperties":{"^x-":{}},)"
                           R"("additionalProperties":false})")},
                      counted);
  for (const auto& [tool, arguments] :
       {std::pair{"own", R"({"a":null,"b":2,"c":3,"d":4})"},
        std::pair{"open", R"({"d":4})"},
        std::pair{"patterned", R"({"x-level":1})"}})
    CHECK(call_tool(server, tool, arguments) == Answer{"ran"});
  CHECK(call_tool(server, "own", "{}") == Answer{"missing argument 'a'", true});
}

// A tool that throws answers inside the result, so the model reads the
// failure; the protocol error channel stays for the protocol's own faults.
void a_throwing_tool_reports_inside_the_result() {
  cursiv::McpServer server = make();
  server.registerTool(
      {.name = "boom"},
      [](const cursiv::JsonValue&, const cursiv::CancellationToken&)
          -> cursiv::McpToolResult { throw std::runtime_error("broken"); });
  CHECK(call_tool(server, "boom", "{}") == Answer{"broken", true});
}

void cancelled_tools_do_not_reply() {
  auto server = make();
  std::stop_source stop;
  server.registerTool({.name = "stop"}, [&](const auto&, const auto& token) {
    stop.request_stop();
    cursiv::throwIfCancelled(token);
    return cursiv::McpToolResult{"unreachable"};
  });
  CHECK(!send_tool(server, "stop", "{}", stop.get_token()));
  CHECK(stop.stop_requested());
  CHECK(!send_tool(server, "stop", "{}", stop.get_token()));
}

// A tool that gives up on its own is answered, as any failure.
void a_tool_cut_by_another_token_is_an_error() {
  auto server = make();
  server.registerTool({.name = "cut"},
                      [](const auto&, const auto&) -> cursiv::McpToolResult {
                        cursiv::OperationCancelled::raise();
                      });
  const auto reply = send_tool(server, "cut", "{}", cursiv::kNoCancel);
  CHECK(reply.has_value() &&
        reply->object().at("result").object().at("isError").boolean());
}

void a_call_without_a_known_tool_name_is_invalid_params() {
  for (const std::string params :
       {R"({"name":"nope"})", R"({"arguments":{}})", R"({"name":7})"})
    CHECK(error_code(
              ask(make(), R"({"jsonrpc":"2.0","id":7,"method":"tools/call",)"
                          R"("params":)" +
                              params + "}")) == -32602);
}

void an_unknown_method_is_method_not_found() {
  const cursiv::JsonValue reply =
      ask(make(), R"({"jsonrpc":"2.0","id":8,"method":"prompts/list"})");
  CHECK(error_code(reply) == -32601);
  CHECK(reply.object().at("id") == 8);
}

void a_notification_answers_nothing() {
  cursiv::McpServer server = make();
  for (const std::string_view method :
       {"notifications/initialized", "notifications/cancelled"})
    CHECK(!server
               .handle(cursiv::JsonValue::Object{{"jsonrpc", "2.0"},
                                                 {"method", method}},
                       cursiv::kNoCancel)
               .has_value());
}

void batches_are_refused() {
  const auto reply =
      make().handle(cursiv::JsonValue::parse(
                        R"([{"jsonrpc":"2.0","id":1,"method":"tools/list"}])"),
                    cursiv::kNoCancel);
  CHECK(error_code(*reply) == -32600);
}

void a_session_cancels_a_request_and_drains_the_remaining_answers() {
  auto server = make();
  server.registerTool(
      {.name = "wait"},
      [](const cursiv::JsonValue&, const cursiv::CancellationToken& token) {
        std::mutex mutex;
        std::unique_lock lock(mutex);
        std::condition_variable_any event;
        event.wait_for(lock, token, std::chrono::seconds(2),
                       [] { return false; });
        CHECK(token.stop_requested());
        return cursiv::McpToolResult{};
      });
  support::Channel requests, responses;
  // A line is read whole, whatever it holds.
  requests.bytes =
      R"({"jsonrpc":"2.0","id":"one","method":"tools/call","params":{"name":"wait","_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}}
)" + std::string("no\0pe\n", 6) +
      R"({"jsonrpc":"2.0","id":2,"method":"ping"}
{"jsonrpc":"2.0","id":2,"method":"ping"}
{"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":"one"}}
{"jsonrpc":"2.0","id":2147483648,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}}
)";
  requests.close();
  support::MemoryStream stream(requests, responses);
  CHECK(server.serve(stream));
  std::vector<cursiv::JsonValue::Object> replies;
  std::istringstream lines(responses.bytes);
  for (std::string line; std::getline(lines, line);)
    replies.push_back(cursiv::JsonValue::parse(line).object());
  CHECK(responses.bytes.ends_with('\n') && replies.size() == 4);
  if (replies.size() != 4) return;
  // An id is in use until its request is answered: only the repeat is refused.
  CHECK(replies[0].at("id") == 2 && error_code(replies[0]) == -32600);
  CHECK(error_code(replies[1]) == -32700 && !replies[1].contains("id"));
  CHECK(replies[2].at("id") == 2 && replies[2].contains("result"));
  CHECK(replies[3].at("id").number() == 2147483648.);
  CHECK(replies[3].at("result").object().at("tools").array().size() == 1);
}

// One entry per name: a second one would be listed and never called.
void a_name_is_registered_once() {
  cursiv::McpServer server = make();
  const auto first = [](const cursiv::JsonValue&,
                        const cursiv::CancellationToken&) {
    return cursiv::McpToolResult{"first"};
  };
  server.registerTool({.name = "echo"}, first);
  CHECK(support::throws<std::invalid_argument>(
      [&] { server.registerTool({.name = "echo"}, first); }));
  server.registerTool({.name = "another"}, first);
  const cursiv::JsonValue::Object listed = result_of(server, "tools/list");
  const cursiv::JsonValue::Array& tools = listed.at("tools").array();
  CHECK(tools.size() == 2 && tools[0].object().at("name") == "echo" &&
        tools[1].object().at("name") == "another");
}

}  // namespace

int main() {
  discovery_describes_the_server();
  metadata_is_checked_on_each_request();
  legacy_handshakes_share_tools_with_modern_requests();
  an_unregistered_server_lists_no_tools();
  a_registered_tool_is_listed_and_called();
  a_call_is_checked_against_the_schema_of_its_tool();
  a_throwing_tool_reports_inside_the_result();
  cancelled_tools_do_not_reply();
  a_tool_cut_by_another_token_is_an_error();
  a_call_without_a_known_tool_name_is_invalid_params();
  an_unknown_method_is_method_not_found();
  a_notification_answers_nothing();
  batches_are_refused();
  a_session_cancels_a_request_and_drains_the_remaining_answers();
  a_name_is_registered_once();
  return cursiv::test::report("McpServer_test");
}
