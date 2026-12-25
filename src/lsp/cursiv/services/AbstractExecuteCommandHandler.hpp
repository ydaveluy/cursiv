// The bookkeeping every handler shares: a language says what it registers,
// this finds and runs a command by name. The table is built once, lazily.
#pragma once

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {

class AbstractExecuteCommandHandler : public ExecuteCommandHandler {
 public:
  [[nodiscard]] std::vector<std::string> commands() const override;

  [[nodiscard]] JsonValue executeCommand(
      std::string_view name, const JsonValue::Array& arguments,
      const CancellationToken&) const override;

 protected:
  // Called once. Every `acceptor(name, fn)` declares one command.
  virtual void registerCommands(
      const ExecuteCommandAcceptor& acceptor) const = 0;

 private:
  // In registration order, which is the order `commands()` announces.
  using Table = std::vector<std::pair<std::string, ExecuteCommandFunction>>;
  [[nodiscard]] const Table& table() const;

  // A memo of a const question, filled once whichever reader asks first.
  mutable std::once_flag _filled;
  mutable std::optional<Table> _commands;
};

}  // namespace cursiv
