#include "cursiv/references/DefaultLinker.hpp"

#include <cstddef>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

std::string DefaultLinker::buildErrorMessage(const ReferenceInfo& reference,
                                             LinkingErrorKind why) const {
  const std::string name = "'" + std::string(reference.referenceText) + "'";
  if (why == LinkingErrorKind::Cycle)
    return "Cyclic reference resolution detected for " + name + ".";
  if (why == LinkingErrorKind::Thrown)
    return "An error occurred while resolving reference to " + name +
           (reference.failure.empty() ? "."
                                      : ": " + std::string(reference.failure));
  // A narrowed site names just its own type. An ordinary union keeps its order.
  std::string types;
  for (const auto* type : reference.filter().types)
    types.append(types.empty() ? "" : " or ").append(type->name);
  return "Could not resolve reference to " + (types.empty() ? "?" : types) +
         " named " + name + ".";
}

void DefaultLinker::link(Document& document,
                         const CancellationToken& cancelToken) const {
  DocumentReferences* const table = document.parseResult.references.get();
  if (table == nullptr) return;  // no tree, no work list, nothing to link
  DocumentReferences& references = *table;
  auto& scheduler = *shared.taskScheduler;
  scheduler.parallelFor(
      cancelToken, std::span(references.handles), detail::kReferenceRun,
      [&](std::span<const detail::RefHandle> run, std::size_t) {
        references.force(run, cancelToken);
      });
}

// Without a tree, or in a language without references, nothing is dropped.
void DefaultLinker::unlink(Document& document) const {
  DocumentReferences* const table = document.parseResult.references.get();
  if (table == nullptr) return;
  DocumentReferences& references = *table;
  references.reset();
  references.importedNames.clear();
}

const AstNodeDescription* DefaultLinker::getCandidate(
    const ReferenceInfo& reference) const {
  return reference.referenceText.empty()
             ? nullptr
             : services.scopeProvider->getScopeEntry(reference,
                                                     reference.referenceText);
}

std::vector<const AstNodeDescription*> DefaultLinker::getCandidates(
    const ReferenceInfo& reference) const {
  // Every visible entry of that name the member can hold, in declaration
  // order. The scope provider decides what matches the name: it owns the case
  // policy.
  std::vector<const AstNodeDescription*> candidates;
  // An outer scope repeats what an inner one gave: one answer per declaration.
  std::set<std::tuple<DocumentId, NodeId, const AstNode*>> seen;
  if (!reference.referenceText.empty())
    (void)services.scopeProvider->visitScopeEntries(
        reference, reference.referenceText,
        [&](const AstNodeDescription& entry) {
          if (seen.emplace(entry.documentId, entry.symbolId, entry.node).second)
            candidates.push_back(&entry);
          return true;
        });
  return candidates;
}

}  // namespace cursiv
