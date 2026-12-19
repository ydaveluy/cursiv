#include "domainmodel/DomainModelRenameProvider.hpp"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "domainmodel/CoreServices.hpp"
#include "domainmodel/ast.hpp"
#include "domainmodel/references/QualifiedNameProvider.hpp"

namespace dm {

namespace {

// The name is read through the tag, not a cast: `ast_cast` is exact, so an
// `Entity` would not see itself as the `AbstractElement` that names it.
std::string_view name_of(const cursiv::AstNode& node) {
  return cursiv::isNamed(node) ? node.type->readName(node) : std::string_view{};
}

// The qualified name `node` will have once `renamed` is named `newName`,
// without changing the AST.
std::string qualified_after_rename(const cursiv::AstNode& node,
                                   const cursiv::AstNode& renamed,
                                   std::string_view newName,
                                   const QualifiedNameProvider& names) {
  std::vector<std::string_view> packages;  // the innermost first
  for (const auto* package =
           cursiv::ast_cast<const ast::PackageDeclaration>(node.parent);
       package != nullptr;
       package =
           cursiv::ast_cast<const ast::PackageDeclaration>(package->parent))
    packages.push_back(package == &renamed ? newName : name_of(*package));
  std::string qualifier;
  for (auto package = packages.rbegin(); package != packages.rend();
       ++package) {
    if (!qualifier.empty()) qualifier += '.';
    qualifier += *package;
  }
  return names.getQualifiedName(qualifier,
                                &node == &renamed ? newName : name_of(node));
}

// The renamed declaration and everything under it, in source order: a package
// carries its members' qualified names, so each of them has references to
// rewrite too.
void collect_subtree(const cursiv::AstNode& node,
                     std::vector<const cursiv::AstNode*>& out) {
  std::vector<const cursiv::AstNode*> pending{&node};
  while (!pending.empty()) {
    const cursiv::AstNode* const at = pending.back();
    pending.pop_back();
    out.push_back(at);
    if (const auto* const package =
            cursiv::ast_cast<const ast::PackageDeclaration>(at))
      for (auto element = package->elements.rbegin();
           element != package->elements.rend(); ++element)
        if (*element != nullptr) pending.push_back(*element);
  }
}

}  // namespace

DomainModelRenameProvider::DomainModelRenameProvider(
    const DomainModelCoreServices& services) noexcept
    : cursiv::DefaultRenameProvider(services), _dm(services) {}

// A site written under a qualifier takes the new qualified name, in place of
// the base's bare one; a bare site of a member keeps its name.
std::vector<DomainModelRenameProvider::RenameSite>
DomainModelRenameProvider::renameSites(
    std::span<const cursiv::AstNode* const> targets, std::string_view newName,
    const cursiv::CancellationToken& token) const {
  std::vector<RenameSite> sites =
      cursiv::DefaultRenameProvider::renameSites(targets, newName, token);
  const QualifiedNameProvider& names = *_dm.qualifiedNameProvider;
  const cursiv::Documents& store = *services.shared().documents;
  const cursiv::AstNode& renamed = *targets.front();

  std::vector<const cursiv::AstNode*> subtree;
  collect_subtree(renamed, subtree);
  for (const cursiv::AstNode* const node : subtree) {
    cursiv::throwIfCancelled(token);
    const std::string qualified =
        qualified_after_rename(*node, renamed, newName, names);
    for (const cursiv::ReferenceDescription& reference :
         services.references->findReferences(
             {&node, 1}, {false, cursiv::kNoDocument}, token)) {
      const std::shared_ptr<cursiv::Document> source =
          store.getDocument(reference.sourceDocumentId);
      if (source == nullptr) continue;
      const std::string_view text = source->textDocument().getText();
      if (reference.sourceEnd > text.size()
          || text.substr(reference.sourceBegin,
                         reference.sourceEnd - reference.sourceBegin)
                     .find('.')
                 == std::string_view::npos)
        continue;
      sites.push_back({.document = reference.sourceDocumentId,
                       .span = {reference.sourceBegin, reference.sourceEnd},
                       .text = qualified});
    }
  }
  return sites;
}

}  // namespace dm
