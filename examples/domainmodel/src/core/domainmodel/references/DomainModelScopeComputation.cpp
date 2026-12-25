#include "domainmodel/references/DomainModelScopeComputation.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "domainmodel/CoreServices.hpp"

namespace dm {

DomainModelScopeComputation::DomainModelScopeComputation(
    const DomainModelCoreServices& services) noexcept
    : cursiv::DefaultScopeComputation(services) {}

std::vector<cursiv::AstNodeDescription>
DomainModelScopeComputation::collectExportedSymbols(
    const cursiv::Document& document,
    const cursiv::CancellationToken& cancelToken) const {
  const auto keep = [&](std::string_view qualifier, std::string_view name) {
    return document.keepText(qualifier, name);
  };
  return qualifyTypes(document, keep, cancelToken).types;
}

cursiv::LocalSymbols DomainModelScopeComputation::collectLocalSymbols(
    const cursiv::Document& document,
    const cursiv::CancellationToken& cancelToken) const {
  cursiv::LocalSymbols::Builder symbols;
  const auto keep = [&](std::string_view qualifier, std::string_view name) {
    return symbols.keepText(qualifier, name);
  };
  const auto [types, containers] = qualifyTypes(document, keep, cancelToken);
  std::size_t visible = 0;
  for (const Container& at : containers) visible += at.end - at.first;
  symbols.reserve(visible);
  for (const Container& at : containers)
    for (std::size_t i = at.first; i != at.end; ++i) {
      cursiv::AstNodeDescription type = types[i];
      type.name.remove_prefix(at.qualifier);
      symbols.add(at.node, type);
    }
  return symbols.build();
}

DomainModelScopeComputation::QualifiedTypes
DomainModelScopeComputation::qualifyTypes(
    const cursiv::Document& document, KeepText keep,
    const cursiv::CancellationToken& cancelToken) const {
  QualifiedTypes found;
  auto& [types, containers] = found;
  const auto* const model =
      cursiv::ast_cast<ast::DomainModel>(document.parseResult.value);
  if (model == nullptr) return found;

  // The open containers and the elements left in each. A loop: packages may
  // nest deeper than a small stack allows.
  struct Level {
    std::size_t container;
    std::span<ast::AbstractElement* const> left;
  };
  std::vector<Level> open{{0, model->elements}};
  containers.push_back({model, 0, 0});
  // The names of the open packages, outermost first, each with its dot.
  std::string qualifier;
  while (!open.empty()) {
    auto& [container, left] = open.back();
    if (left.empty()) {
      containers[container].end = types.size();
      open.pop_back();
      if (!open.empty())
        qualifier.resize(containers[open.back().container].qualifier);
      continue;
    }
    cursiv::throwIfCancelled(cancelToken);
    ast::AbstractElement* const element = left.front();
    left = left.subspan(1);
    if (const auto* const package =
            cursiv::ast_cast<ast::PackageDeclaration>(element)) {
      // A package whose name is missing qualifies nothing.
      if (!package->name.empty()) (qualifier += package->name) += '.';
      open.push_back({containers.size(), package->elements});
      containers.push_back({package, qualifier.size(), types.size()});
    } else if (cursiv::ast_cast<ast::Type>(element) != nullptr
               && !element->name.empty()) {
      const std::string_view name =
          qualifier.empty() ? element->name : keep(qualifier, element->name);
      types.push_back(cursiv::describe(*element, name, document.id));
    }
  }
  return found;
}

}  // namespace dm
