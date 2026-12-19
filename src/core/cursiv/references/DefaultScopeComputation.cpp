#include "cursiv/references/DefaultScopeComputation.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/AstNodeDescriptionProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/LocalSymbols.hpp"

namespace cursiv {

std::vector<AstNodeDescription> DefaultScopeComputation::collectExportedSymbols(
    const Document& document, const CancellationToken& cancelToken) const {
  AstNode* const root = document.parseResult.value;
  if (root == nullptr) return {};

  // The root, then what it directly contains, asked of the grammar: a document
  // exports its top level only.
  return collectExportedSymbolsForNode(
      *root, document,
      [&](FunctionRef<void(AstNode&)> visit) {
        services.astReflection->visitProperties(
            *root, [&](std::string_view, std::uint32_t, AstNode& child) {
              visit(child);
            });
      },
      cancelToken);
}

std::vector<AstNodeDescription>
DefaultScopeComputation::collectExportedSymbolsForNode(
    AstNode& parent, const Document& document,
    FunctionRef<void(FunctionRef<void(AstNode&)>)> children,
    const CancellationToken& cancelToken) const {
  std::vector<AstNodeDescription> exported;
  addExportedSymbol(parent, exported, document);
  children([&](AstNode& node) {
    throwIfCancelled(cancelToken);
    addExportedSymbol(node, exported, document);
  });
  return exported;
}

void DefaultScopeComputation::addExportedSymbol(
    AstNode& node, std::vector<AstNodeDescription>& exported,
    const Document& document) const {
  if (auto description = services.astNodeDescriptionProvider->createDescription(
          node, {}, &document))
    exported.push_back(*std::move(description));
}

LocalSymbols DefaultScopeComputation::collectLocalSymbols(
    const Document& document, const CancellationToken& cancelToken) const {
  // One builder per run of nodes, joined in node order. A document of fewer
  // than two runs stays on the calling thread.
  constexpr std::size_t kNodeRun = 4096;
  const OwnedNodes nodes = document.parseResult.nodes();
  if (nodes.empty()) return {};
  std::vector<LocalSymbols::Builder> runs(
      std::max<std::size_t>(1, nodes.size() / kNodeRun));
  shared.taskScheduler->parallelFor(
      cancelToken, nodes, kNodeRun, [&](std::span<AstNode* const> run) {
        addLocalSymbols(
            run, document,
            runs[static_cast<std::size_t>(run.data() - nodes.data()) /
                 kNodeRun]);
      });
  for (auto& run : std::span(runs).subspan(1))
    runs.front().append(std::move(run));
  return runs.front().build();
}

CURSIV_NOINLINE void DefaultScopeComputation::addLocalSymbols(
    std::span<AstNode* const> nodes, const Document& document,
    LocalSymbols::Builder& symbols) const {
  // The default declares at most one symbol per node.
  symbols.reserve(nodes.size());
  for (AstNode* const node : nodes) addLocalSymbol(*node, document, symbols);
}

void DefaultScopeComputation::addLocalSymbol(
    AstNode& node, const Document& document,
    LocalSymbols::Builder& symbols) const {
  // The root's container is the document itself, which is nobody's scope.
  const AstNode* const container = node.parent;
  if (container == nullptr || container == &document) return;
  const auto name = services.nameProvider->getName(node);
  if (!name || name->empty()) return;
  if (auto description = services.astNodeDescriptionProvider->createDescription(
          node, *name, &document))
    symbols.add(container, *std::move(description));
}

}  // namespace cursiv
