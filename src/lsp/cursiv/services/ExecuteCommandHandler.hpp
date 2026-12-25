// What a client may ask the server to run, named by a code action's or a code
// lens's `command`. Names are announced at initialization and stay stable.
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {

using ExecuteCommandFunction = std::function<JsonValue(
    const JsonValue::Array& arguments, const CancellationToken& cancelToken)>;

// How a handler declares one command.
using ExecuteCommandAcceptor =
    std::function<void(std::string name, ExecuteCommandFunction execute)>;

class ExecuteCommandHandler {
 public:
  virtual ~ExecuteCommandHandler() noexcept = default;

  [[nodiscard]] virtual std::vector<std::string> commands() const = 0;

  // Runs `name` with `arguments`. The answer to an unknown name is null, not an
  // error.
  [[nodiscard]] virtual JsonValue executeCommand(
      std::string_view name, const JsonValue::Array& arguments,
      const CancellationToken&) const = 0;
};

}  // namespace cursiv
