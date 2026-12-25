
#include "cursiv/ExpectFunction.hpp"

#include <cstdint>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::kModel;
using support::passes;
using World = support::ModuleWorld;

// A foreign harness receives the verdicts and the line of the check, for a
// mismatch as for a check that cannot be made. Without a hook they are thrown.
void an_installed_hook_receives_the_verdict() {
  std::vector<std::pair<std::string, std::uint_least32_t>> reported;
  ct::setExpectFunction(
      [&reported](std::string_view actual, std::string_view expected,
                  std::string_view message, const std::source_location& at) {
        if (actual != expected) reported.emplace_back(message, at.line());
      });

  World world;
  const ct::ExpectedSymbolsList wrong{.text = std::string(kModel),
                                      .expectedSymbols = {"NotDeclared"}};
  std::uint_least32_t line = std::source_location::current().line() + 1;
  ct::expectSymbols(world.language, wrong);
  CHECK(reported.size() == 1 && reported.back().second == line);
  world.language.hoverProvider = nullptr;
  line = std::source_location::current().line() + 1;
  ct::expectHover(world.language, {.text = "datatype S<|>tring\n"});
  CHECK(reported.size() == 2 && reported.back().second == line);
  CHECK(reported.back().first == "missing hover provider");

  ct::setExpectFunction({});
  try {
    line = std::source_location::current().line() + 1;
    ct::expectSymbols(world.language, wrong);
    CHECK(false);
  } catch (const ct::ExpectationError& error) {
    CHECK(std::string_view(error.what())
              .starts_with(std::string(__FILE__) + ':' + std::to_string(line) +
                           ": "));
  }

  // A hook that throws is called once a verdict too.
  int calls = 0;
  ct::setExpectFunction([&calls](std::string_view, std::string_view,
                                 std::string_view,
                                 const std::source_location&) {
    ++calls;
    throw ct::ExpectationError("refused");
  });
  CHECK(!passes([&] { ct::expectSymbols(world.language, wrong); }));
  ct::setExpectFunction({});
  CHECK(calls == 1);
}

}  // namespace

int main() {
  an_installed_hook_receives_the_verdict();
  return cursiv::test::report("ExpectFunction_test");
}
