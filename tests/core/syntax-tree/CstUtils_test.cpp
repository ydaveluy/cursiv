// Where a member was written and a keyword spelled: an out-of-range index
// clamps, a hidden keyword is skipped, an owned child is a boundary, and a
// keyword under a directive is found.

#include "cursiv/syntax-tree/CstUtils.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/syntax-tree/CstNodeGrammars.hpp"
#include "core/syntax-tree/DualGrammar.hpp"
#include "cstinfix/generated/InfixG/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ParseResultBuilder.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "duallr/generated/D2/Module.hpp"
#include "support/World.hpp"

namespace {

using tdual::Doc;
using tdual::Item;

const cursiv::Parser& engine() {
  return support::parser_of<&tdual::generated::D2::createParser>();
}

// A document of the dual grammar: a lookup walks up from a node to it for the
// tree it searches.
cursiv::Document* dual_document(support::World<>& world,
                                std::string_view text) {
  support::add_language<cursiv::CoreServices>(
      world.shared, {"dual", {".dual"}, {}},
      tdual::generated::D2::createParser(),
      tdual::generated::D2::createAstReflection());
  return support::add(world.shared, "file:///lookup.dual", std::string(text));
}

struct Parsed {
  support::World<> world;
  cursiv::Document* document;
  cursiv::ParseResult& r;
  explicit Parsed(std::string_view text)
      : document(dual_document(world, text)), r(document->parseResult) {
    CHECK(r.accepted);
    CHECK(static_cast<bool>(r));
  }
  [[nodiscard]] const cursiv::AstNode& root() const { return *r.value; }
  [[nodiscard]] const Doc& doc() const { return *static_cast<Doc*>(r.value); }
};

// The record that wrote a member, by name; the walk stops at an owned child.
void a_feature_is_found_and_an_owned_child_is_a_boundary() {
  const Parsed p("doc item aa item bb");
  // `name` is written inside each Item, which owns its node: asked of the
  // root, the walk must not answer with a grandchild's member.
  CHECK(cursiv::findNodesForProperty(p.root(), "name").empty());
  // Asked of the Item itself, it answers.
  const auto names = cursiv::findNodesForProperty(*p.doc().items[0], "name");
  CHECK(names.size() == 1 && names[0].text() == "aa");
}

// A node whose one record is its keyword answers for that keyword, and its
// parent, for which that record is a boundary, does not.
void a_keyword_node_answers_for_its_own_keyword() {
  const Parsed p("doc mark item aa");
  CHECK(p.doc().mark.has_value());
  if (!p.doc().mark.has_value()) return;
  const cursiv::AstNode& mark = **p.doc().mark;
  const auto own = cursiv::findNodesForKeyword(mark, "mark");
  CHECK(own.size() == 1 && own[0].id == mark.cstNodeId);
  CHECK(cursiv::findNodeForKeyword(mark, "mark").id == mark.cstNodeId);
  CHECK(cursiv::findNodesForKeyword(p.root(), "mark").empty());
  CHECK(!cursiv::findNodeForKeyword(p.root(), "mark"));
  CHECK(cursiv::findNodesForKeyword(p.root(), "item").size() == 1);
}

// A keyword fused under `?=` is the directive's own record, relabelled; it is
// still the word the author spelled, and the search finds it.
void a_fused_keyword_is_still_found() {
  const Parsed p("doc locked item aa");
  CHECK(p.doc().locked);
  const auto found = cursiv::findNodesForKeyword(p.root(), "locked");
  CHECK(found.size() == 1 && found[0].text() == "locked");
  // The unfused neighbour is found too.
  CHECK(cursiv::findNodesForKeyword(p.root(), "doc").size() == 1);
}

// A word the grammar reads in either case is that keyword in any case, written
// or asked; a word read exactly is asked exactly.
void a_folded_keyword_is_found_in_any_case() {
  const Parsed cased("EvEnTs aa");
  CHECK(cursiv::findNodesForKeyword(cased.root(), "events").size() == 1);
  const auto upper = cursiv::findNodeForKeyword(cased.root(), "EVENTS");
  CHECK(upper && upper.text() == "EvEnTs");
  const Parsed exact("state aa");
  CHECK(cursiv::findNodesForKeyword(exact.root(), "state").size() == 1);
  CHECK(cursiv::findNodesForKeyword(exact.root(), "STATE").empty());
}

// A keyword a data rule reads alone is still the word the author spelled.
void a_keyword_alone_in_a_data_rule_is_found() {
  const Parsed p("use twin high");
  const auto found = cursiv::findNodesForKeyword(p.root(), "high");
  CHECK(found.size() == 1 && found[0].text() == "high");
}

// The records strictly between two others, as maximal subtrees.
void interior_nodes_walk_the_extent() {
  const Parsed p("doc item aa item bb item cc");
  const std::vector<cursiv::CstNodeView> kws =
      cursiv::findNodesForKeyword(p.root(), "item");
  CHECK(kws.size() == 3);
  if (kws.size() != 3) return;
  const std::vector<cursiv::NodeId> mid =
      cursiv::interiorNodes(p.root(), kws[0].id, kws[2].id);
  // Whatever sits between the first and third `item` covers the second.
  bool coversSecond = false;
  for (const cursiv::NodeId id : mid)
    coversSecond |= p.r.cst().subtreeBegin(id) <= kws[1].id && kws[1].id <= id;
  CHECK(coversSecond);
  // Asked of an item, the search starts at the root that holds both.
  CHECK(p.doc().items.size() == 3);
  if (p.doc().items.size() == 3)
    CHECK(cursiv::interiorNodes(*p.doc().items[2], kws[0].id, kws[2].id) ==
          mid);
  CHECK(cursiv::interiorNodes(p.root(), cursiv::kNoNode, kws[2].id).empty());
}

// A document holding a tree built by hand.
std::unique_ptr<cursiv::Document> holding(cursiv::Cst&& cst) {
  auto held = std::make_unique<cursiv::Document>(cursiv::TextDocument::create(
      "file:///held", "held", 0, std::string(cst.text())));
  held->parseResult = cursiv::ParseResult(std::move(cst));
  return held;
}

void interior_nodes_exclude_the_endpoint_branches() {
  cursiv::Cst cst("abmcd");
  cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
  constexpr cursiv::NodeId open = 0, leftNode = 2, middle = 3, close = 5,
                           rightNode = 6, rootNode = 7;
  run.leaf(0, 1, 0);  // open
  run.leaf(1, 2, 0);
  run.close(0, 2, 3, 0);  // leftNode
  run.leaf(2, 3, 0);      // middle
  run.leaf(3, 4, 0);
  run.leaf(4, 5, 0);      // close
  run.close(3, 5, 3, 0);  // rightNode
  run.close(0, 5, 8, 0);  // rootNode
  const auto held = holding(std::move(cst));
  cursiv::AstNode top;
  top.cstNodeId = rootNode;
  const auto between = [&](cursiv::NodeId from, cursiv::NodeId to) {
    return cursiv::interiorNodes(top, from, to, held.get());
  };
  CHECK((between(open, close) == std::vector<cursiv::NodeId>{middle}));
  CHECK((between(leftNode, close) == std::vector<cursiv::NodeId>{middle}));
  CHECK(between(open, leftNode).empty());
  CHECK((between(close, open) == std::vector<cursiv::NodeId>{middle}));
  // A node holding one endpoint only asks its container, and alone finds none.
  cursiv::AstNode inner;
  inner.cstNodeId = rightNode;
  inner.parent = &top;
  CHECK((cursiv::interiorNodes(inner, open, close, held.get()) ==
         std::vector<cursiv::NodeId>{middle}));
  inner.parent = nullptr;
  CHECK(cursiv::interiorNodes(inner, open, close, held.get()).empty());

  cursiv::Cst forest("ab");
  cursiv::CstRun& roots = cursiv::CstBuilder(forest).stream();
  roots.leaf(0, 1, 0);
  roots.leaf(1, 2, 0);
  constexpr cursiv::NodeId first = 0, last = 1;
  const auto trees = holding(std::move(forest));
  cursiv::AstNode tree;
  tree.cstNodeId = last;
  CHECK(cursiv::interiorNodes(tree, first, last, trees.get()).empty());
}

// Each level owns `{x}` followed by the rest of the chain. Finding x should
// cost about the same near the root and near the tip.
void interior_nodes_skip_what_follows_the_close() {
  constexpr std::size_t kDepth = 48000;
  std::string text;
  for (std::size_t i = 0; i < kDepth; ++i) text += "{x}";
  cursiv::Cst cst(text);
  cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
  std::vector<cursiv::NodeId> leaves;
  for (std::size_t i = 0; i < kDepth; ++i) {
    const auto at = static_cast<cursiv::TextOffset>(3 * i);
    for (cursiv::TextOffset k = 0; k < 3; ++k) {
      leaves.push_back(static_cast<cursiv::NodeId>(run.records()));
      run.leaf(at + k, at + k + 1, 0);
    }
  }
  // The levels close innermost first, each over its own leaves and the levels
  // closed before it.
  std::vector<cursiv::AstNode> nodes(kDepth);
  for (std::size_t i = kDepth; i-- > 0;) {
    const cursiv::NodeId id = run.records();
    const auto from = static_cast<cursiv::NodeId>(3 * i);
    run.close(static_cast<cursiv::TextOffset>(from),
              static_cast<cursiv::TextOffset>(3 * kDepth), id - from + 1, 0);
    nodes[i].cstNodeId = id;
  }
  const auto held = holding(std::move(cst));
  const auto search = [&](std::size_t levels) {
    const auto begin = std::chrono::steady_clock::now();
    std::size_t found = 0;
    for (std::size_t n = 0; n < kDepth; ++n) {
      const std::size_t i = kDepth - levels + n % levels;
      const auto inside = cursiv::interiorNodes(nodes[i], leaves[3 * i],
                                                leaves[3 * i + 2], held.get());
      found += inside.size() == 1 && inside.front() == leaves[3 * i + 1];
    }
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    CHECK(found == kDepth);
    return elapsed;
  };
  const auto nearTip = search(kDepth / 16);
  CHECK(search(kDepth) < nearTip * 8);
}

// The leaf a caret resolves to is the last visible one at or before the offset,
// hidden ones stepped over, and the node that owns it is found from there.
void the_leaf_and_its_owner_answer_a_caret() {
  constexpr std::string_view kText = "doc # note\nitem aa item bb";
  const Parsed p(kText);

  const auto beforeFirstItem =
      static_cast<cursiv::TextOffset>(kText.find("item"));
  const cursiv::CstLeaf leaf =
      cursiv::findLeafBeforeOffset(p.r.cst(), beforeFirstItem);
  CHECK(static_cast<bool>(leaf));
  CHECK(p.r.cst().text(leaf.id) == "doc");  // the hidden comment is skipped

  const auto insideAa = static_cast<cursiv::TextOffset>(kText.find("aa") + 2);
  cursiv::AstNode* const owner = cursiv::ownerAt(p.r.cst(), insideAa);
  CHECK(owner != nullptr && cursiv::ast_cast<Item>(owner) != nullptr);

  CHECK(cursiv::ownerAt(p.r.cst(), 0) == nullptr);
}

// The leaf before a caret is one the author's text holds, past what a repair
// skipped.
void a_skipped_text_is_no_leaf_before_a_caret() {
  constexpr std::string_view kText = "doc item aa ??";
  const Parsed p(kText);
  CHECK(p.r.cst().recovered());
  const cursiv::CstLeaf leaf =
      cursiv::findLeafBeforeOffset(p.r.cst(), kText.size());
  CHECK(leaf && p.r.cst().text(leaf.id) == "aa");
}

// A parsed tree names the grammar that built it and the records that
// opened a node; a tape built by hand names neither and answers nothing.
void the_tree_names_the_grammar_that_built_it() {
  const Parsed p("doc item aa");
  CHECK(p.r.cst().grammar() == &p.document->language->parser->getGrammar());
  CHECK(p.r.cst().owned().data() == p.r.nodes().data());
  CHECK(p.r.cst().owned().size() == p.r.nodes().size());

  cursiv::Cst bare("doc item aa");
  {
    cursiv::CstRun& run = cursiv::CstBuilder(bare).stream();
    run.leaf(0, 3, cursiv::kNoElement);
    run.close(0, 3, 2, cursiv::kNoElement);
  }
  CHECK(bare.grammar() == nullptr);
  cursiv::AstNode root;
  root.cstNodeId = bare.entryRoot();
  CHECK(cursiv::findNodesForProperty(root, "name").empty());
  CHECK(!cursiv::findNodeForProperty(root, "name"));
  CHECK(cursiv::findNodesForKeyword(root, "doc").empty());
  CHECK(!cursiv::findNodeForKeyword(root, "doc"));
}

// The map follows the result through a move, by construction and by
// assignment: the tree travels by pointer and the vector keeps its buffer.
void the_map_follows_the_result_through_a_move() {
  Parsed p("doc item aa item bb");
  const std::vector<cursiv::CstNodeView> before =
      cursiv::findNodesForKeyword(p.root(), "item");
  CHECK(before.size() == 2);

  cursiv::ParseResult moved = std::move(p.r);
  CHECK(!static_cast<bool>(p.r) && p.r.value == nullptr);
  CHECK(moved.cst().owned().data() == moved.nodes().data());

  // Held by another document, it answers as it did. Its root's parent is still
  // the first one, so the holder is named rather than walked up to.
  Parsed other("doc item cc");
  other.r = std::move(moved);
  const std::vector<cursiv::CstNodeView> after =
      cursiv::findNodesForKeyword(other.root(), "item", other.document);
  CHECK(after.size() == 2);
  if (before.size() == 2 && after.size() == 2)
    CHECK(before[0].id == after[0].id && before[1].id == after[1].id);
  CHECK(other.r.cst().owned().data() == other.r.nodes().data());
}

// The single answer is the list's at that index, the first by default and the
// last one past the end; what was never written has none.
void every_index_clamps_to_the_list() {
  const Parsed p("doc item aa item bb item cc");
  CHECK(p.doc().items.size() == 3);
  if (p.doc().items.size() != 3) return;
  const auto keywords = cursiv::findNodesForKeyword(p.root(), "item");
  CHECK(keywords.size() == 3);
  if (keywords.size() != 3) return;
  CHECK(cursiv::findNodeForKeyword(p.root(), "item").id == keywords[0].id);
  for (const std::size_t k : {0u, 1u, 2u, 3u, 99u})
    CHECK(cursiv::findNodeForKeyword(p.root(), "item", k).id ==
          keywords[std::min<std::size_t>(k, 2)].id);

  const auto items = cursiv::findNodesForProperty(p.root(), "items");
  CHECK(items.size() == 3);
  if (items.size() != 3) return;
  for (const std::size_t k : {0u, 1u, 2u, 3u, 99u})
    CHECK(cursiv::findNodeForProperty(p.root(), "items", k).id ==
          items[std::min<std::size_t>(k, 2)].id);

  // `name` is the member the Item's own record fills.
  const cursiv::AstNode& item = *p.doc().items[1];
  const auto names = cursiv::findNodesForProperty(item, "name");
  CHECK(names.size() == 1 && names[0].text() == "bb");
  if (names.size() != 1) return;
  CHECK(cursiv::findNodeForProperty(item, "name").id == names[0].id);
  CHECK(cursiv::findNodeForProperty(item, "name", 5).id == names[0].id);

  CHECK(cursiv::findNodesForProperty(p.root(), "nosuch").empty());
  CHECK(!cursiv::findNodeForProperty(p.root(), "nosuch"));
  CHECK(!cursiv::findNodeForKeyword(p.root(), "nosuch"));
}

// Along a long member list, the root finds each keyword it wrote, in order,
// and each item its own name alone.
void every_node_of_a_long_list_answers_for_itself() {
  constexpr std::size_t kItems = 200;
  std::string text = "doc mark";
  std::vector<std::size_t> written;
  for (std::size_t i = 0; i < kItems; ++i) {
    written.push_back(text.size() + 1);
    text += " item aa";
  }
  const Parsed p(text);
  CHECK(p.doc().items.size() == kItems && p.doc().mark.has_value());
  if (!p.doc().mark.has_value()) return;

  std::vector<std::size_t> found;
  for (const auto& keyword : cursiv::findNodesForKeyword(p.root(), "item"))
    found.push_back(keyword.begin());
  CHECK(found == written);
  CHECK(cursiv::findNodesForKeyword(p.root(), "mark").empty());
  CHECK(cursiv::findNodesForProperty(p.root(), "name").empty());

  const cursiv::AstNode& mark = **p.doc().mark;
  CHECK(cursiv::findNodesForKeyword(mark, "item").empty());
  CHECK(cursiv::findNodesForProperty(mark, "name").empty());
  for (const Item* const item : p.doc().items) {
    CHECK(cursiv::findNodesForKeyword(*item, "item").empty());
    const auto names = cursiv::findNodesForProperty(*item, "name");
    CHECK(names.size() == 1 && names[0].id == item->cstNodeId);
  }
}

// A name whose text spells a keyword is not one: the grammar is asked last,
// and it still refuses the name leaf.
void a_data_rule_that_spells_a_keyword_is_not_one() {
  const Parsed p("doc item item");
  CHECK(cursiv::findNodesForKeyword(p.root(), "item").size() == 1);
  CHECK(p.doc().items.size() == 1);
  if (p.doc().items.size() != 1) return;
  CHECK(p.doc().items[0]->name == "item");
  CHECK(cursiv::findNodesForKeyword(*p.doc().items[0], "item").empty());
}

}  // namespace

