#include "cursiv/ExpectedWorkspaceSymbols.hpp"

#include <algorithm>
#include <set>
#include <source_location>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/WorkspaceSymbolProvider.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace cursiv::test {

void expectWorkspaceSymbols(const SharedLspServices& shared,
                            const ExpectedWorkspaceSymbols& input,
                            const std::source_location& at) {
  detail::run_check(at, [&] {
    const auto* const callback =
        std::get_if<ExpectedWorkspaceSymbolsCallback>(&input);
    if (callback && !callback->assertion)
      throw ExpectationError("a callback check needs an assertion");
    const std::string& query = std::visit(
        [](const auto& arm) -> const std::string& { return arm.query; }, input);
    const std::vector<lsp::WorkspaceSymbol> symbols =
        detail::required(shared.workspaceSymbolProvider, "workspace symbol")
            .getSymbols(query, kNoCancel);
    if (callback) {
      callback->assertion(symbols);
      return;
    }

    const auto& expected = std::get<ExpectedWorkspaceSymbolsList>(input);
    std::vector<std::string> actual;
    actual.reserve(symbols.size());
    for (const lsp::WorkspaceSymbol& symbol : symbols)
      actual.push_back(expected.symbolToString ? expected.symbolToString(symbol)
                                               : symbol.name);

    auto missing = expected.kinds;
    for (const auto& symbol : symbols)
      if (const auto kind = missing.find(symbol.name);
          kind != missing.end() && symbol.kind == kind->second)
        missing.erase(kind);
    for (const auto& [name, kind] : missing)
      expectedFunction("missing", "present", name + " of the given kind", at);
    if (expected.match == SymbolMatch::Ordered) {
      detail::expectedItems(
          actual, expected.expectedSymbols,
          "expected " + std::to_string(expected.expectedSymbols.size()) +
              " but found " + std::to_string(symbols.size()) +
              " symbols in workspace",
          at);
      return;
    }
    // Two symbols of one name are two entries of the set.
    std::multiset<std::string_view> names(actual.begin(), actual.end());
    for (const auto& name : expected.expectedSymbols) {
      const auto found = names.find(name);
      expectedFunction(found != names.end() ? "present" : "missing", "present",
                       name, at);
      if (found != names.end()) names.erase(found);
    }
    if (expected.match == SymbolMatch::ExactSet)
      expectedFunction(std::to_string(names.size()), "0",
                       "unexpected workspace symbols", at);
  });
}

}  // namespace cursiv::test
