#pragma once

#include <unordered_set>
#include <vector>

#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/DefaultIndexManager.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "domainmodel/ast.hpp"

namespace dm {

// Relinking replaces every edge of a document. Each extends clause in it
// can change the answer for subtypes in other files.
class DomainModelIndex final : public cursiv::DefaultIndexManager {
  using Ids = std::unordered_set<cursiv::DocumentId>;

 public:
  using DefaultIndexManager::DefaultIndexManager;

  Ids affectedDocuments(const Ids& changed) const override {
    auto affected = DefaultIndexManager::affectedDocuments(changed);
    includeSubtypes(affected);
    return affected;
  }

  void collectUnresolved(const Ids& changed, Ids& sources) const override {
    DefaultIndexManager::collectUnresolved(changed, sources);
    includeSubtypes(sources);
  }

 private:
  void includeSubtypes(Ids& sources) const {
    std::vector<cursiv::DocumentId> pending(sources.begin(), sources.end());
    const auto visit = [&](const cursiv::ReferenceDescription& ref) {
      const auto id = ref.sourceDocumentId;
      if (sources.contains(id)) return true;
      const auto source = shared.documents->getDocument(id);
      if (!source) return true;
      const auto* owner =
          cursiv::ownerAt(source->parseResult.cst(), ref.sourceEnd);
      if (cursiv::ast_cast<ast::Entity>(owner)) {
        sources.insert(id);
        pending.push_back(id);
      }
      return true;
    };
    while (!pending.empty()) {
      const auto id = pending.back();
      pending.pop_back();
      if (auto d = shared.documents->getDocument(id))
        for (const auto* node : d->parseResult.nodes())
          if (const auto* type = cursiv::ast_cast<ast::Entity>(node);
              type && !type->superType.refText.empty())
            (void)visitReferences({id, type->cstNodeId}, cursiv::kNoCancel,
                                  visit);
    }
  }
};

}  // namespace dm