// Readers also accept deeply nested concrete regions with no AST ownership
// boundary. A search must not use one call-stack frame per composite.
void deep_concrete_regions_need_no_recursive_stack() {
  const Parsed parsed("doc item aa");
  const auto keywords = cursiv::findNodesForKeyword(parsed.root(), "doc");
  CHECK(keywords.size() == 1);
  const auto stamp = keywords.front().node().element();

  cursiv::Cst cst("doc");
  cursiv::CstBuilder builder(cst);
  builder.stream().leaf(0, 3, stamp);
  for (cursiv::NodeCount depth = 0; depth < 100000; ++depth)
    builder.stream().close(0, 3, builder.stream().records() + 1, 0);
  builder.bindModel(engine().getGrammar(), {});
  // A document holds the hand-built tree, which owns no node: nothing stops
  // the walk.
  cursiv::Document holder(
      cursiv::TextDocument::create("file:///deep", "deep", 0, "doc"));
  holder.parseResult = cursiv::ParseResult(std::move(cst));
  cursiv::AstNode root;
  root.cstNodeId = holder.parseResult.cst().size() - 1;
  const auto found = cursiv::findNodesForKeyword(root, "doc", &holder);
  CHECK(found.size() == 1 && found.front().id == 0);
}

cursiv::ParseResult twoLeafResult() {
  cursiv::Cst cst("ab");
  auto& records = cursiv::CstBuilder(cst).stream();
  records.leaf(0, 1, 0);
  records.close(0, 1, 2, 0);
  records.leaf(1, 2, 0);
  records.close(0, 2, 4, 0);
  return cursiv::ParseResult(std::move(cst));
}

