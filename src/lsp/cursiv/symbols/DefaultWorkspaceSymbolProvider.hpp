// Reads the index, keeps what the fuzzy matcher finds nearest and takes icons
// from the node-kind provider.
#pragma once

#include <optional>
#include <string_view>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/WorkspaceSymbolProvider.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"

namespace cursiv {

class DefaultWorkspaceSymbolProvider : public WorkspaceSymbolProvider {
 public:
  explicit DefaultWorkspaceSymbolProvider(SharedLspServices& shared) noexcept
      : _shared(shared) {}

  [[nodiscard]] std::vector<lsp::WorkspaceSymbol> getSymbols(
      std::string_view query, const CancellationToken&) const override;

 protected:
  // One symbol from one index row, or none to drop the row: a language
  // reshapes a symbol here without rewriting the walk.
  [[nodiscard]] virtual std::optional<lsp::WorkspaceSymbol> getWorkspaceSymbol(
      const AstNodeDescription& astDescription,
      const CancellationToken& cancelToken) const;

 private:
  SharedLspServices& _shared;
};

}  // namespace cursiv
