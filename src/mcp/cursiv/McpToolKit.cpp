#include "cursiv/McpToolKit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv {

namespace {

JsonValue object_schema(std::span<const McpToolArgument> arguments) {
  JsonValue::Object properties;
  JsonValue::Array required;
  for (const McpToolArgument& argument : arguments) {
    JsonValue::Object property{{"type", argument.type},
                               {"description", argument.description}};
    if (argument.type == "integer") {
      using Limits = std::numeric_limits<std::int32_t>;
      property.append("minimum", argument.minimum.value_or(Limits::min()));
      property.append("maximum", Limits::max());
    }
    properties.append(std::string(argument.name), std::move(property));
    if (argument.required) required.emplace_back(argument.name);
  }
  JsonValue::Object schema{{"type", "object"}, {"additionalProperties", false}};
  schema.append("properties", std::move(properties));
  if (!required.empty()) schema.append("required", std::move(required));
  return schema;
}

}  // namespace

JsonValue toolObjectSchema(std::initializer_list<McpToolArgument> arguments) {
  return object_schema(arguments);
}

JsonValue toolPositionSchema(std::initializer_list<McpToolArgument> more) {
  std::vector<McpToolArgument> arguments{
      {"file", "string", "absolute path or uri of the document"},
      {"line", "integer", "1-based line", true, 1},
      {"column", "integer", "1-based column, in utf-16 units", true, 1}};
  arguments.insert(arguments.end(), more);
  return object_schema(arguments);
}

namespace {

// A scheme is a letter, then letters, digits, '+', '-' or '.', then ':' --
// `untitled:Note` and `file:/w/a` as much as `file:///w/a`. One letter is a
// drive, as in `C:\w`, so a path, unless an authority follows: `x://host/a`.
bool has_scheme(std::string_view text) {
  const auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  };
  const std::size_t colon = text.find(':');
  if (colon == std::string_view::npos || !letter(text.front())) return false;
  if (colon < 2) return colon == 1 && text.substr(2).starts_with("//");
  return std::ranges::all_of(text.substr(1, colon - 1), [&](char c) {
    return letter(c) || (c >= '0' && c <= '9') || c == '+' || c == '-' ||
           c == '.';
  });
}

}  // namespace

std::string toolFileUri(std::string_view file) {
  if (has_scheme(file)) return std::string(file);
  return pathToFileUri(file);
}

McpToolPosition toolPosition(const JsonValue& arguments) {
  const JsonValue::Object& call = arguments.object();
  return {toolFileUri(call.at("file").string()),
          {static_cast<std::uint32_t>(call.at("line").number()) - 1,
           static_cast<std::uint32_t>(call.at("column").number()) - 1}};
}

void appendToolPosition(std::string& out, const Document& document,
                        TextOffset offset, const CancellationToken& token) {
  detail::append_position(out,
                          document.textDocument().positionAt(offset, token));
}

void detail::append_position(std::string& out, Position position) {
  out += std::to_string(position.line + 1);
  out += ':';
  out += std::to_string(position.character + 1);
}

void detail::append_elided(std::string& out, std::size_t count,
                           std::string_view what, std::string_view argument) {
  if (count == 0) return;
  out += "... " + std::to_string(count) + " more ";
  out += what;
  out += " elided";
  if (!argument.empty())
    out.append(" (narrow with '").append(argument).append("')");
  out += '\n';
}

McpToolResult detail::never_reached(std::string_view subject) {
  return {std::string(subject) + " never reached the state this tool reads at",
          true};
}

McpToolResult detail::not_held(std::string_view uri) {
  return {std::string(uri) +
              " is not in the workspace; the 'documents' tool lists it",
          true};
}

McpToolResult routeDocumentTool(
    SharedCoreServices& shared, const std::string& uri,
    ServiceRequirement requirement,
    cursiv::FunctionRef<std::string(const Document&)> body,
    const CancellationToken& token) {
  WorkspaceLock& lock = *shared.workspaceLock;
  if (auto text = lock.readAt(uri, requirement, body, token))
    return {*std::move(text)};
  const auto held = lock.readAt(
      DocumentState::Changed,
      [&] { return shared.documents->hasDocument(uri); }, token);
  return held.value_or(false) ? detail::never_reached(uri)
                              : detail::not_held(uri);
}

}  // namespace cursiv