void only_retained_nodes_keep_their_property_origins() {
  auto result = twoLeafResult();
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  auto* discarded = builder.createNode<tcstn::ast::Expr>(0);
  builder.moveNode(*discarded, 1, true);
  auto* root = builder.createNode<tcstn::ast::Expr>(2);
  builder.moveNode(*root, 2, true);
  builder.moveNode(*root, 3, true);
  builder.finish(root);
  const auto origins = result.propertyOrigins();
  CHECK(result.nodes().size() == 1 && result.value == root);
  CHECK(origins.size() == 1 && origins.front().record == 2 &&
        origins.front().owner == root);
}

void moving_nodes_preserves_creation_order_on_shared_records() {
  for (const auto last : {cursiv::NodeId{3}, cursiv::kNoNode}) {
    auto result = twoLeafResult();
    const cursiv::detail::AstMetaData meta{};
    cursiv::ParseResultBuilder builder(result, meta);
    auto* inner = builder.createNode<tcstn::ast::Expr>(0);
    auto* child = builder.createNode<tcstn::ast::Expr>(1);
    builder.moveNode(*inner, last);
    builder.moveNode(*child, 2);
    auto* wrapper = builder.createNode<tcstn::ast::Expr>(last);
    builder.attach(*child, *inner);
    builder.attach(*inner, *wrapper);
    builder.finish(wrapper);
    const auto nodes = result.nodes();
    CHECK(nodes.size() == 3 && nodes[0] == child && nodes[1] == inner &&
          nodes[2] == wrapper);
    const auto& tree = result.cst();
    CHECK(!tree[0].holdsNode() && !tree[1].holdsNode() && tree[2].holdsNode());
    CHECK(tree[3].holdsNode() == (last == 3));
  }

  auto result = twoLeafResult();
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  auto* first = builder.createNode<tcstn::ast::Expr>(0);
  builder.moveNode(*first, 2);
  auto* second = builder.createNode<tcstn::ast::Expr>(1);
  auto* root = builder.createNode<tcstn::ast::Expr>(3);
  builder.attach(*first, *root);
  builder.attach(*second, *root);
  builder.finish(root);
  CHECK(result.nodes()[0] == second && result.nodes()[1] == first);
}

