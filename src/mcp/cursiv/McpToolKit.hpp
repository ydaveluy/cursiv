#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "cursiv/McpServer.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"

// The tool-authoring kit for a service, this tree's or a language's own:
// schemas, argument access, uri normalization, and the document routing every
// positional tool shares.

namespace cursiv {

struct Document;
struct SharedCoreServices;

// One argument of a tool: its name, its JSON type and what it holds.
struct McpToolArgument {
  std::string_view name;
  std::string_view type;
  std::string_view description;
  bool required = true;
  // The least value of an `integer`, which always fits in 32 bits.
  std::optional<std::int32_t> minimum = {};
};

// The schema of a call that takes `arguments` and no other. The server refuses
// a call that does not follow it, so the tool reads them without a check.
[[nodiscard]] JsonValue toolObjectSchema(
    std::initializer_list<McpToolArgument> arguments);
// The schema of a position -- `file`, `line` and `column` -- then `more`.
[[nodiscard]] JsonValue toolPositionSchema(
    std::initializer_list<McpToolArgument> more = {});

/**
 * A path becomes an absolute file:// uri; anything already a uri passes.
 */
[[nodiscard]] std::string toolFileUri(std::string_view file);

// The document and the position a call names.
struct McpToolPosition {
  std::string uri;
  Position position;
};
// Reads a call that follows `toolPositionSchema`, whose lines and columns start
// at 1.
[[nodiscard]] McpToolPosition toolPosition(const JsonValue& arguments);
// Appends `line:column`, 1-based, the form every answer uses.
void appendToolPosition(std::string& out, const Document& document,
                        TextOffset offset, const CancellationToken& token);

namespace detail {

// A tool lists this many answers, then says how many it left out: a model reads
// the head of a list.
inline constexpr std::size_t kMaxToolLines = 200;
// `argument` names the one that narrows the call, if any.
void append_elided(std::string& out, std::size_t count, std::string_view what,
                   std::string_view argument = {});

// Appends `position` as `line:column`, 1-based.
void append_position(std::string& out, Position position);

// What a tool answers when its read found nothing at the state it needs.
[[nodiscard]] McpToolResult never_reached(std::string_view subject);
// A document the workspace does not hold.
[[nodiscard]] McpToolResult not_held(std::string_view uri);

}  // namespace detail

// `WorkspaceLock::readAt` for a tool: answers the text `body` returns, or an
// error that says why there was nothing to read.
[[nodiscard]] McpToolResult routeDocumentTool(
    SharedCoreServices& shared, const std::string& uri,
    ServiceRequirement requirement,
    cursiv::FunctionRef<std::string(const Document&)> body,
    const CancellationToken& token);

}  // namespace cursiv
