// `workspace/symbol`: the query the index answers, across every language of
// the workspace.
#pragma once

#include <functional>
#include <map>
#include <source_location>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "cursiv/protocol/Types.hpp"

namespace cursiv {
struct SharedLspServices;
}  // namespace cursiv

namespace cursiv::test {

enum class SymbolMatch { Ordered, ExactSet, Contains };

struct ExpectedWorkspaceSymbolsList {
  std::string query{};
  std::vector<std::string> expectedSymbols{};
  // Empty prints a symbol's `name`.
  std::function<std::string(const lsp::WorkspaceSymbol&)> symbolToString{};
  SymbolMatch match = SymbolMatch::Ordered;
  // Each name needs one symbol of that kind.
  std::map<std::string, lsp::SymbolKind, std::less<>> kinds{};
};

struct ExpectedWorkspaceSymbolsCallback {
  std::string query{};
  std::function<void(std::span<const lsp::WorkspaceSymbol>)> assertion{};
};

using ExpectedWorkspaceSymbols = std::variant<ExpectedWorkspaceSymbolsList,
                                              ExpectedWorkspaceSymbolsCallback>;

void expectWorkspaceSymbols(
    const SharedLspServices& shared, const ExpectedWorkspaceSymbols& input,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