void moving_an_attached_node_keeps_shared_records_marked() {
  auto result = twoLeafResult();
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  auto* inner = builder.createNode<tcstn::ast::Expr>(0);
  auto* wrapper = builder.createNode<tcstn::ast::Expr>(0);
  auto* root = builder.createNode<tcstn::ast::Expr>(3);
  builder.attach(*inner, *wrapper);
  builder.attach(*wrapper, *root);
  builder.moveNode(*wrapper, 1);
  builder.moveNode(*wrapper, 2);
  builder.finish(root);
  const auto& tree = result.cst();
  CHECK(tree[0].holdsNode() && !tree[1].holdsNode() && tree[2].holdsNode() &&
        tree[3].holdsNode());
}

// A record holds a node while one is built from it: a node that leaves it,
// moved or discarded, takes the mark away unless another node shares it.
void a_record_holds_a_node_while_one_is_built_from_it() {
  auto result = twoLeafResult();
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  auto* inner = builder.createNode<tcstn::ast::Expr>(0);
  auto* wrapper = builder.createNode<tcstn::ast::Expr>(0);
  builder.moveNode(*wrapper, 1);
  // A subtree no member ties to the root: one node on a record of its own,
  // one on the record of a kept node.
  auto* loose = builder.createNode<tcstn::ast::Expr>(2);
  builder.attach(*builder.createNode<tcstn::ast::Expr>(2), *loose);
  builder.attach(*builder.createNode<tcstn::ast::Expr>(0), *loose);
  auto* root = builder.createNode<tcstn::ast::Expr>(3);
  builder.attach(*inner, *wrapper);
  builder.attach(*wrapper, *root);
  builder.finish(root);
  const cursiv::Cst& tree = result.cst();
  CHECK(result.nodes().size() == 3);
  CHECK(tree[0].holdsNode() && tree[1].holdsNode() && !tree[2].holdsNode() &&
        tree[3].holdsNode());
}

