#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "domainmodel/ast.hpp"

// A type inside packages is known by its qualified name from outside them:
// `foo.bar.E2`, not `E2`. A document exports its types under that name, and
// each package on the way sees them by what follows its own.

namespace dm {

struct DomainModelCoreServices;

class DomainModelScopeComputation final
    : public cursiv::DefaultScopeComputation {
 public:
  explicit DomainModelScopeComputation(
      const DomainModelCoreServices& services) noexcept;

  [[nodiscard]] std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& cancelToken) const override;

  [[nodiscard]] cursiv::LocalSymbols collectLocalSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& cancelToken) const override;

 private:
  // The model or a package: the types inside it are `first` to `end`, and
  // their names start with its `qualifier` characters.
  struct Container {
    const cursiv::AstNode* node;
    std::size_t qualifier;
    std::size_t first;
    std::size_t end = 0;
  };
  // Every named type, in document order and under its qualified name.
  struct QualifiedTypes {
    std::vector<cursiv::AstNodeDescription> types;
    std::vector<Container> containers;
  };
  // `keep` joins a qualifier and a name into text that lives long enough.
  using KeepText =
      cursiv::FunctionRef<std::string_view(std::string_view, std::string_view)>;
  [[nodiscard]] QualifiedTypes qualifyTypes(
      const cursiv::Document& document, KeepText keep,
      const cursiv::CancellationToken& cancelToken) const;
};

}  // namespace dm
