// One fold per AST node below the root that spans three lines or more, its
// closing line left visible, and one per comment of that size; a language
// changes this through hooks.

#include "cursiv/ranges/DefaultFoldingRangeProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedFoldings.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
#include "workspace/core/ast.hpp"

namespace lsp = cursiv::lsp;

namespace {

using support::UniqueUriWorld;

struct World : UniqueUriWorld {
  [[nodiscard]] std::vector<lsp::FoldingRange> folds(
      std::string text,
      const cursiv::FoldingRangeProvider* provider = nullptr) const {
    const cursiv::Document* const document = built(std::move(text));
    if (provider == nullptr) provider = ws->foldingRangeProvider.get();
    return provider->getFoldingRanges(*document, cursiv::kNoCancel);
  }
};

constexpr std::string_view kModel = support::kPackage;

[[nodiscard]] const lsp::FoldingRange* starting(
    const std::vector<lsp::FoldingRange>& ranges, std::uint32_t line) {
  const auto at = std::ranges::find_if(
      ranges,
      [line](const lsp::FoldingRange& r) { return r.startLine == line; });
  return at == ranges.end() ? nullptr : &*at;
}

[[nodiscard]] bool is_comment(const lsp::FoldingRange& range) {
  return range.kind.has_value() &&
         *range.kind == lsp::FoldingRangeKind::Comment;
}

// A fold is published in both units: the lines a chevron is drawn on, and the
// columns a client that folds mid-line reads.
void a_fold_carries_its_lines_and_its_columns() {
  const World world;
  const std::vector<lsp::FoldingRange> ranges =
      world.folds(std::string(kModel));
  CHECK(ranges.size() == 3);

  // The entity's block: lines 5 to 6, the closing `}` on line 7 left visible.
  const lsp::FoldingRange* const entity = starting(ranges, 5);
  CHECK(entity != nullptr);
  if (entity != nullptr) {
    CHECK(entity->endLine == 6);
    CHECK(!entity->kind.has_value());
    CHECK(entity->startCharacter == 2);
    CHECK(entity->endCharacter == 17);
  }
  // The package, over everything but its own closer.
  const lsp::FoldingRange* const package = starting(ranges, 0);
  CHECK(package != nullptr && package->endLine == 7);

  // The block comment, folded as a comment so "fold all comments" reaches it,
  // and its last line kept visible.
  const auto comment = std::ranges::find_if(ranges, is_comment);
  CHECK(comment != ranges.end());
  if (comment != ranges.end()) {
    CHECK(comment->startLine == 1 && comment->endLine == 2);
    CHECK(comment->startCharacter == 2);
    CHECK(comment->endCharacter.has_value());
  }

  for (const lsp::FoldingRange& range : ranges) {
    CHECK(range.startCharacter.has_value());
    CHECK(range.endCharacter.has_value());
  }
}

// The root covers every line and does not fold; neither does a block or a
// feature of two lines.
void a_record_under_three_lines_and_the_root_do_not_fold() {
  const World world;
  for (const std::string_view text :
       {"datatype A\n<|entity E {\n  f : A|>\n}\n", "entity E {\n}\n",
        "<|entity E {\n  f :\n  A|>\n}\n"})
    cursiv::test::expectFoldings(*world.ws, {.text = std::string(text)});
}

// The line index numbers a lone `\r` as a line break, and so does the fold.
void a_document_with_lone_cr_line_breaks_folds() {
  const World world;
  cursiv::test::expectFoldings(
      *world.ws,
      {.text = "<|entity Person {\rname : String\rage : Int|>\r}\r"});
}

// Each line comment is a node of its own: three stacked line comments are
// three one-line nodes, and none folds.
void a_stack_of_line_comments_is_not_a_fold() {
  const World world;
  cursiv::test::expectFoldings(
      *world.ws, {.text = "// one\n// two\n// three\nentity E {}\n"});
  // A three-line block comment folds, even before the first declaration.
  const std::vector<lsp::FoldingRange> block =
      world.folds("/* one\n   two\n   three */\nentity E {}\n");
  CHECK(block.size() == 1 && is_comment(block.front()));
}

// A language says which nodes fold, and whose content is entered at all.
struct NoEntities final : cursiv::DefaultFoldingRangeProvider {
  using DefaultFoldingRangeProvider::DefaultFoldingRangeProvider;
  bool shouldProcess(const cursiv::AstNode& node) const override {
    return node.type != &cursiv::kAstTypeTag<ws::ast::Entity>;
  }
};
struct ClosedPackages final : cursiv::DefaultFoldingRangeProvider {
  using DefaultFoldingRangeProvider::DefaultFoldingRangeProvider;
  bool shouldProcessContent(const cursiv::AstNode& node) const override {
    return node.type != &cursiv::kAstTypeTag<ws::ast::PackageDeclaration>;
  }
};

void a_language_chooses_which_nodes_fold() {
  const World world;
  const NoEntities noEntities(*world.ws);
  const std::vector<lsp::FoldingRange> without =
      world.folds(std::string(kModel), &noEntities);
  CHECK(starting(without, 5) == nullptr);
  CHECK(starting(without, 0) != nullptr);

  // Skipping the package's content skips the entity inside it; the package
  // still folds, and the comment is not content.
  const ClosedPackages closed(*world.ws);
  const std::vector<lsp::FoldingRange> shallow =
      world.folds(std::string(kModel), &closed);
  CHECK(starting(shallow, 5) == nullptr);
  CHECK(starting(shallow, 0) != nullptr);
  CHECK(std::ranges::any_of(shallow, is_comment));
}

// A node on one line holds nothing to fold: the walk leaves it there.
struct CountsNodes final : cursiv::DefaultFoldingRangeProvider {
  using DefaultFoldingRangeProvider::DefaultFoldingRangeProvider;
  mutable std::size_t nodes = 0;
  bool shouldProcess(const cursiv::AstNode&) const override {
    ++nodes;
    return true;
  }
};

void the_walk_skips_what_stands_on_one_line() {
  const World world;
  const CountsNodes counts(*world.ws);
  CHECK(world.folds("entity E { f : String }\ndatatype A\n", &counts).empty());
  CHECK(counts.nodes == 0);
  CHECK(world.folds("entity E {\n  f : String\n}\n", &counts).size() == 1);
  CHECK(counts.nodes == 1);
}

// The last-line hook sees the node and the fold kind, so a language may keep
// the closing line inside its fold.
struct KeepsTheCloser final : cursiv::DefaultFoldingRangeProvider {
  using DefaultFoldingRangeProvider::DefaultFoldingRangeProvider;
  bool includeLastFoldingLine(const cursiv::CstNodeView& node,
                              std::optional<std::string> kind) const override {
    return !kind.has_value() && node.text().ends_with('}');
  }
};

void a_language_may_keep_the_closer_in_its_fold() {
  const World world;
  const KeepsTheCloser keeps(*world.ws);
  const std::vector<lsp::FoldingRange> ranges =
      world.folds(std::string(kModel), &keeps);
  const lsp::FoldingRange* const entity = starting(ranges, 5);
  CHECK(entity != nullptr && entity->endLine == 7);
  const auto comment = std::ranges::find_if(ranges, is_comment);
  CHECK(comment != ranges.end() && comment->endLine == 2);
}

// The cancellation token is checked at every node, not only at folds.
struct CancelsAsItWalks final : cursiv::DefaultFoldingRangeProvider {
  CancelsAsItWalks(const cursiv::LspServices& services,
                   cursiv::CancellationTokenSource& source)
      : DefaultFoldingRangeProvider(services), source(&source) {}
  cursiv::CancellationTokenSource* source;
  bool shouldProcess(const cursiv::AstNode&) const override {
    source->request_stop();
    return false;
  }
};

void a_cancelled_walk_stops_without_a_fold() {
  const World world;
  cursiv::CancellationTokenSource source;
  const CancelsAsItWalks cancels(*world.ws, source);
  const cursiv::Document* const document =
      world.built("entity A {\n}\nentity B {\n}\n");
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)cancels.getFoldingRanges(*document, source.get_token()); }));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_fold_carries_its_lines_and_its_columns();
  a_record_under_three_lines_and_the_root_do_not_fold();
  a_document_with_lone_cr_line_breaks_folds();
  a_stack_of_line_comments_is_not_a_fold();
  a_language_chooses_which_nodes_fold();
  the_walk_skips_what_stands_on_one_line();
  a_language_may_keep_the_closer_in_its_fold();
  a_cancelled_walk_stops_without_a_fold();
  return cursiv::test::report("DefaultFoldingRangeProvider_test");
}
