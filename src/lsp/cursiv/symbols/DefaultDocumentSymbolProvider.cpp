#include "cursiv/symbols/DefaultDocumentSymbolProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/symbols/NodeKindProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace {

// The nodes one task names.
constexpr std::size_t kSymbolRun = 4096;

constexpr std::uint32_t kNone = 0xFFFFFFFFU;

}  // namespace

lsp::DocumentSymbol DefaultDocumentSymbolProvider::createSymbol(
    const Document& document, const AstNode& node, TextRange span,
    CstNodeView nameNode, std::string_view computedName,
    const CancellationToken& token) const {
  lsp::DocumentSymbol symbol;
  symbol.name =
      std::string(computedName.empty() ? nameNode.text() : computedName);
  symbol.kind = services.lspShared.nodeKindProvider->getSymbolKind(node);
  // One line lookup: the name is inside its declaration.
  TextDocument::Cursor start(document.textDocument(), span.begin, token);
  symbol.range.start = start.positionAt(span.begin);
  auto end = start;
  symbol.range.end = end.positionAt(span.end);
  symbol.selectionRange.start = start.positionAt(nameNode.begin());
  symbol.selectionRange.end = start.positionAt(nameNode.end());
  return symbol;
}

std::vector<lsp::DocumentSymbol> DefaultDocumentSymbolProvider::getSymbols(
    const Document& document, const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!document.hasAst()) return {};
  const Cst& cst = document.parseResult.cst();
  const OwnedNodes all = document.parseResult.nodes();

  // Each symbol with the record of its node.
  using Named = std::pair<NodeId, lsp::DocumentSymbol>;
  std::vector<std::vector<Named>> runs(
      TaskScheduler::runCount(all.size(), kSymbolRun));
  services.lspShared.taskScheduler->parallelFor(
      token, all, kSymbolRun, [&](OwnedNodes run, std::size_t index) {
        // A symbol is large: none moves as its run grows.
        runs[index].reserve(run.size());
        for (const AstNode* node : run) {
          throwIfCancelled(token);
          const NodeId id = node->cstNodeId;
          if (id >= cst.size()) continue;
          const auto name =
              services.nameProvider->getNameNode(*node, &document, token);
          if (!name) continue;
          lsp::DocumentSymbol symbol =
              createSymbol(document, *node, {cst[id].begin, cst[id].end}, name,
                           services.nameProvider->getName(*node).value_or(
                               std::string_view{}),
                           token);
          if (!symbol.name.empty())
            runs[index].emplace_back(id, std::move(symbol));
        }
      });

  std::size_t count = 0;
  for (const auto& run : runs) count += run.size();
  std::vector<Named*> symbols;
  symbols.reserve(count);
  for (auto& run : runs)
    for (Named& named : run) symbols.push_back(&named);

  // Read back from the last symbol, in postorder: the owners of one are those
  // whose record holds its own, still open. Nesting is capped at 64 levels, for
  // the recursive protocol writers.
  constexpr std::size_t kMaxDepth = 64;
  std::vector owners(count, kNone);
  std::vector<std::uint32_t> open;
  for (std::size_t i = count; i-- > 0;) {
    throwIfCancelled(token);
    while (!open.empty() &&
           cst.subtreeBegin(symbols[open.back()]->first) > symbols[i]->first)
      open.pop_back();
    if (!open.empty())
      owners[i] = open[std::min(open.size(), kMaxDepth - 1) - 1];
    open.push_back(static_cast<std::uint32_t>(i));
  }

  std::vector<lsp::DocumentSymbol> roots;
  roots.reserve(static_cast<std::size_t>(std::ranges::count(owners, kNone)));
  for (std::size_t i = 0; i < count; ++i) {
    throwIfCancelled(token);
    lsp::DocumentSymbol& symbol = symbols[i]->second;
    if (owners[i] == kNone) {
      roots.push_back(std::move(symbol));
      continue;
    }
    // Absent, not empty, for a symbol that owns none: the protocol's `children`
    // is optional.
    auto& children = symbols[owners[i]]->second.children;
    if (!children.has_value()) children.emplace();
    children->push_back(std::move(symbol));
  }
  return roots;
}

}  // namespace cursiv