void a_property_site_belongs_to_the_node_that_took_it() {
  const auto parser = tcstn::generated::InfixG::createParser();
  for (const std::string_view text : {"v", "@v!", "{@v!}", "w", "[b]"}) {
    cursiv::Document document{cursiv::TextDocument{}};
    document.parseResult = parser->parse(text, cursiv::kNoCancel);
    const auto* root = document.parseResult.valueAs<tcstn::ast::Expr>();
    CHECK(document.parseResult.diagnostics.empty());
    CHECK(root && root->left);
    if (!root || !root->left) continue;
    const auto discard = [](cursiv::Diagnostic&&) {};
    cursiv::ValidationAcceptor accept(discard, document, "test");
    const auto check = [&](const cursiv::AstNode& node, std::string_view field,
                           std::string_view spelling) {
      const auto sites = cursiv::findNodesForProperty(node, field, &document);
      const auto first = cursiv::findNodeForProperty(node, field, 0, &document);
      const auto span = accept.propertySpan(node, field, 1);
      if (spelling.empty()) {
        CHECK(sites.empty() && !first && !span);
      } else {
        CHECK(sites.size() == 1 && first && first.id == sites.front().id);
        CHECK(first && first.text() == spelling);
        CHECK(span && first && span->begin == first.begin() &&
              span->end == first.end());
      }
    };
    if (text == "w") {
      CHECK(root->left->left);
      if (!root->left->left) continue;
      check(*root, "left", "w");
      check(*root->left, "left", "w");
      check(*root->left, "value", "");
      check(*root->left->left, "left", "");
      check(*root->left->left, "value", "w");
    } else {
      check(*root, "left", text == "[b]" ? "[b]" : "v");
      check(*root, "value", text == "{@v!}" ? "}" : "");
      check(*root, "op", text.find('!') != text.npos ? "!" : "");
      check(*root->left, "value", text == "[b]" ? "b" : "v");
      check(*root->left, "left", "");
    }
  }
}

