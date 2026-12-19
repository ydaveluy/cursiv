#pragma once

#include <vector>

#include "cursiv/references/DefaultScopeComputation.hpp"
#include "workspace/core/ast.hpp"

// A declaration inside a package is exported under its qualified name,
// `foo.bar.E2` rather than `E2`, which is how another document reaches it.

namespace ws {

struct WorkspaceCoreServices;
class QualifiedNameProvider;

class WorkspaceScopeComputation final : public cursiv::DefaultScopeComputation {
 public:
  explicit WorkspaceScopeComputation(
      const WorkspaceCoreServices& services) noexcept;

  [[nodiscard]] std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& cancelToken) const override;

 protected:
  // Qualified by the enclosing package, bare anywhere else.
  void addExportedSymbol(cursiv::AstNode& node,
                         std::vector<cursiv::AstNodeDescription>& exported,
                         const cursiv::Document& document) const override;

  // A type, by its name in its container and qualified from each enclosing
  // package.
  void addLocalSymbol(cursiv::AstNode& node, const cursiv::Document& document,
                      cursiv::LocalSymbols::Builder& symbols) const override;

 private:
  const WorkspaceCoreServices& _dm;
};

}  // namespace ws
