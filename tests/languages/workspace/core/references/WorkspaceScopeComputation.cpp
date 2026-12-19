#include "workspace/core/references/WorkspaceScopeComputation.hpp"

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/grammar/Conversion.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/workspace/AstNodeDescriptionProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "workspace/core/CoreServices.hpp"
#include "workspace/core/references/QualifiedNameProvider.hpp"

namespace ws {

namespace {

// Searches subtypes fetched once per document: the erased `isInstance` scans
// the grammar's classes on every call.
bool in_family(std::span<const cursiv::AstTypeTag* const> family,
               const cursiv::AstTypeTag* tag) noexcept {
  return std::ranges::find(family, tag) != family.end();
}

// A description borrows its name, so a computed name lives in the document's
// pool, freed by the same reset that drops the index rows pointing into it.
std::string_view keep(const cursiv::Document& document,
                      const std::string& name) {
  return document.keepText(name);
}

}  // namespace

WorkspaceScopeComputation::WorkspaceScopeComputation(
    const WorkspaceCoreServices& services) noexcept
    : cursiv::DefaultScopeComputation(services), _dm(services) {}

// Every `Type` of the document, however deep it nests, not only the root's
// children; `addExportedSymbol` chooses the name.
std::vector<cursiv::AstNodeDescription>
WorkspaceScopeComputation::collectExportedSymbols(
    const cursiv::Document& document,
    const cursiv::CancellationToken& cancelToken) const {
  std::vector<cursiv::AstNodeDescription> exported;
  if (document.parseResult.value == nullptr) return exported;

  const std::span<const cursiv::AstTypeTag* const> types =
      _dm.astReflection->getAllSubTypes(&cursiv::kAstTypeTag<ast::Type>);
  for (cursiv::AstNode* const node : document.parseResult.nodes()) {
    cursiv::throwIfCancelled(cancelToken);
    if (in_family(types, node->type))
      addExportedSymbol(*node, exported, document);
  }
  return exported;
}

void WorkspaceScopeComputation::addExportedSymbol(
    cursiv::AstNode& node, std::vector<cursiv::AstNodeDescription>& exported,
    const cursiv::Document& document) const {
  const auto* const package =
      cursiv::ast_cast<const ast::PackageDeclaration>(node.parent);
  if (package == nullptr) {
    cursiv::DefaultScopeComputation::addExportedSymbol(node, exported,
                                                       document);
    return;
  }
  const std::optional<std::string_view> own =
      services.nameProvider->getName(node);
  if (!own.has_value() || own->empty()) return;
  const std::string_view qualified = keep(
      document,
      _dm.qualifiedNameProvider->getQualifiedName(document, *package, *own));
  if (auto description = _dm.astNodeDescriptionProvider->createDescription(
          node, qualified, &document))
    exported.push_back(*std::move(description));
}

// A declaration is visible in its package by its bare name, and in each
// enclosing package qualified by the packages between: `foo.bar.E2` resolves
// from the root as `E2` does inside `foo.bar`.
void WorkspaceScopeComputation::addLocalSymbol(
    cursiv::AstNode& node, const cursiv::Document& document,
    cursiv::LocalSymbols::Builder& symbols) const {
  const auto* const type = cursiv::ast_cast<const ast::Type>(&node);
  if (type == nullptr || type->name.empty()) return;
  auto description = _dm.astNodeDescriptionProvider->createDescription(
      node, type->name, &document);
  if (!description) return;
  for (const cursiv::AstNode* at = node.parent;
       at != nullptr && at != &document; at = at->parent) {
    symbols.add(at, *description);
    if (at->type != &cursiv::kAstTypeTag<ast::PackageDeclaration>) return;
    const auto& package = static_cast<const ast::PackageDeclaration&>(*at);
    // A package whose name is missing qualifies nothing.
    if (!package.name.empty())
      description->name =
          symbols.keepText(package.name, ".", description->name);
  }
}

}  // namespace ws
