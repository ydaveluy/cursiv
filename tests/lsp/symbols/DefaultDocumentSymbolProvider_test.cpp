#include "cursiv/symbols/DefaultDocumentSymbolProvider.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "conv/generated/G/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/ModuleWorld.hpp"
#include "support/Throws.hpp"
#include "support/UnplacedNames.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
#include "workspace/core/ast.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

using World = support::LspWorkspace;

constexpr std::string_view kModel = support::kPackage;

[[nodiscard]] const lsp::DocumentSymbol* find(
    std::span<const lsp::DocumentSymbol> symbols, std::string_view name) {
  for (const lsp::DocumentSymbol& symbol : symbols) {
    if (symbol.name == name) return &symbol;
    if (symbol.children.has_value())
      if (const lsp::DocumentSymbol* const deeper =
              find(*symbol.children, name))
        return deeper;
  }
  return nullptr;
}

// A word of letters, one per number.
[[nodiscard]] std::string word(std::size_t n) {
  std::string out = "n";
  for (; n != 0; n /= 26) out += static_cast<char>('a' + n % 26);
  return out;
}

// The outline nests by ownership, and the selection range is the name, so a
// jump to a symbol puts the caret on the word.
void the_outline_nests_and_points_at_the_name() {
  const World world;
  const ct::ExpectedSymbolsCallback outline{
      .text = std::string(kModel),
      .assertion = [](std::span<const lsp::DocumentSymbol> symbols) {
        // One root, the package, with everything beneath it.
        CHECK(symbols.size() == 1);
        const lsp::DocumentSymbol* const package = find(symbols, "p");
        CHECK(package != nullptr && package->children.has_value());
        if (package == nullptr || !package->children.has_value()) return;
        CHECK(package->children->size() == 2);

        const lsp::DocumentSymbol* const person = find(symbols, "Person");
        CHECK(person != nullptr);
        if (person == nullptr) return;
        CHECK(person->children.has_value() && person->children->size() == 1);
        const lsp::DocumentSymbol* const feature = find(symbols, "name");
        CHECK(feature != nullptr);
        if (feature == nullptr) return;

        // The default provider gives every symbol the same kind.
        CHECK(person->kind == lsp::SymbolKind::Field);
        CHECK(feature->kind == lsp::SymbolKind::Field);
        // The selection range is the name alone: `entity Person {` starts
        // at column 2 on line 5, the name at column 9.
        CHECK(ct::isRangeEqual(person->selectionRange, {{5, 9}, {5, 15}}));
        // The full range covers the block.
        CHECK(ct::isRangeEqual(person->range, {{5, 2}, {7, 3}}));
      }};
  ct::expectSymbols(*world.ws, outline);
}

void an_unnamed_root_lists_its_named_children() {
  const World world;
  ct::expectSymbols(*world.ws,
                    ct::ExpectedSymbolsList{.text = "datatype a\ndatatype b\n",
                                            .expectedSymbols = {"a", "b"}});
}

// A node with no record in the tree gives no symbol: its feature goes up to
// the nearest named ancestor.
void a_node_without_a_record_gives_no_row() {
  const World world;
  cursiv::Document* const document =
      world.built("file:///w/a.ws", "entity Person { name : String }\n");
  for (cursiv::AstNode* const node : document->parseResult.nodes())
    if (cursiv::ast_cast<ws::ast::Entity>(node) != nullptr)
      node->cstNodeId = cursiv::kNoNode;
  const auto symbols = world.ws->documentSymbolProvider->getSymbols(
      *document, cursiv::kNoCancel);
  CHECK(symbols.size() == 1 && symbols.front().name == "name");
}

void a_stop_during_the_last_symbol_cancels_the_outline() {
  struct Outline final : cursiv::DefaultDocumentSymbolProvider {
    using DefaultDocumentSymbolProvider::DefaultDocumentSymbolProvider;
    mutable cursiv::CancellationTokenSource source;

    lsp::DocumentSymbol createSymbol(
        const cursiv::Document& document, const cursiv::AstNode& node,
        cursiv::TextRange span, cursiv::CstNodeView name, std::string_view text,
        const cursiv::CancellationToken& token) const override {
      source.request_stop();
      return DefaultDocumentSymbolProvider::createSymbol(document, node, span,
                                                         name, text, token);
    }
  };
  const World world;
  const Outline outline(*world.ws);
  const auto* document = world.built("file:///w/a.ws", "datatype A\n");
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)outline.getSymbols(*document, outline.source.get_token());
  }));
}

