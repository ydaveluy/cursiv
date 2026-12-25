#include "cursiv/references/DefaultScopeProvider.hpp"

#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/NameQuery.hpp"

namespace cursiv {

bool DefaultScopeProvider::visitGlobalScope(
    const ReferenceInfo& context, const NameQuery& query,
    FunctionRef<bool(const AstNodeDescription&)> visitor) const {
  if (query.name.empty())
    return shared.indexManager->visitElements(nullptr, {}, visitor);
  if (const auto* document = context.getDocument())
    if (auto* references = document->parseResult.references.get())
      references->importedNames.record(query.hash, context.rank,
                                       references->handles.size());
  return shared.indexManager->visitByName(query, visitor);
}

template <class Visit>
bool DefaultScopeProvider::visitScope(const ReferenceInfo& context,
                                      std::string_view name,
                                      Visit visit) const {
  const auto* document = context.getDocument();
  if (!document) return true;

  const auto filter = context.filter();
  const NameQuery query{name, isCaseSensitive(context)};
  const auto& symbols = document->localSymbols;
  const auto take = [&](const AstNodeDescription& entry) {
    return !filter.accepts(entry.type) || !isVisible(context, entry) ||
           visit(entry);
  };
  const auto stopsAt = [&](const AstNode* scope) {
    if (!name.empty()) return !symbols.visitNamed(scope, query, take);
    for (const auto& entry : symbols.forContainer(scope))
      if (!take(entry)) return true;
    return false;
  };
  if (symbols.walkScopes(context.container, document, stopsAt)) return false;
  return visitGlobalScope(context, query, take);
}

bool DefaultScopeProvider::visitScopeEntries(
    const ReferenceInfo& context,
    FunctionRef<bool(const AstNodeDescription&)> visitor) const {
  return visitScope(context, {}, visitor);
}

bool DefaultScopeProvider::visitScopeEntries(
    const ReferenceInfo& context, std::string_view name,
    FunctionRef<bool(const AstNodeDescription&)> visitor) const {
  return name.empty() || visitScope(context, name, visitor);
}

const AstNodeDescription* DefaultScopeProvider::getScopeEntry(
    const ReferenceInfo& context, std::string_view name) const {
  if (name.empty()) return nullptr;
  const AstNodeDescription* first = nullptr;
  visitScope(context, name, [&](const AstNodeDescription& entry) {
    first = &entry;
    return false;
  });
  return first;
}

}  // namespace cursiv
