#include "cursiv/services/AbstractExecuteCommandHandler.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
namespace {

[[nodiscard]] cursiv::ExecuteCommandFunction answering(std::string what) {
  return [what = std::move(what)](
             const cursiv::JsonValue::Array&,
             const cursiv::CancellationToken&) -> cursiv::JsonValue {
    return what;
  };
}

// Three names out of alphabetical order, the first one registered twice.
struct ThreeCommands final : cursiv::AbstractExecuteCommandHandler {
 protected:
  void registerCommands(
      const cursiv::ExecuteCommandAcceptor& acceptor) const override {
    acceptor("zeta", answering("z1"));
    acceptor("alpha", answering("a"));
    acceptor("mid", answering("m"));
    acceptor("zeta", answering("z2"));
  }
};

void the_names_keep_their_registration_order() {
  const ThreeCommands handler;
  const std::vector<std::string> expected = {"zeta", "alpha", "mid"};
  CHECK(handler.commands() == expected);
}

void the_last_registration_of_a_name_wins_in_place() {
  const ThreeCommands handler;
  CHECK(handler.executeCommand("zeta", {}, cursiv::kNoCancel) == "z2");
  CHECK(handler.executeCommand("none", {}, cursiv::kNoCancel).isNull());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_names_keep_their_registration_order();
  the_last_registration_of_a_name_wins_in_place();
  return cursiv::test::report("AbstractExecuteCommandHandler_test");
}
