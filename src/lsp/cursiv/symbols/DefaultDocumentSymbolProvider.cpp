#include "cursiv/symbols/DefaultDocumentSymbolProvider.hpp"

#include <lsp/types.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/symbols/NamedNodes.hpp"
#include "cursiv/symbols/NodeKindProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

lsp::DocumentSymbol DefaultDocumentSymbolProvider::createSymbol(
    const Document& document, const AstNode& node, TextRange span,
    CstNodeView nameNode, std::string_view computedName) const {
  lsp::DocumentSymbol symbol;
  symbol.name =
      std::string(computedName.empty() ? nameNode.text() : computedName);
  symbol.kind = services.lspShared.nodeKindProvider->getSymbolKind(node);
  // The name normally follows the start of its declaration. Reuse its line
  // lookup.
  const auto& text = document.textDocument();
  TextDocument::Cursor start(text, span.begin);
  symbol.range.start = toLsp(start.positionAt(span.begin));
  auto end = start;
  symbol.range.end = toLsp(end.positionAt(span.end));
  if (nameNode.begin() < span.begin) {
    symbol.selectionRange =
        toLsp(text.rangeAt(nameNode.begin(), nameNode.end()));
  } else {
    symbol.selectionRange.start = toLsp(start.positionAt(nameNode.begin()));
    symbol.selectionRange.end = toLsp(start.positionAt(nameNode.end()));
  }
  return symbol;
}

std::vector<lsp::DocumentSymbol> DefaultDocumentSymbolProvider::getSymbols(
    const Document& document, const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!document.hasAst()) return {};

  const Cst& cst = document.parseResult.cst();
  detail::NamedNodes named =
      detail::collect_named_nodes(document, services, token);

  std::vector<lsp::DocumentSymbol> symbols(named.nodes.size());
  services.lspShared.taskScheduler->parallelFor(
      token, std::span(symbols), detail::kSymbolRun,
      [&](std::span<lsp::DocumentSymbol> run) {
        auto i = static_cast<std::size_t>(run.data() - symbols.data());
        for (auto& symbol : run) {
          throwIfCancelled(token);
          const AstNode& node = *named.nodes[i];
          const CstNode& record = cst[node.cstNodeId];
          symbol = createSymbol(document, node, {record.begin, record.end},
                                named.nameNodes[i],
                                services.nameProvider->getName(node).value_or(
                                    std::string_view{}));
          ++i;
        }
      });

  // Owners come later in postorder. Promote children past empty symbols
  // and cap nesting at 64 levels for recursive protocol writers.
  constexpr auto kNone = detail::NamedNodes::kNoOwner;
  constexpr std::uint8_t kMaxDepth = 64;
  std::vector<std::uint8_t> depth(symbols.size());
  std::size_t rootCount = 0;
  for (std::size_t i = symbols.size(); i-- > 0;) {
    throwIfCancelled(token);
    auto& owner = named.owners[i];
    if (owner != kNone && (depth[owner] == 0 || depth[owner] == kMaxDepth))
      owner = named.owners[owner];
    if (symbols[i].name.empty()) continue;
    if (owner == kNone) ++rootCount;
    depth[i] = owner == kNone ? 1 : depth[owner] + 1;
  }

  std::vector<lsp::DocumentSymbol> roots;
  roots.reserve(rootCount);
  for (std::size_t i = 0; i < symbols.size(); ++i) {
    throwIfCancelled(token);
    if (depth[i] == 0) continue;
    const std::size_t owner = named.owners[i];
    if (owner == kNone) {
      roots.push_back(std::move(symbols[i]));
      continue;
    }
    assert(owner > i && "postorder: an owner is built after what it owns");
    // Absent, not empty, for a symbol that owns none: the protocol's `children`
    // is optional.
    if (!symbols[owner].children.has_value()) symbols[owner].children.emplace();
    symbols[owner].children->push_back(std::move(symbols[i]));
  }
  return roots;
}

}  // namespace cursiv