// The first element comes from a `nest`, and the brackets move the list to
// their record: it is still the first one found.
void a_moved_list_keeps_its_first_element_first() {
  const auto parser = tcstn::generated::InfixG::createParser();
  cursiv::Document document{cursiv::TextDocument{}};
  document.parseResult = parser->parse("<a!c>", cursiv::kNoCancel);
  const auto* root = document.parseResult.valueAs<tcstn::ast::Expr>();
  CHECK(document.parseResult.diagnostics.empty());
  CHECK(root && root->items.size() == 2);
  if (!root) return;
  const auto sites = cursiv::findNodesForProperty(*root, "items", &document);
  CHECK(sites.size() == 2 && sites[0].text() == "a" && sites[1].text() == "c");
  CHECK(cursiv::findNodeForProperty(*root, "items", 0, &document).text() ==
        "a");
}

// Parentheses adopt the node they hold: its keywords are still found from its
// new record, and those of the node nested in it stay that node's.
void a_keyword_of_an_adopted_node_stays_its_own() {
  const auto parser = tcstn::generated::InfixG::createParser();
  cursiv::Document document{cursiv::TextDocument{}};
  document.parseResult = parser->parse("(1+(2*3))", cursiv::kNoCancel);
  const auto* root = document.parseResult.valueAs<tcstn::ast::Expr>();
  CHECK(document.parseResult.diagnostics.empty());
  CHECK(root && root->op == "+" && root->right && root->right->op == "*");
  if (!root || !root->right) return;
  const auto count = [&](const cursiv::AstNode& node, std::string_view word) {
    return cursiv::findNodesForKeyword(node, word, &document).size();
  };
  CHECK(count(*root, "+") == 1 && count(*root, "*") == 0);
  CHECK(count(*root, "(") == 1 && count(*root, ")") == 1);
  CHECK(count(*root->right, "*") == 1 && count(*root->right, "+") == 0);
  CHECK(count(*root->right, "(") == 1 && count(*root->right, ")") == 1);
}

