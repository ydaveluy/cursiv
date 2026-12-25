#include "cursiv/symbols/DefaultDocumentSymbolProvider.hpp"

#include <algorithm>
#include <cassert>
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

  // A record can belong to several nodes. Only the first in postorder
  // writes its index, even when the group crosses a worker boundary.
  std::vector opens(cst.size(), kNone);
  using Named = std::pair<std::uint32_t, lsp::DocumentSymbol>;
  std::vector<std::vector<Named>> runs(
      TaskScheduler::runCount(all.size(), kSymbolRun));
  services.lspShared.taskScheduler->parallelFor(
      token, all, kSymbolRun, [&](OwnedNodes run, std::size_t index) {
        auto at = static_cast<std::uint32_t>(index * kSymbolRun);
        // A symbol is large: none moves as its run grows.
        runs[index].reserve(run.size());
        for (const AstNode* node : run) {
          throwIfCancelled(token);
          if (const NodeId id = node->cstNodeId; id < cst.size()) {
            if (at == 0 || all[at - 1]->cstNodeId != id) opens[id] = at;
            if (const auto name = services.nameProvider->getNameNode(
                    *node, &document, token)) {
              lsp::DocumentSymbol symbol = createSymbol(
                  document, *node, {cst[id].begin, cst[id].end}, name,
                  services.nameProvider->getName(*node).value_or(
                      std::string_view{}),
                  token);
              if (!symbol.name.empty())
                runs[index].emplace_back(at, std::move(symbol));
            }
          }
          ++at;
        }
      });

  std::size_t count = 0;
  for (const auto& run : runs) count += run.size();
  std::vector<Named*> symbols;
  symbols.reserve(count);
  // The symbol each node gave or stands under, once known.
  constexpr std::uint32_t kUnknown = kNone - 1;
  std::vector symbolAt(count == 0 ? 0 : all.size(), kUnknown);
  for (auto& run : runs) {
    throwIfCancelled(token);
    for (Named& named : run) {
      symbolAt[named.first] = static_cast<std::uint32_t>(symbols.size());
      symbols.push_back(&named);
    }
  }

  // The nearest named ancestor of each symbol, later in postorder. A chain of
  // unnamed nodes is walked once. Nesting is capped at 64 levels, for the
  // recursive protocol writers.
  constexpr std::uint8_t kMaxDepth = 64;
  std::vector owners(count, kNone);
  std::vector<std::uint8_t> depth(count);
  std::vector<std::uint32_t> walked;
  for (std::size_t i = count; i-- > 0;) {
    throwIfCancelled(token);
    std::uint32_t owner = kNone;
    walked.clear();
    for (const AstNode* p = all[symbols[i]->first]->parent; p != nullptr;
         p = p->parent) {
      const NodeId id = p->cstNodeId;
      if (id >= opens.size() || opens[id] == kNone) continue;
      std::uint32_t at = opens[id];
      while (at < all.size() && all[at]->cstNodeId == id && all[at] != p) ++at;
      if (at == all.size() || all[at] != p) continue;
      if (symbolAt[at] != kUnknown) {
        owner = symbolAt[at];
        break;
      }
      walked.push_back(at);
    }
    for (const std::uint32_t at : walked) symbolAt[at] = owner;
    assert((owner == kNone || owner > i) &&
           "postorder: an owner is built after what it owns");
    if (owner != kNone && depth[owner] == kMaxDepth) owner = owners[owner];
    owners[i] = owner;
    depth[i] = owner == kNone ? 1 : depth[owner] + 1;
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