// A package spans several runs: it holds all its children, in order, even when
// other workers collected them.
void a_large_outline_is_whole_across_workers() {
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(2);
  constexpr std::size_t kCount = 9000;
  std::string source = "package p {\n";
  for (std::size_t i = 0; i < kCount; ++i)
    source += "datatype D" + std::to_string(i) + "\n";
  source += "}\n";
  const auto* document = world.built("file:///w/many.ws", std::move(source));
  const auto roots = world.ws->documentSymbolProvider->getSymbols(
      *document, cursiv::kNoCancel);
  CHECK(roots.size() == 1 && roots.front().name == "p" &&
        roots.front().children.has_value());
  if (roots.size() != 1 || !roots.front().children) return;
  const auto& children = *roots.front().children;
  CHECK(children.size() == kCount);
  for (std::size_t i = 0; i < children.size(); ++i) {
    CHECK(children[i].name == "D" + std::to_string(i));
    CHECK(children[i].selectionRange.start.line == i + 1);
    CHECK(children[i].selectionRange.start.character == 9);
  }
}

// A declared name that matched no text gives no symbol, as the protocol has no
// empty name: its feature goes up to the nearest named ancestor.
void a_declared_name_that_matched_nothing_gives_no_row() {
  const World world;
  const cursiv::Document* const document =
      world.built("file:///w/a.ws", "entity { name : String }\n");
  const std::vector<lsp::DocumentSymbol> symbols =
      world.ws->documentSymbolProvider->getSymbols(*document,
                                                   cursiv::kNoCancel);
  CHECK(symbols.size() == 1);
  if (symbols.size() != 1) return;
  CHECK(symbols.front().name == "name");
  CHECK(!symbols.front().children.has_value());
}

// Packages a hundred deep: the outline keeps every one, and nests no deeper
// than its cap, the protocol's children being written and torn down by
// recursion.
void a_deep_outline_keeps_every_symbol_under_its_cap() {
  const World world;
  std::string text;
  for (int i = 0; i < 100; ++i)
    text += "package p" + std::to_string(i) + " {\n";
  text += std::string(100, '}') + "\n";
  const cursiv::Document* const document = world.built("file:///w/a.ws", text);
  const std::vector<lsp::DocumentSymbol> symbols =
      world.ws->documentSymbolProvider->getSymbols(*document,
                                                   cursiv::kNoCancel);
  std::size_t count = 0;
  std::size_t deepest = 0;
  std::vector<std::pair<const lsp::DocumentSymbol*, std::size_t>> walk;
  for (const lsp::DocumentSymbol& symbol : symbols)
    walk.emplace_back(&symbol, 1);
  while (!walk.empty()) {
    const auto [symbol, depth] = walk.back();
    walk.pop_back();
    ++count;
    deepest = std::max(deepest, depth);
    if (symbol->children.has_value())
      for (const lsp::DocumentSymbol& child : *symbol->children)
        walk.emplace_back(&child, depth + 1);
  }
  CHECK(count == 100);
  CHECK(deepest == 64);
}

// Each item stands under one more unnamed bracket than the last: the outline
// costs the tree's size, not size times depth, which would take far longer
// than twenty parses.
void a_long_chain_of_unnamed_nodes_is_walked_once() {
  constexpr std::size_t kDepth = 48000;
  std::string text;
  for (std::size_t i = 0; i < kDepth; ++i)
    text += "[item " + word(i) + " see " + word(i) + " ";
  text.append(kDepth, ']');
  World world;
  // On one thread, so that no other shares the cost.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  const auto* language = &support::add_language<cursiv::LspServices>(
      world.shared, {"conv", {".conv"}, {}},
      tconv::generated::G::createParser(),
      tconv::generated::G::createAstReflection());
  const auto* document = world.built("file:///w/deep.conv", text);
  const auto fastest = [](const auto& run) {
    auto best = std::chrono::steady_clock::duration::max();
    for (int round = 0; round < 5; ++round) {
      const auto begin = std::chrono::steady_clock::now();
      run();
      best = std::min(best, std::chrono::steady_clock::now() - begin);
    }
    return best;
  };
  const auto parsed =
      fastest([&] { (void)language->parser->parse(text, cursiv::kNoCancel); });
  std::size_t symbols = 0;
  const auto outlined = fastest([&] {
    symbols = language->documentSymbolProvider
                  ->getSymbols(*document, cursiv::kNoCancel)
                  .size();
  });
  CHECK(symbols == kDepth);
  CHECK(outlined < 20 * parsed);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_outline_nests_and_points_at_the_name();
  an_unnamed_root_lists_its_named_children();
  a_node_without_a_record_gives_no_row();
  a_stop_during_the_last_symbol_cancels_the_outline();
  a_large_outline_is_whole_across_workers();
  a_declared_name_that_matched_nothing_gives_no_row();
  a_deep_outline_keeps_every_symbol_under_its_cap();
  a_long_chain_of_unnamed_nodes_is_walked_once();
  return cursiv::test::report("DefaultDocumentSymbolProvider_test");
}