int main() {
  cursiv::test::countExpectations();
  only_retained_nodes_keep_their_property_origins();
  a_record_holds_a_node_while_one_is_built_from_it();
  moving_nodes_preserves_creation_order_on_shared_records();
  moving_an_attached_node_keeps_shared_records_marked();
  a_property_site_belongs_to_the_node_that_took_it();
  a_moved_list_keeps_its_first_element_first();
  a_keyword_of_an_adopted_node_stays_its_own();
  deep_concrete_regions_need_no_recursive_stack();
  a_feature_is_found_and_an_owned_child_is_a_boundary();
  a_fused_keyword_is_still_found();
  interior_nodes_walk_the_extent();
  interior_nodes_exclude_the_endpoint_branches();
  interior_nodes_skip_what_follows_the_close();
  the_leaf_and_its_owner_answer_a_caret();
  a_skipped_text_is_no_leaf_before_a_caret();
  the_tree_names_the_grammar_that_built_it();
  the_map_follows_the_result_through_a_move();
  every_index_clamps_to_the_list();
  every_node_of_a_long_list_answers_for_itself();
  a_data_rule_that_spells_a_keyword_is_not_one();
  a_keyword_node_answers_for_its_own_keyword();
  a_folded_keyword_is_found_in_any_case();
  a_keyword_alone_in_a_data_rule_is_found();
  return cursiv::test::report("CstUtils_test");
}
