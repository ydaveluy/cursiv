// The trees a parse hands over: the AST tables and their reducer, the node
// and its reflection, the converters, the CST and its DSL surface, the walks
// over it, and a reference resolved on read.

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <cfenv>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <latch>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <new>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "aball/generated/All/Module.hpp"
#include "aball/generated/All/Table.hpp"
#include "abbare/generated/G/Module.hpp"
#include "conv/generated/G/Module.hpp"
#include "conv/generated/G/Table.hpp"
#include "core/syntax-tree/AstBuilderGrammars.hpp"
#include "core/syntax-tree/ConvertGrammars.hpp"
#include "core/syntax-tree/CstNodeGrammars.hpp"
#include "core/syntax-tree/DualGrammar.hpp"
#include "cstinfix/generated/InfixG/Module.hpp"
#include "cstinfix/generated/InfixG/Table.hpp"
#include "cstlex/generated/LexG/Module.hpp"
#include "cstlex/generated/LexG/Table.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/ast/Actions.hpp"
#include "cursiv/engine/parser/Language.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Repairer.hpp"
#include "cursiv/grammar/Conversion.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/GrammarUtils.hpp"
#include "cursiv/grammar/PayloadOf.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/ranges/DefaultSelectionRangeProvider.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/symbols/NamedNodes.hpp"
#include "cursiv/syntax-tree/AstBuildError.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/AstWalk.hpp"
#include "cursiv/syntax-tree/BlockArena.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/DefaultAstReflection.hpp"
#include "cursiv/syntax-tree/DefaultDocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ParseResultBuilder.hpp"
#include "cursiv/utils/TypeName.hpp"
#include "cursiv/utils/typelist.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "duallr/generated/D2/Module.hpp"
#include "support/World.hpp"

// The AST tables through the erased reflection, then the reducer: one case
// per member form, its structural errors, and its two shapes of its own.
namespace ast_builder {

namespace {

// The metadata is the language's table, so a white-box test asks it by the key
// a service holds: an index found by owner and member name, never a member
// pointer, which the type-erased reflection does not know.

using support::parser_of;

template <auto Create>
const cursiv::DefaultAstReflection& reflection_of() {
  static const std::unique_ptr<cursiv::AstReflection> r = Create();
  return static_cast<const cursiv::DefaultAstReflection&>(*r);
}

// The grammar most tests below read, and its tables.
const cursiv::Parser& engine() {
  return parser_of<&tab::generated::All::createParser>();
}
const cursiv::DefaultAstReflection& refl() {
  return reflection_of<&tab::generated::All::createAstReflection>();
}

template <class T>
inline constexpr const cursiv::AstTypeTag* kTag = &cursiv::kAstTypeTag<T>;

std::uint16_t field_of(const cursiv::DefaultAstReflection& refl,
                       const cursiv::AstTypeTag* owner, std::string_view name) {
  const cursiv::detail::AstMetaData& m = refl.metaData();
  for (std::uint16_t f = 0; f < m.fieldCount; ++f)
    if (m.fields[f].owner == owner && m.fields[f].name == name) return f;
  return cursiv::detail::kNoIndex;
}

// A member this grammar does not declare answers a neutral descriptor rather
// than reading past the table.
const cursiv::PropertyMetaData& desc_of(
    const cursiv::DefaultAstReflection& refl, const cursiv::AstTypeTag* owner,
    std::string_view name) {
  static constexpr cursiv::PropertyMetaData kNone{};
  const std::uint16_t f = field_of(refl, owner, name);
  return f == cursiv::detail::kNoIndex ? kNone : refl.metaData().fields[f];
}

// A member names a known owner and known targets when it points at anything.
bool fields_are_coherent(const cursiv::DefaultAstReflection& refl) {
  const cursiv::detail::AstMetaData& m = refl.metaData();
  for (std::uint16_t f = 0; f < m.fieldCount; ++f) {
    const cursiv::PropertyMetaData& d = m.fields[f];
    if (refl.typeIndexOf(d.owner) == cursiv::kNoType) return false;
    for (const auto* target : d.targets)
      if (refl.typeIndexOf(target) == cursiv::kNoType) return false;
  }
  return true;
}

// The subtypes a table lists and the tag's walk of its bases agree for every
// pair.
bool folds_agree(const cursiv::DefaultAstReflection& refl) {
  const cursiv::detail::AstMetaData& m = refl.metaData();
  for (std::uint16_t b = 0; b < m.typeCount; ++b)
    for (std::uint16_t s = 0; s < m.typeCount; ++s) {
      const auto listed = m.subtypes[b];
      const bool in = std::ranges::find(listed, m.tag_of(s)) != listed.end();
      if (in != m.tag_of(s)->derivesFrom(m.tag_of(b))) return false;
    }
  return true;
}

namespace hier {

using namespace tab::hier;
using cursiv::detail::FieldContent;
using cursiv::detail::FieldStorage;

static_assert(kTag<Mid>->name == "Mid");
static_assert(kTag<Leaf>->name == "Leaf");
static_assert(cursiv::ast_cast<Base>(nullptr) == nullptr);

// The same question through a node, which is how a service asks it.
bool node_queries() {
  Mid m;
  m.type = kTag<Mid>;
  Leaf l;
  l.type = kTag<Leaf>;
  Mid untagged;
  return cursiv::ast_cast<Base>(&m) != nullptr &&
         cursiv::ast_cast<Leaf>(&m) == nullptr &&
         cursiv::ast_cast<Base>(&l) != nullptr &&
         cursiv::ast_cast<Mid>(&l) != nullptr && m.type->name == "Mid" &&
         l.type->name == "Leaf" && untagged.type == nullptr &&
         cursiv::ast_cast<Base>(&untagged) == nullptr;
}

// Distinct types, distinct addresses: the identity is the address, so it is
// read at run time. A Mid-tagged and a Leaf-tagged node are both Base, only
// the Leaf-tagged one is a Leaf, and a tag answers its own family.
void a_tag_answers_its_family() {
  CHECK(kTag<Mid> != kTag<Leaf>);
  CHECK(kTag<Mid> != kTag<Base>);
  CHECK(kTag<Mid>->derivesFrom(kTag<Base>));
  CHECK(kTag<Leaf>->derivesFrom(kTag<Base>));
  CHECK(kTag<Leaf>->derivesFrom(kTag<Mid>));
  CHECK(kTag<Leaf>->derivesFrom(kTag<Leaf>));
  CHECK(!kTag<Mid>->derivesFrom(kTag<Leaf>));
  CHECK(!kTag<Holder>->derivesFrom(kTag<Base>));
  CHECK(!kTag<Base>->derivesFrom(kTag<Leaf>));
  CHECK(node_queries());
}

void the_tables_read_back() {
  const cursiv::DefaultAstReflection& r = refl();
  const cursiv::detail::AstMetaData& m = r.metaData();

  // The two rules that write `name` share one entry: the action they name is
  // the same action, so the list holds it once.
  CHECK(std::count_if(m.fields, m.fields + m.fieldCount, [&](const auto& f) {
          const auto* owner = f.owner;
          return owner == kTag<Base> || owner == kTag<Mid> ||
                 owner == kTag<Leaf> || owner == kTag<Holder>;
        }) == 6);

  // Decoded kinds and storages.
  const cursiv::PropertyMetaData& name = desc_of(r, kTag<Base>, "name");
  const cursiv::PropertyMetaData& items = desc_of(r, kTag<Holder>, "items");
  const cursiv::PropertyMetaData& level = desc_of(r, kTag<Holder>, "level");
  const cursiv::PropertyMetaData& tag = desc_of(r, kTag<Holder>, "tag");
  const cursiv::PropertyMetaData& target = desc_of(r, kTag<Holder>, "target");
  CHECK(name.content == FieldContent::value);
  CHECK(name.storage == FieldStorage::direct);
  CHECK(items.content == FieldContent::node);
  CHECK(items.storage == FieldStorage::vector);
  CHECK(level.content == FieldContent::value);
  CHECK(level.storage == FieldStorage::optional);
  CHECK(tag.content == FieldContent::variant);
  CHECK(target.content == FieldContent::reference);
  // The identifier is decoration, but it is filled.
  CHECK(name.name == "name");
  CHECK(target.name == "target");

  // A member records its target types and the class that declares it.
  CHECK(items.targets.size() == 1 && items.targets[0] == kTag<Base>);
  CHECK(items.owner == kTag<Holder>);
  CHECK(target.targets.size() == 1 && target.targets[0] == kTag<Mid>);
  // A value member points at nothing; its owner is a class the grammar never
  // builds and never points at, which is why owners are a type source of their
  // own.
  CHECK(name.targets.empty());
  CHECK(name.owner == kTag<Base>);

  // Built types and the pointee of a node member, each once.
  CHECK(std::count_if(m.types, m.types + m.typeCount, [](const auto* t) {
          return t == kTag<Base> || t == kTag<Mid> || t == kTag<Leaf> ||
                 t == kTag<Holder>;
        }) == 4);
  CHECK(r.typeIndexOf(kTag<Base>) != r.typeIndexOf(kTag<Mid>));

  // Self first: a type's own tag is rank 0 of its family, so the exact-type
  // question -- the dominant one -- is one compare.
  CHECK(r.getAllSubTypes(kTag<Base>)[0] == kTag<Base>);
  CHECK(r.getAllSubTypes(kTag<Mid>)[0] == kTag<Mid>);
  CHECK(r.getAllSubTypes(kTag<Leaf>)[0] == kTag<Leaf>);

  CHECK(folds_agree(r));
  CHECK(fields_are_coherent(r));

  cursiv::ReferenceInfo site;
  CHECK(site.filter().types.empty());
  CHECK(r.referenceProperty(kTag<Base>, "name") == nullptr);
  CHECK(r.referenceProperty(kTag<Holder>, "missing") == nullptr);
  site.property = r.referenceProperty(kTag<Holder>, "target");
  CHECK(site.property == &target);
  const auto admits = site.filter();
  CHECK(admits.accepts(kTag<Mid>));
  CHECK(admits.accepts(kTag<Leaf>));
  CHECK(!admits.accepts(kTag<Base>));
  CHECK(!admits.accepts(kTag<Holder>));
}

}  // namespace hier

// The climb writes left/op/right; no directive names them, so nothing in the
// body declares them -- yet the field writer is indexed, and a service asking
// about an operand needs its slot. The rule kind contributes them.
namespace infix {

using namespace tab::climb;

void the_climb_contributes_its_members() {
  const cursiv::DefaultAstReflection& r = refl();
  const cursiv::detail::AstMetaData& m = r.metaData();
  const std::uint16_t left = field_of(r, kTag<Bin>, "left");
  const std::uint16_t op = field_of(r, kTag<Bin>, "op");
  const std::uint16_t right = field_of(r, kTag<Bin>, "right");
  CHECK(left < m.fieldCount && op < m.fieldCount && right < m.fieldCount);
  CHECK(left != right);
  CHECK(m.fields[left].content == cursiv::detail::FieldContent::node);
  CHECK(m.fields[op].content == cursiv::detail::FieldContent::value);
  CHECK(m.fields[op].name == "op");
  CHECK(r.typeIndexOf(kTag<Bin>) != cursiv::kNoType);
  // The operands' pointee is registered as a type even though no rule builds
  // it.
  CHECK(r.typeIndexOf(kTag<Expr>) != cursiv::kNoType);
}

}  // namespace infix

// Two climbs, one class: both rules below build `Two`, over different members.
// A descriptor keyed by type alone would hand the second rule the first's
// three member pointers, silently -- no error, no diagnostic.
namespace climbs {

using namespace tab::climbs;

void two_climbs_over_one_class_keep_their_own_members() {
  cursiv::ParseResult r =
      engine().parse("$twoclimbs 1+2 3@4", cursiv::kNoCancel);
  CHECK(r.accepted);
  auto* const h = r.valueAs<Holder2>();
  CHECK(r.error == cursiv::AstBuildError::None);
  if (h == nullptr || h->a == nullptr || h->b == nullptr) {
    CHECK(false);
    return;
  }
  CHECK(h->a->op == "+" && h->a->left != nullptr && h->a->right != nullptr);
  CHECK(h->a->op2.empty() && h->a->l2 == nullptr && h->a->r2 == nullptr);
  // E2's triple alone -- E1's stayed empty.
  CHECK(h->b->op2 == "@" && h->b->l2 != nullptr && h->b->r2 != nullptr);
  CHECK(h->b->op.empty() && h->b->left == nullptr && h->b->right == nullptr);
}

}  // namespace climbs

namespace region {

using namespace tab::region;

// A nest names both the type it creates and the member it moves into.
void the_nest_names_a_node_member() {
  CHECK(kTag<Wrap>->derivesFrom(kTag<Node>));
  CHECK(!kTag<Node>->derivesFrom(kTag<Wrap>));
  const cursiv::DefaultAstReflection& r = refl();
  CHECK(desc_of(r, kTag<Wrap>, "inner").content ==
        cursiv::detail::FieldContent::node);
  const auto& inner = desc_of(r, kTag<Wrap>, "inner");
  CHECK(inner.targets.size() == 1 && inner.targets[0] == kTag<Node>);
}

// Adoption: `Root` names no type, its head is the node `Inner`'s region
// built, and each `*` wraps what is current.
void adopts_and_wraps() {
  {
    cursiv::ParseResult r = engine().parse("$region abc", cursiv::kNoCancel);
    CHECK(r.accepted && static_cast<bool>(r));
    Node* const n = r.valueAs<Node>();
    CHECK(n != nullptr && n->name == "abc");
    CHECK(cursiv::ast_cast<Wrap>(n) == nullptr);
  }
  {
    cursiv::ParseResult r =
        engine().parse("$region abc * *", cursiv::kNoCancel);
    CHECK(r.accepted && static_cast<bool>(r));
    Node* const outer = r.valueAs<Node>();
    CHECK(outer != nullptr);
    CHECK(cursiv::ast_cast<Wrap>(outer) != nullptr);
    Node* const mid = static_cast<Wrap*>(outer)->inner;
    CHECK(mid != nullptr && cursiv::ast_cast<Wrap>(mid) != nullptr);
    Node* const inner = static_cast<Wrap*>(mid)->inner;
    CHECK(inner != nullptr && inner->name == "abc");
    CHECK(cursiv::ast_cast<Wrap>(inner) == nullptr);
    CHECK(inner->parent == mid && mid->parent == outer);
    CHECK(r.diagnostics.empty());
  }
}

}  // namespace region

// A user enum is a field type as is. With a converter answering the enum it
// is valid, and a plain text payload is also valid: reflection matches the
// enumerator names with no converter at all.
namespace enm {

using namespace tab::enm;

// The reflective default: a plain text rule writes the enum with no converter
// at all.
static_assert(cursiv::detail::has_default_convert<Vis>);

void an_enum_is_a_plain_value_member() {
  const cursiv::DefaultAstReflection& r = refl();
  // No storage, no node, no reference.
  CHECK(desc_of(r, kTag<Decl>, "vis").content ==
        cursiv::detail::FieldContent::value);
}

// A terminal that reads a word in any case through another converts it so.
void an_alias_of_a_folded_word_converts_in_any_case() {
  for (const std::string_view word : {"priv", "PRIV", "Priv"}) {
    const std::string text = "$enum alias " + std::string(word);
    const cursiv::ParseResult r = engine().parse(text, cursiv::kNoCancel);
    const auto* const d = r.valueAs<Decl>();
    const bool ok =
        r.diagnostics.empty() && d != nullptr && d->vis == Vis::priv;
    if (!ok)
      std::printf("alias %.*s: %zu diagnostics%s\n",
                  static_cast<int>(word.size()), word.data(),
                  r.diagnostics.size(),
                  d != nullptr && d->vis == Vis::priv ? "" : ", not priv");
    CHECK(ok);
  }
}

}  // namespace enm

namespace bare {

using namespace tab::bare;

void no_directive_no_columns() {
  const cursiv::DefaultAstReflection& r =
      reflection_of<&tab::bare::generated::G::createAstReflection>();
  CHECK(r.metaData().fieldCount == 0);
  CHECK(r.metaData().typeCount == 1);
  CHECK(r.typeIndexOf(kTag<Node>) != cursiv::kNoType);
}

}  // namespace bare

// The reducer, end to end.

namespace wiring {

using namespace tab::wiring;

// Collapsing a rule must keep the creation its parent appends.
void builds_doc() {
  cursiv::ParseResult r =
      engine().parse("doc item a item b", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* doc = r.valueAs<Doc>();
  CHECK(doc && doc->items.size() == 2);
  CHECK(doc->items[0]->name == "a" && doc->items[1]->name == "b");
  CHECK(doc->items[0]->parent == doc && doc->items[1]->parent == doc);
  CHECK(doc->parent == nullptr);
  CHECK(r.cst().text(doc->items[0]->cstNodeId) == "item a");
  CHECK(r.diagnostics.empty() && r.error == cursiv::AstBuildError::None);
  // The tag is written at construction, so the dynamic question answers
  // without the grammar.
  CHECK(cursiv::ast_cast<Node>(doc->items[0]) != nullptr);
  CHECK(doc->type->name == "Doc");
  // A node keeps an ID, never a tree pointer: the tree it indexes is the
  // result's, and the reader is the one holding it.
  CHECK(doc->cstNodeId == r.cst().entryRoot());

  // One entry per node created, sorted by the node it was built from.
  CHECK(r.nodes().size() == 3);
  bool sorted = true;
  for (std::size_t i = 1; i < r.nodes().size(); ++i)
    if (r.nodes()[i - 1]->cstNodeId >= r.nodes()[i]->cstNodeId) sorted = false;
  CHECK(sorted);
  // The map enumerates every node the builder created, and the entry rule
  // closes last, so its id is the largest.
  CHECK(!r.nodes().empty() && r.nodes().back() == doc);
}

struct CancelledWrites {
  using rows = cursiv::TypeList<std::type_identity<Doc>>;
};

void a_large_reduction_stops_between_values() {
  using namespace cursiv;
  using namespace cursiv::engine;
  static CancellationTokenSource stop;
  static NodeCount calls;
  constexpr auto count = 2 * AstBuilder::kStopRecords;
  const std::string source(count, 'x');
  static constexpr auto visit = [] {
    if (++calls == 1) stop.request_stop();
  };
  const AstRecord fill{
      [](AstBuilder& b, NodeId id, const CstNode& n, DeferredWrite) {
        fill_class<CancelledWrites, 0>(b, b.out.createNode<Doc>(id),
                                       b.inside(id, n));
      },
      {}};
  const AstRecord gather{
      [](AstBuilder& b, NodeId id, const CstNode&, DeferredWrite) {
        std::span<const std::string_view> parts;
        (void)b.parts(id, parts);
      },
      {}};
  const AstRecord fold{
      [](AstBuilder& b, NodeId id, const CstNode&, DeferredWrite) {
        visit();
        (void)b.folds(id);
        CHECK(false);
      },
      {}};
  const AstWrite write = [](AstBuilder&, AstNode*, const Pending&) { visit(); };
  const AstText convert[] = {
      {[](AstBuilder&, NodeId, std::span<const std::string_view>,
          std::string_view& out) {
        visit();
        out = "x";
        return true;
      }}};
  const AstText* block = convert;
  const DeferredWrite deferred{0, 0};
  const ElementFacts word{.fold = 1, .doc = {}};
  const std::uint16_t row = 0;
  const GrammarFacts grammar{
      .elements = &word, .elementOf = &row, .elementCount = 1, .words = {}};
  AstTables tables{};
  tables.grammar = &grammar;
  tables.meta = tab::generated::All::kAst.meta;
  tables.writeCount = 1;
  tables.elementCount = tables.recordCount = 2;
  tables.deferred = &deferred;
  tables.writes = &write;
  tables.texts.blocks = &block;
  for (const auto root : {fill, gather, fold}) {
    Cst tree;
    tree.reset(source);
    {
      CstBuilder tape(tree);
      tape.reserveRecords(count + 1);
      for (NodeId i = 0; i < count; ++i) tape.stream().leaf(i, i + 1, 0);
      tape.stream().close(0, count, count + 1, 1);
      tape.finish(count, true);
    }
    tables.records = &root;
    stop = CancellationTokenSource{};
    calls = 0;
    try {
      (void)AstBuilder::build(tables, std::move(tree), stop.get_token());
      CHECK(false);
    } catch (const OperationCancelled&) {
      CHECK(calls > 0 && calls < count);
    }
  }
}

void structural_errors() {
  // A tree that never parsed: nothing to materialise.
  cursiv::Cst empty;
  cursiv::ParseResult none = cursiv::engine::AstBuilder::build(
      tab::generated::All::kAst, std::move(empty), cursiv::kNoCancel);
  CHECK(!none && none.error == cursiv::AstBuildError::NoEntry);
  CHECK(none.value == nullptr);

  // Trailing garbage does not reject: the recovery reads past it and the
  // verdict lives in `recovered()` -- the AST is built anyway, since
  // completion works on broken documents.
  cursiv::ParseResult tail =
      engine().parse("doc item a %%%", cursiv::kNoCancel);
  CHECK(tail.cst().hasEntry() && tail.cst().accepted() &&
        tail.cst().recovered());
  auto* doc = tail.valueAs<Doc>();
  CHECK(doc != nullptr && doc->items.size() == 1);
}

// A hand-built tape's entry may name nothing, answered without a crash: (1) a
// root past the end of the tape, (2) a root that reduces to nothing, (3) an
// extent out of bounds.
void a_hand_built_entry_is_answered_not_trusted() {
  const cursiv::engine::AstTables& tables = tab::generated::All::kAst;
  // (1) Out of range. The public wrapper refuses to bind a root that names no
  // record, so the tape comes back with no entry at all rather than with a
  // wild one.
  {
    cursiv::Cst cst;
    cst.reset("doc item a");
    {
      cursiv::CstBuilder b(cst);
      b.reserveRecords(1);
      b.stream().leaf(0, 3, 0);
      b.finish(5000000, true);
    }
    CHECK(!cst.hasEntry());
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(!r && r.error == cursiv::AstBuildError::NoEntry);
    CHECK(r.value == nullptr);
    CHECK(r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::ConversionError);
  }
  // A tape that gave up its repair has no entry and its own diagnostics, which
  // already say why: the builder adds none.
  {
    cursiv::Cst cst;
    cst.reset("doc item a");
    {
      cursiv::CstBuilder b(cst);
      b.reserveRecords(1);
      b.stream().leaf(0, 3, 0);
      b.noteRepair(cursiv::DiagnosticKind::Deleted, cursiv::kNoElement, 0, 3);
      b.finish(cursiv::kNoNode, false);
    }
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(!r && r.error == cursiv::AstBuildError::NoEntry);
    CHECK(r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted);
  }
  // (2) In range and unreducible. A single hidden leaf as the root: the scan
  // skips it, nothing is pushed, and the result is the empty stack -- which is
  // `nullptr`, and `malformed_cst`, and not whatever the allocator left there.
  {
    cursiv::Cst cst;
    cst.reset("doc item a");
    {
      cursiv::CstBuilder b(cst);
      b.reserveRecords(1);
      b.stream().hidden(0, 3, 0);
      b.finish(0, true);
    }
    CHECK(cst.hasEntry());
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(!r && r.error == cursiv::AstBuildError::MalformedCst);
    CHECK(r.value == nullptr);
  }
  // (3) The root exists, but its extent underflows or reaches before the tape.
  for (const cursiv::NodeCount extent : {0u, 2u, 0xffffffffu}) {
    cursiv::Cst cst;
    cst.reset("doc item a");
    {
      cursiv::CstBuilder b(cst);
      b.reserveRecords(1);
      b.stream().close(0, 3, extent, 0);
      b.finish(0, true);
    }
    CHECK(cst.hasEntry());
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(!r && r.error == cursiv::AstBuildError::MalformedCst);
    CHECK(r.value == nullptr);
  }
}

}  // namespace wiring

namespace vocab {

using namespace tab::vocab;

// The document that exercises every member form at once; the move tests
// reuse it, because a result carrying references is what a move must keep
// readable.
cursiv::ParseResult parse_full() {
  cursiv::ParseResult r = engine().parse(
      "target aa target bb ! level 7 small 5 tag 42 see aa maybe bb "
      "also aa also bb",
      cursiv::kNoCancel);
  CHECK(r.accepted);
  return r;
}

void whole_vocabulary() {
  cursiv::ParseResult r = parse_full();
  CHECK(static_cast<bool>(r) && r.diagnostics.empty());
  auto* rec = r.valueAs<Rec>();
  CHECK(rec != nullptr);
  CHECK(rec->targets.size() == 2 && rec->targets[0]->name == "aa");
  CHECK(rec->targets[1]->parent == rec);
  CHECK(rec->flagged);  // ?= writes the fact
  CHECK(rec->level.has_value() && *rec->level == 7);
  CHECK(rec->small == 5);
  CHECK(rec->tag.index() == 0 && std::get<0>(rec->tag) == 42);

  const cursiv::DefaultAstReflection& tables = refl();
  const std::uint16_t one = field_of(tables, kTag<Rec>, "one");
  const std::uint16_t maybe = field_of(tables, kTag<Rec>, "maybe");
  const std::uint16_t also = field_of(tables, kTag<Rec>, "also");
  // One handle per written reference, in write order: `one`, `maybe`, then
  // the two of `also` at their positions in the vector.
  CHECK(r.references->handles.size() == 4);
  CHECK(r.references->handles[0].owner == rec &&
        r.references->handles[0].field == one &&
        r.references->handles[0].index == 0);
  CHECK(r.references->handles[1].field == maybe &&
        r.references->handles[1].index == 0);
  CHECK(r.references->handles[2].field == also &&
        r.references->handles[2].index == 0);
  CHECK(r.references->handles[3].field == also &&
        r.references->handles[3].index == 1);
  // The three storage forms of a reference, read back through the reflection.
  CHECK(desc_of(tables, kTag<Rec>, "one").storage ==
        cursiv::detail::FieldStorage::direct);
  CHECK(desc_of(tables, kTag<Rec>, "maybe").storage ==
        cursiv::detail::FieldStorage::optional);
  CHECK(desc_of(tables, kTag<Rec>, "also").storage ==
        cursiv::detail::FieldStorage::vector);

  // The name is a view, the span of its source kept beside it.
  const auto span = cursiv::detail::RefAccess::of(rec->one).span;
  CHECK(rec->one.refText == "aa" &&
        r.cst().text().substr(span.begin, span.end - span.begin) == "aa");
  CHECK(rec->one.get() == nullptr);
  CHECK(rec->one.resolve() == cursiv::RefState::Unresolved);
  CHECK(!r.references->anyUnresolved());
  // The converted one carries its converter's answer, not the spelling --
  // bytes that live in the tree's own resource, nowhere in the document.
  CHECK(rec->maybe.has_value() && rec->maybe->refText == "BB");
  CHECK(rec->also.size() == 2 && rec->also[1].refText == "bb");
  // The handle is an index, so it survives the growth that relocated every
  // element of the vector.
  CHECK(&rec->also[r.references->handles[3].index] == &rec->also.back());
  CHECK(rec->also[r.references->handles[2].index].refText == "aa");
}

void minimal_document() {
  cursiv::ParseResult r = engine().parse("see aa", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* rec = r.valueAs<Rec>();
  CHECK(rec != nullptr);
  CHECK(!rec->flagged);
  CHECK(!rec->level.has_value());  // an option not taken writes nothing
  CHECK(rec->targets.empty() && rec->also.empty());
  // An optional<reference<T>> not taken produces no handle.
  CHECK(!rec->maybe.has_value());
  CHECK(r.references->handles.size() == 1);
  CHECK(r.references->handles[0].field == field_of(refl(), kTag<Rec>, "one"));
}

void other_variant_branch() {
  cursiv::ParseResult r = engine().parse("tag abc see aa", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* rec = r.valueAs<Rec>();
  CHECK(rec != nullptr && rec->tag.index() == 1);
  CHECK(std::get<1>(rec->tag) == "abc");
}

// Collect and continue: the converter refuses, the member keeps its default,
// the diagnostic is positioned, and everything after it is still built.
void conversion_failure_continues() {
  cursiv::ParseResult r =
      engine().parse("small 5000 see aa also bb", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* rec = r.valueAs<Rec>();
  CHECK(rec != nullptr);
  CHECK(rec->small == 0);
  CHECK(r.diagnostics.size() == 1);
  CHECK(r.diagnostics[0].message == "small is at most 999");
  CHECK(r.cst().text().substr(r.diagnostics[0].begin,
                              r.diagnostics[0].end - r.diagnostics[0].begin) ==
        "5000");
  CHECK(rec->one.refText == "aa" && rec->also.size() == 1);
  CHECK(r.error == cursiv::AstBuildError::None);
}

void assigning_again_keeps_one_reference_site() {
  support::World<> world;
  auto& language = support::add_language<cursiv::CoreServices>(
      world.shared, {"all", {".all"}, {}}, tab::generated::All::createParser(),
      tab::generated::All::createAstReflection());
  auto r = engine().parse("$rebind aa cc ee ff", cursiv::kNoCancel);
  auto* rec = r.valueAs<Rec>();
  CHECK(r.accepted && rec && r.diagnostics.empty());
  if (!rec || !rec->maybe || rec->also.size() != 2) return;
  CHECK(rec->one.refText == "aa" && rec->maybe->refText == "cc");
  CHECK(r.references->handles.size() == 4);
  rec->also.reserve(rec->also.capacity() + 1);
  std::uint32_t rank = 0;
  for (auto* slot : {&rec->one, &*rec->maybe, &rec->also[0], &rec->also[1]}) {
    const auto& ref = cursiv::detail::RefAccess::of(*slot);
    CHECK(ref.handle == rank && ref.resolver == r.references.get());
    CHECK(&refl().metaData().reference(r.references->handles[rank]) == &ref);
    ++rank;
  }

  // Both visitors see each surviving site once. The linker finds no target
  // for any of the four names in this detached tree.
  r.references->linker = language.linker.get();
  r.references->force(r.references->handles, cursiv::kNoCancel);
  std::vector<cursiv::TextOffset> unresolved;
  std::vector<std::uint32_t> listed;
  r.references->visitUnresolved(
      cursiv::kNoCancel, [&](cursiv::LinkingErrorKind why, auto begin, auto,
                             const cursiv::ReferenceInfo& site) {
        CHECK(why == cursiv::LinkingErrorKind::NotFound);
        unresolved.push_back(begin);
        // A position exists for a list element only.
        CHECK(site.index.has_value() == (site.property->name == "also"));
        if (site.index) listed.push_back(*site.index);
      });
  CHECK(unresolved.size() == 4);
  std::sort(listed.begin(), listed.end());
  CHECK((listed == std::vector<std::uint32_t>{0, 1}));
  std::sort(unresolved.begin(), unresolved.end());
  CHECK(std::adjacent_find(unresolved.begin(), unresolved.end()) ==
        unresolved.end());

  Target target;
  for (auto* ref : {&rec->one, &*rec->maybe, &rec->also[0], &rec->also[1]}) {
    cursiv::detail::RefAccess::of(*ref).node() = &target;
    cursiv::detail::RefAccess::of(*ref).state = cursiv::RefState::Resolved;
  }
  std::vector<cursiv::TextOffset> resolved;
  r.references->visitResolved(
      r.references->handles, cursiv::kNoCancel,
      [&](auto begin, auto, const cursiv::AstNode& node, bool multi) {
        CHECK(&node == &target && !multi);
        resolved.push_back(begin);
      });
  std::sort(resolved.begin(), resolved.end());
  CHECK(resolved == unresolved);
}

// A reference is one site of one tree: never copied, only moved into place.
static_assert(!std::is_copy_constructible_v<cursiv::reference<Target>> &&
              !std::is_copy_assignable_v<cursiv::reference<Target>> &&
              !std::is_copy_constructible_v<cursiv::multi_reference<Target>> &&
              !std::is_copy_assignable_v<cursiv::multi_reference<Target>> &&
              std::is_nothrow_move_constructible_v<cursiv::reference<Target>>);

}  // namespace vocab

// A mark is the text of the run it wraps and a doc the prose of what it
// documents: a payload reads through either, and so does the spelling a
// literal into a member is checked by.
namespace wrapped {

struct Fence {};
using Plus = std::remove_cvref_t<decltype(cursiv::GrammarSpec::lit<"+">)>;
template <class E>
using payload = typename cursiv::detail::payload_of<E>::type;
template <class E>
using spelling = typename cursiv::detail::lit_payloads<E>::type;
static_assert(
    std::is_same_v<payload<cursiv::detail::Mark<Fence, Plus>>, payload<Plus>>);
static_assert(std::is_same_v<spelling<cursiv::detail::Mark<Fence, Plus>>,
                             spelling<Plus>>);
static_assert(
    std::is_same_v<payload<cursiv::detail::Doc<Plus, "plus">>, payload<Plus>>);
static_assert(std::is_same_v<spelling<cursiv::detail::Doc<Plus, "plus">>,
                             spelling<Plus>>);
static_assert(!std::is_same_v<spelling<Plus>, cursiv::TypeList<>>);

}  // namespace wrapped

// `variant<boolean, float64, string_view>`: a bool and a double convert to
// each other, so the alternative whose type is the converter's result is
// chosen first.
namespace exact {

using namespace tab::exact;

// Validation accepts all three, where the constructibility scan alone would
// have refused bool and double.
void every_alternative_is_kept() {
  const cursiv::DefaultAstReflection& r = refl();
  CHECK(desc_of(r, kTag<Val>, "v").content ==
        cursiv::detail::FieldContent::variant);
}

void each_payload_goes_to_its_own_slot() {
  const cursiv::Parser& engine = ast_builder::engine();
  cursiv::ParseResult rb = engine.parse("$exact true", cursiv::kNoCancel);
  auto* b = rb.valueAs<Val>();
  CHECK(rb.accepted);
  CHECK(b != nullptr && std::holds_alternative<bool>(b->v));
  CHECK(b != nullptr && std::get<bool>(b->v));

  cursiv::ParseResult rf = engine.parse("$exact false", cursiv::kNoCancel);
  auto* f = rf.valueAs<Val>();
  CHECK(f != nullptr && std::holds_alternative<bool>(f->v));
  CHECK(f != nullptr && !std::get<bool>(f->v));

  cursiv::ParseResult rn = engine.parse("$exact 42", cursiv::kNoCancel);
  auto* n = rn.valueAs<Val>();
  CHECK(n != nullptr && std::holds_alternative<double>(n->v));
  CHECK(n != nullptr && std::get<double>(n->v) == 42.0);

  cursiv::ParseResult rp = engine.parse("$exact 50%", cursiv::kNoCancel);
  auto* p = rp.valueAs<Val>();
  CHECK(p != nullptr && std::holds_alternative<double>(p->v));
  CHECK(p != nullptr && std::get<double>(p->v) == 0.5);

  cursiv::ParseResult rs = engine.parse("$exact abc", cursiv::kNoCancel);
  auto* s = rs.valueAs<Val>();
  CHECK(s != nullptr && std::holds_alternative<std::string_view>(s->v));
  CHECK(s != nullptr && std::get<std::string_view>(s->v) == "abc");
}

}  // namespace exact

// An annotated terminal with no converter: the writer emplaces the
// annotated type, as the exactness round counts it.
namespace annot {

using namespace tab::annot;

void annotated_terminal_goes_to_its_annotated_slot() {
  const cursiv::Parser& engine = ast_builder::engine();
  cursiv::ParseResult rn = engine.parse("$annot 42", cursiv::kNoCancel);
  auto* const n = rn.valueAs<Val>();
  CHECK(rn.error == cursiv::AstBuildError::None && rn.diagnostics.empty());
  CHECK(n != nullptr && std::holds_alternative<std::int64_t>(n->v));
  CHECK(n != nullptr && std::get<std::int64_t>(n->v) == 42);

  cursiv::ParseResult rw = engine.parse("$annot abc", cursiv::kNoCancel);
  auto* const w = rw.valueAs<Val>();
  CHECK(w != nullptr && std::holds_alternative<std::string_view>(w->v));
  CHECK(w != nullptr && std::get<std::string_view>(w->v) == "abc");
}

}  // namespace annot

// The same check with no string_view alternative to fall into: the exactness
// round counts `int32`, so the writer may not take the candidate list's head
// (`double`) instead.
namespace annot2 {

using namespace tab::annot2;

void the_validated_alternative_is_the_written_one() {
  cursiv::ParseResult r = engine().parse("$annot2 42", cursiv::kNoCancel);
  auto* const v = r.valueAs<Num>();
  CHECK(r.error == cursiv::AstBuildError::None);
  CHECK(v != nullptr && std::holds_alternative<std::int32_t>(v->n));
  CHECK(v != nullptr && std::get<std::int32_t>(v->n) == 42);
}

}  // namespace annot2

// An override replacing only a body keeps the base's converter, as type
// deduction does.
namespace over {

using N = tdual::N;
using Base = tdual::G;
using DerivedHex = typename cursiv::detail::ResolveOverride<
    tdual::D2>::template rule<Base::HEX>;

// The chain answers the base's converter, and with it the base's type.
static_assert(std::is_same_v<cursiv::detail::converter_rule_t<DerivedHex>,
                             cursiv::detail::conv_t<Base::HEX>>);
static_assert(cursiv::detail::text_value<DerivedHex>::converted);
// `std::size_t` and not `uint64_t`: the converter answers `t.size() * 1000`,
// so the rule's type follows the width of the target, not a spelling that only
// matches it on a 64-bit one.
static_assert(
    std::is_same_v<cursiv::detail::rule_type_t<DerivedHex>, std::size_t>);
// ...so the conversion entry keeps the rule: erasing it is only free for a
// converter-less rule answering string_view.
static_assert(!cursiv::detail::erased_src<
              cursiv::detail::text_payload<DerivedHex>>::erasable);
static_assert(
    std::is_same_v<
        cursiv::detail::erased_src_t<cursiv::detail::text_payload<DerivedHex>>,
        cursiv::detail::text_payload<DerivedHex>>);

void an_override_runs_the_converter_it_inherited(const cursiv::Parser& parser) {
  cursiv::ParseResult r = parser.parse("0X1f", cursiv::kNoCancel);
  CHECK(r.error == cursiv::AstBuildError::None && r.diagnostics.empty());
  const N* n = r.valueAs<N>();
  if (n == nullptr || n->n != 4000) {
    std::printf("FAIL: 0X1f converted to %llu\n",
                n == nullptr ? 0ull : static_cast<unsigned long long>(n->n));
    ++cursiv::test::failures;
  }
}

// An override that names a target type replaces its base's converter: that
// type's own conversion reads the text.
using DecimalHex = typename cursiv::detail::ResolveOverride<
    tdual::D2>::template rule<Base::DEC>;
static_assert(
    std::is_same_v<cursiv::detail::rule_type_t<DecimalHex>, std::uint64_t>);
static_assert(std::is_same_v<cursiv::detail::converter_rule_t<DecimalHex>,
                             cursiv::default_converter<std::uint64_t>>);

void an_override_naming_a_target_converts_to_it(const cursiv::Parser& parser) {
  cursiv::ParseResult r = parser.parse("dec 10", cursiv::kNoCancel);
  CHECK(r.error == cursiv::AstBuildError::None && r.diagnostics.empty());
  const N* n = r.valueAs<N>();
  if (n == nullptr || n->n != 10) {
    std::printf("FAIL: 10 converted to %llu\n",
                n == nullptr ? 0ull : static_cast<unsigned long long>(n->n));
    ++cursiv::test::failures;
  }
}

// An override that restates only the body keeps the converter of the rule it
// overrode -- the middle grammar's, not the base's.
using ChainHex = typename cursiv::detail::ResolveOverride<
    tdual::D2>::template rule<Base::TEN>;
static_assert(
    std::is_same_v<cursiv::detail::rule_type_t<ChainHex>, std::uint32_t>);
static_assert(std::is_same_v<cursiv::detail::converter_rule_t<ChainHex>,
                             cursiv::detail::text_conv<tdual::D1::tens_conv>>);

void an_override_keeps_the_converter_it_replaced(const cursiv::Parser& parser) {
  cursiv::ParseResult r = parser.parse("ten 0Y1f", cursiv::kNoCancel);
  CHECK(r.error == cursiv::AstBuildError::None && r.diagnostics.empty());
  const N* n = r.valueAs<N>();
  if (n == nullptr || n->n != 40) {
    std::printf("FAIL: 0Y1f converted to %llu\n",
                n == nullptr ? 0ull : static_cast<unsigned long long>(n->n));
    ++cursiv::test::failures;
  }
}

}  // namespace over

// A create keeps the writes made before it in the sequence: the node it makes
// holds them.
namespace precreate {

void a_create_keeps_the_writes_before_it(const cursiv::Parser& parser) {
  cursiv::ParseResult r = parser.parse("fn run ()", cursiv::kNoCancel);
  CHECK(r.error == cursiv::AstBuildError::None && r.diagnostics.empty());
  const auto* f = r.valueAs<tdual::Function>();
  if (f == nullptr || f->name != "run") {
    std::printf("FAIL: the Function lost the name written before it\n");
    ++cursiv::test::failures;
  }
}

}  // namespace precreate

// `admits` counts the alternatives that accept the payload, so
// `variant<A*, B*>` is not ambiguous; the field keeps every target.
namespace nodealt {

using namespace tab::nodealt;

// Both families are reachable from the member, in declaration order, and the
// position is the alternative to emplace.
void both_families_are_reachable() {
  const cursiv::DefaultAstReflection& r = refl();
  const cursiv::PropertyMetaData& v = desc_of(r, kTag<H>, "v");
  CHECK(v.targets.size() == 2);
  CHECK(v.targets[0] == kTag<A>);
  CHECK(v.targets[1] == kTag<B>);
}

void both_node_alternatives_build() {
  const cursiv::Parser& engine = ast_builder::engine();
  cursiv::ParseResult ra = engine.parse("@ax", cursiv::kNoCancel);
  auto* const ha = ra.valueAs<H>();
  CHECK(ra.error == cursiv::AstBuildError::None);
  CHECK(ha != nullptr && std::holds_alternative<A*>(ha->v));
  CHECK(ha != nullptr && std::get<A*>(ha->v)->a == "ax");

  // The second alternative -- the one a head-only target cannot find.
  cursiv::ParseResult rb = engine.parse("#by", cursiv::kNoCancel);
  auto* const hb = rb.valueAs<H>();
  CHECK(rb.error == cursiv::AstBuildError::None);
  CHECK(hb != nullptr && std::holds_alternative<B*>(hb->v));
  CHECK(hb != nullptr && std::get<B*>(hb->v)->b == "by");
  CHECK(hb != nullptr && std::get<B*>(hb->v)->parent == hb);
}

// A node held in a variant is a child the reflection visits.
void the_variant_child_is_visited() {
  const cursiv::Parser& engine = ast_builder::engine();
  cursiv::ParseResult ra = engine.parse("@ax", cursiv::kNoCancel);
  auto* const ha = ra.valueAs<H>();
  CHECK(ha != nullptr);
  if (ha == nullptr) return;
  std::string seen;
  refl().visitProperties(
      *ha, [&](std::string_view name, std::uint32_t, cursiv::AstNode& c) {
        seen += name;
        seen += c.parent == ha ? "+" : "-";
      });
  CHECK(seen == "v+");
}

}  // namespace nodealt

namespace nest {

using namespace tab::nested;

// A walk reads what a node contains, a parent first, and skips what is pruned;
// a walk up finds the nearest node of a class, the node itself first.
void a_walk_reads_what_a_node_contains() {
  cursiv::ParseResult r =
      engine().parse("$nest pub a . b !!", cursiv::kNoCancel);
  N* const outer = r.valueAs<N>();
  CHECK(outer != nullptr && outer->child != nullptr);
  if (outer == nullptr || outer->child == nullptr) return;
  std::vector<const cursiv::AstNode*> all;
  cursiv::visitAllContents(
      refl(), *outer, [&](cursiv::AstNode& node) { all.push_back(&node); });
  CHECK(all.size() >= 2);
  if (!all.empty()) CHECK(all.front() == outer->child);
  CHECK(std::ranges::find(all, outer) == all.end());
  std::size_t direct = 0, pruned = 0;
  cursiv::visitContents(refl(), *outer, [&](cursiv::AstNode&) { ++direct; });
  cursiv::visitAllContents(refl(), *outer, [&](cursiv::AstNode&) {
    ++pruned;
    return cursiv::AstWalk::Prune;
  });
  CHECK(direct != 0 && pruned == direct && pruned < all.size());
  CHECK(cursiv::containerOfType<N>(all.back()) != nullptr);
  CHECK(cursiv::containerOfType<N>(outer) == outer);
  CHECK(cursiv::containerOfType<N>(nullptr) == nullptr);
}

void nest_chain() {
  cursiv::ParseResult r =
      engine().parse("$nest pub a . b !!", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  N* const outer = r.valueAs<N>();
  CHECK(outer != nullptr);
  // Two nests, so a chain of two wrappers over the node the rule built.
  N* const middle = outer->child;
  CHECK(middle != nullptr);
  N* const inner = middle->child;
  CHECK(inner != nullptr && inner->child == nullptr);
  CHECK(inner->parent == middle && middle->parent == outer);
  CHECK(outer->parent == nullptr);
  // The directives wrote the node current at their point in source order --
  // the innermost one.
  CHECK(inner->pub && !middle->pub && !outer->pub);
  // A data rule's value is the join of its parts: the raw spelling would be
  // "a . b", trivia included.
  CHECK(inner->name == "a.b");
  CHECK(outer->name.empty() && middle->name.empty());
  // Three nodes -- the rule's own and the two wrappers -- and the map is
  // sorted although the wrappers were created out of scan order (their rule
  // closes after them).
  CHECK(r.nodes().size() == 3);
  bool sorted = true;
  for (std::size_t i = 1; i < r.nodes().size(); ++i)
    if (r.nodes()[i - 1]->cstNodeId >= r.nodes()[i]->cstNodeId) sorted = false;
  CHECK(sorted);
  // Each wrapper spans the node it wraps, which spans what the rule read
  // before the first nest.
  CHECK(r.cst().text(inner->cstNodeId) == "pub a . b");
  CHECK(r.cst().text(middle->cstNodeId) == "pub a . b !");
  // The outermost wrapper is the root, and the entry's record is its.
  CHECK(r.cst().text(outer->cstNodeId) == "$nest pub a . b !!");
}

}  // namespace nest

// After a wrap the reducer holds the wrapper, of another class than the
// rule's element declares: what follows asks the node its class.
namespace wrapper {

using namespace tab::wrapper;

// A list makes room for what its own node reads: the region goes on to the
// wrappers around it, and what they read is not this one's.
void a_wrapper_makes_room_for_its_own_list() {
  constexpr int kWrappers = 2000;
  std::string text = "$listed a";
  for (int i = 0; i < kWrappers; ++i) text += " ! b c";
  const cursiv::ParseResult r = engine().parse(text, cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  int wrappers = 0;
  for (const Listed* at = r.valueAs<Listed>(); at != nullptr;
       at = cursiv::ast_cast<Listed>(at->child)) {
    ++wrappers;
    CHECK(at->items.size() == 2 && at->items.capacity() <= 4);
  }
  CHECK(wrappers == kWrappers);
}

void wrapper_owns_what_follows_the_nest() {
  cursiv::ParseResult r = engine().parse("$wrapper a ! ?", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  Wrap* const w = r.valueAs<Wrap>();
  CHECK(w != nullptr && cursiv::ast_cast<Wrap>(w) != nullptr);
  if (w == nullptr) return;
  // The flag reached the wrapper, and the rule's own node kept the name.
  CHECK(w->flag);
  CHECK(w->child != nullptr && w->child->name == "a");
  CHECK(cursiv::ast_cast<Wrap>(w->child) == nullptr);
  CHECK(r.diagnostics.empty());
  // The wrapper is the root, so the entry's record is its; the rule's own
  // node spans what the rule read before the nest.
  CHECK(r.cst().text(w->cstNodeId) == "$wrapper a ! ?");
  CHECK(r.cst().text(w->child->cstNodeId) == "a");
  CHECK(w->child->parent == w);
}

// A member of the rule's declared class written after the nest reaches the
// wrapper -- legal here since `Wrap` derives from `Inner`. Where the two are
// unrelated, the current-node timeline refuses the write at compile time.

// A parent adopts the result of a nesting rule. The rule's element says
// `Inner`, the value is a `Wrap` -- here `Wrap` is an `Inner`, so the adoption
// is legal and the pointer is sound.
void adopts_the_wrapper_as_itself() {
  cursiv::ParseResult r = engine().parse("$adopt a ! b !", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* doc = r.valueAs<tab::adoptwrap::Doc>();
  CHECK(doc != nullptr && doc->items.size() == 2);
  // What went into the vector is the wrapper, and it answers as one.
  CHECK(cursiv::ast_cast<Wrap>(doc->items[0]) != nullptr);
  CHECK(static_cast<Wrap*>(doc->items[0])->child->name == "a");
  CHECK(doc->items[1]->parent == doc);
}

}  // namespace wrapper

namespace move {

using namespace tab::move;

cursiv::ParseResult parse(std::string_view text) {
  cursiv::ParseResult r = engine().parse(text, cursiv::kNoCancel);
  CHECK(r.accepted);
  return r;
}

// The tree lives in a heap cell the result owns, so a move leaves it where it
// was -- and the IDs a node and a reference carry keep denoting the same
// records, because the tape they index moved with it.
void move_keeps_the_views_valid() {
  cursiv::ParseResult r = vocab::parse_full();
  const cursiv::Cst* const before = &r.cst();
  auto* const rec = r.valueAs<tab::vocab::Rec>();
  const cursiv::NodeId root = rec->cstNodeId;

  std::vector<cursiv::ParseResult> box;
  box.push_back(std::move(r));

  CHECK(&box[0].cst() == before);
  CHECK(box[0].value == rec);
  CHECK(box[0].value->cstNodeId == root);
  // The IDs still denote the same records in the moved-to result's tree.
  CHECK(box[0].cst().text(root).starts_with("target aa"));
  const auto span = cursiv::detail::RefAccess::of(rec->one).span;
  CHECK(box[0].cst().text().substr(span.begin, span.end - span.begin) ==
        "aa");  // a reference's source
  CHECK(box[0].references->handles[0].owner == rec);
  CHECK(static_cast<bool>(box[0]));
}

// Move-assignment over a live result: the tree, its pool and the map on it
// all change hands, and the new value answers from the new tree.
void move_assignment_takes_the_new_tree() {
  cursiv::ParseResult a = parse("x aa");
  cursiv::ParseResult b = parse("x bb");
  CHECK(a.valueAs<Node>()->name == "aa");
  a = std::move(b);
  CHECK(a.valueAs<Node>()->name == "bb");
  CHECK(a.nodes().size() == 1 && a.nodes()[0] == a.value);
}

void self_assignment_is_a_no_op() {
  cursiv::ParseResult a = parse("x aa");
  cursiv::ParseResult& self = a;
  a = std::move(self);
  CHECK(a.valueAs<Node>()->name == "aa");
}

}  // namespace move

// An infix record has three visible children in order: left, operator,
// right. Precedence shows as nesting; a lone primary commits no infix
// record.
namespace climb {

using namespace tab::climb;

std::int32_t leaf_value(Expr* e) {
  const Num* const n = cursiv::ast_cast<Num>(e);
  return n != nullptr ? n->value : -1;
}

void infix_tree() {
  cursiv::ParseResult r = engine().parse("$climb 1+2*3", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* root = r.valueAs<Bin>();
  CHECK(root != nullptr && cursiv::ast_cast<Bin>(root) != nullptr);
  CHECK(root->op == "+");
  CHECK(leaf_value(root->left) == 1);
  CHECK(cursiv::ast_cast<Bin>(root->right) != nullptr);
  auto* rhs = static_cast<Bin*>(root->right);
  CHECK(rhs->op == "*" && leaf_value(rhs->left) == 2 &&
        leaf_value(rhs->right) == 3);
  // The operands are the climb's children, so the parents are the climb's.
  CHECK(root->left->parent == root && rhs->parent == root);
  CHECK(rhs->left->parent == rhs);
  CHECK(root->parent == nullptr);
  CHECK(r.nodes().size() == 5);  // three primaries, two operators
}

void infix_left_nesting_and_trivia() {
  // Spaces put hidden children between the three semantic ones.
  cursiv::ParseResult r = engine().parse("$climb 1 * 2 + 3", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* root = r.valueAs<Bin>();
  CHECK(root != nullptr && root->op == "+");
  CHECK(cursiv::ast_cast<Bin>(root->left) != nullptr &&
        leaf_value(root->right) == 3);
  auto* lhs = static_cast<Bin*>(root->left);
  CHECK(lhs->op == "*" && leaf_value(lhs->left) == 1 &&
        leaf_value(lhs->right) == 2);
}

void infix_single_primary() {
  cursiv::ParseResult r = engine().parse("$climb 7", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  // No operator, no climb record: the entry's result is the primary.
  CHECK(cursiv::ast_cast<Num>(r.value) != nullptr);
  CHECK(cursiv::ast_cast<Bin>(r.value) == nullptr);
  CHECK(r.valueAs<Num>()->value == 7);
}

}  // namespace climb

// The factorer lifts a directive shared by a body-root choice of creates:
// the branch's node then takes every effect of the body.
namespace hoist {

using namespace tab::hoist;

void a_hoisted_write_reaches_the_branch() {
  cursiv::ParseResult r = engine().parse("$hoist x[ y]", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r) &&
        r.error == cursiv::AstBuildError::None);
  CHECK(r.diagnostics.empty());
  auto* const bag = r.valueAs<Bag>();
  CHECK(bag && bag->items.size() == 2);
  if (bag == nullptr || bag->items.size() != 2) return;
  // Each U adopted its branch's node -- no Base of its own was made...
  CHECK(bag->items[0]->type->name == "L");
  CHECK(bag->items[1]->type->name == "V");
  // ...and the write outside the regions went to the adopted node.
  CHECK(bag->items[0]->name == "x");
  CHECK(bag->items[1]->name == "y");
}

}  // namespace hoist

// A rule adopting a node built by a create<> region that a directive one
// level up holds, and the variant where that region is the whole body: both
// must build the same AST. The shape, not the level, is what decides.
namespace held {

using namespace tab::held;

void one(const cursiv::Parser& engine, std::string_view src,
         std::string_view want) {
  cursiv::ParseResult r = engine.parse(src, cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* const doc = r.valueAs<Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  // A real node -- 0x1 is what a fuse over a lost creation leaves behind.
  CHECK(doc->held != nullptr && doc->held != reinterpret_cast<Base*>(1));
  if (doc->held == nullptr || doc->held == reinterpret_cast<Base*>(1)) return;
  CHECK(doc->held->name == want);
  CHECK(doc->held->type->name == "L");
  CHECK(doc->held->parent == doc);
  CHECK(r.diagnostics.empty());
}

void the_collapse_repro_builds_a_correct_ast() {
  one(engine(), "doc let a end", "a");
  one(engine(), "let a", "a");
}

}  // namespace held

// Valid literal payloads still convert for bool, numeric and enum members.
namespace spell {

using namespace tab::spell;

Flag* built(std::string_view text, cursiv::ParseResult& out) {
  out = engine().parse(text, cursiv::kNoCancel);
  if (!out.accepted) return nullptr;
  return out ? out.valueAs<Flag>() : nullptr;
}

void a_spelling_the_member_reads_still_converts() {
  cursiv::ParseResult r1;
  const Flag* const t = built("true 42 slow", r1);
  CHECK(t != nullptr);
  if (t != nullptr) {
    CHECK(t->on == true);
    CHECK(t->count == 42);
    CHECK(t->mode == Mode::slow);
  }
  cursiv::ParseResult r2;
  const Flag* const f = built("false 42 fast", r2);
  CHECK(f != nullptr);
  if (f != nullptr) {
    CHECK(f->on == false);
    CHECK(f->mode == Mode::fast);
  }
  // Not one diagnostic: a spelling that matches an enumerator exactly is what
  // the default converter reads, so nothing is collected at build time.
  CHECK(r1.diagnostics.empty() && r2.diagnostics.empty());
}

}  // namespace spell

// A text member is a `string_view`, written from the matched text or from
// a converter answering a view. Refused: a converter answering a string, and
// `as<T>` with a type that is not text.
namespace textlaw {

using namespace tab::textlaw;

void the_law_leaves_the_safe_combinations_alone() {
  cursiv::ParseResult r =
      engine().parse("$text abc 'xy' 42 HELLO", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r) && r.diagnostics.empty());
  const N* const n = r.valueAs<N>();
  CHECK(n != nullptr);
  if (n == nullptr) return;
  CHECK(n->slice == "abc");
  CHECK(n->viewed == "xy");
  CHECK(n->annotated == 42);
  CHECK(n->built == "hello");
  // A `string_view` member holds a slice of the document; only a converter that
  // builds its text needs a `string`, which owns its bytes.
  const std::string_view src = r.cst().text(r.cst().entryRoot());
  const auto inside = [src](std::string_view v) {
    return v.data() >= src.data() &&
           v.data() + v.size() <= src.data() + src.size();
  };
  CHECK(inside(n->slice) && inside(n->viewed));
}

void optional_strings_own_raw_and_converted_text() {
  for (const auto& [input, expected] :
       {std::pair{"a", "a"},
        std::pair{"another . spelling", "another.spelling"},
        std::pair{"UPPER", "upper"}}) {
    std::string source = "$text abc 'xy' 42 A:";
    source += input;
    const auto parsed = engine().parse(source, cursiv::kNoCancel);
    CHECK(parsed.accepted && parsed.diagnostics.empty());
    const N* const node = parsed.valueAs<N>();
    std::ranges::fill(source, '?');
    CHECK(node && node->name == expected);
  }
}

}  // namespace textlaw

// `default_converter<T>` carrying a `convert` is the conversion, so every
// rule naming T reaches it without repeating a converter function.
namespace own {

using namespace tab::own;

void a_specialised_converter_reaches_its_own_target() {
  cursiv::ParseResult r = engine().parse("$own 42", cursiv::kNoCancel);
  auto* n = r.valueAs<Node>();
  CHECK(n != nullptr && n->share.v == 42);
  CHECK(r.diagnostics.empty());
}

// A member of that type written with no converter of its own is converted by
// it too.
void a_member_of_that_type_is_converted_by_it() {
  cursiv::ParseResult r = engine().parse("$ownplain 42", cursiv::kNoCancel);
  auto* n = r.valueAs<Node>();
  CHECK(n != nullptr && n->share.v == 42);
  CHECK(r.diagnostics.empty());
}

void its_refusal_is_a_diagnostic_and_not_a_crash() {
  cursiv::ParseResult r = engine().parse("$own 240", cursiv::kNoCancel);
  auto* n = r.valueAs<Node>();
  CHECK(n != nullptr && n->share.v == 0);
  CHECK(r.diagnostics.size() == 1 &&
        r.diagnostics[0].message.find("over 100") != std::string::npos);
}

// An enum's own converter is its only reading: a word read in any case is not
// taken for the enumerator it spells once that converter refuses it.
void an_enum_converter_is_the_only_reading() {
  cursiv::ParseResult r = engine().parse("$ownlevel HIGH", cursiv::kNoCancel);
  auto* n = r.valueAs<Node>();
  CHECK(n != nullptr && n->level == Level::low);
  CHECK(r.diagnostics.size() == 1 &&
        r.diagnostics[0].message.find("not LO or HI") != std::string::npos);
}

}  // namespace own

namespace optnode {

using namespace tab::optnode;

std::string walk(const cursiv::AstNode& n) {
  std::string out;
  refl().visitProperties(
      n, [&](std::string_view name, std::uint32_t, cursiv::AstNode&) {
        out += name;
        out += ';';
      });
  return out;
}

void the_reflection_walks_the_optional_child() {
  cursiv::ParseResult r = engine().parse("$opt a b", cursiv::kNoCancel);
  CHECK(r.accepted);
  auto* bag = r.valueAs<Bag>();
  CHECK(bag != nullptr && bag->tail.has_value());
  if (bag == nullptr) return;
  CHECK(walk(*bag) == "head;tail;");
}

void an_absent_one_yields_nothing() {
  cursiv::ParseResult r = engine().parse("$opt a", cursiv::kNoCancel);
  CHECK(r.accepted);
  auto* bag = r.valueAs<Bag>();
  CHECK(bag != nullptr && !bag->tail.has_value());
  if (bag == nullptr) return;
  CHECK(walk(*bag) == "head;");
}

}  // namespace optnode

// `assign<&Num::value>(ref<terminal<as<f>(body)>>)` carries its conversion in
// the rule's own type, so splicing the reference cannot lose it.
namespace inl {

using namespace tab::inl;

void the_inline_slot_converts() {
  cursiv::ParseResult r = engine().parse("$inl ff 10", cursiv::kNoCancel);
  CHECK(r.accepted && !!r);
  auto* d = r.valueAs<Doc>();
  CHECK(d != nullptr && d->nums.size() == 2);
  CHECK(d->nums[0]->value == 255.0 && d->nums[1]->value == 16.0);
}

}  // namespace inl

// The member accepts the whole family; this site accepts `Kind1` alone, and
// the site's own filter is what makes a resolution honour it.
namespace narrow {

using namespace tab::narrow;

void a_narrowed_site_records_and_filters() {
  cursiv::ParseResult r = engine().parse("use abc", cursiv::kNoCancel);
  CHECK(r.accepted);
  auto* const site = static_cast<Site*>(r.value);
  CHECK(site != nullptr);
  if (site == nullptr) return;
  CHECK(r.references->handles.size() == 1);
  const auto& refl = ast_builder::refl();
  auto context = refl.metaData().referenceInfo(r.references->handles.front());
  CHECK(context.container == site && context.narrow != nullptr);
  CHECK(context.property == refl.referenceProperty(kTag<Site>, "broad"));
  const auto narrowed = context.filter();
  CHECK(narrowed.types.size() == 1 && narrowed.types[0] == kTag<Kind1>);
  CHECK(narrowed.branch(kTag<Kind1>) == 0);
  CHECK(narrowed.branch(kTag<Kind2>) == cursiv::detail::kNoBranch);
  context.narrow = nullptr;
  CHECK(context.filter().accepts(kTag<Kind2>));
}

// No rule builds either kind, as when another language builds them: the
// member accepts both through their base, and the site's narrowing keeps one.
void a_class_the_grammar_does_not_index_is_accepted_through_its_base() {
  const cursiv::DefaultAstReflection& refl = ast_builder::refl();
  CHECK(refl.typeIndexOf(kTag<Kind1>) == cursiv::kNoType);
  CHECK(refl.typeIndexOf(kTag<Kind2>) == cursiv::kNoType);
  cursiv::ReferenceInfo site;
  site.property = refl.referenceProperty(kTag<Site>, "broad");
  const auto filter = site.filter();
  CHECK(filter.accepts(kTag<Kind1>));
  CHECK(filter.accepts(kTag<Kind2>));
  CHECK(!filter.accepts(kTag<tab::bare::Node>));
  CHECK(!filter.accepts(nullptr));
}

}  // namespace narrow

// `a + b + (d | e) + c`, where d and e create their own class: the writes
// go to the branch's node, and the rule's type is their common base.
namespace deferred {

using namespace tab::deferred;

void writes_go_to_the_branch_node() {
  cursiv::ParseResult r =
      engine().parse("pets rex #fast dog ! @big tom cat", cursiv::kNoCancel);
  CHECK(r.accepted && static_cast<bool>(r));
  auto* doc = r.valueAs<Doc>();
  CHECK(doc && doc->pets.size() == 2);
  // The branch decided the class; the upstream name, the upstream tag and the
  // downstream tag all reached the node it created.
  CHECK(cursiv::ast_cast<Dog>(doc->pets[0]) != nullptr);
  CHECK(doc->pets[0]->name == "rex");
  CHECK(doc->pets[0]->tags.size() == 2);
  CHECK(doc->pets[0]->tags[0] == "fast" && doc->pets[0]->tags[1] == "big");
  CHECK(static_cast<Dog*>(doc->pets[0])->good);
  CHECK(cursiv::ast_cast<Cat>(doc->pets[1]) != nullptr);
  CHECK(doc->pets[1]->name == "tom" && doc->pets[1]->tags.empty());
  CHECK(r.diagnostics.empty() && r.error == cursiv::AstBuildError::None);
}

}  // namespace deferred

// A base the grammar does not index still hands down what is above it.
namespace unnamed {

using namespace tab::unnamed;

void a_base_the_grammar_does_not_index_keeps_what_is_above_it() {
  const cursiv::DefaultAstReflection& r = refl();
  CHECK(r.typeIndexOf(kTag<Between>) == cursiv::kNoType);
  const cursiv::TypeMetaData bottom = r.getTypeMetaData(kTag<Bottom>);
  CHECK(bottom.superTypes.size() == 1 && bottom.superTypes[0] == kTag<Between>);
  std::vector<std::string_view> names;
  for (const auto* property : bottom.properties)
    names.push_back(property->name);
  CHECK((names == std::vector<std::string_view>{"name", "marked"}));
}

}  // namespace unnamed

}  // namespace

// A class may name a property like a field of every node: the free accessors
// still read the node's own.
void the_accessors_read_past_a_property_of_the_same_name() {
  struct Masking : cursiv::AstNode {
    int parent = 7;
    int type = 8;
    int cstNodeId = 9;
  };
  cursiv::AstNode above;
  Masking node;
  node.AstNode::parent = &above;
  node.AstNode::cstNodeId = 42;
  CHECK(node.parent == 7);
  CHECK(cursiv::parentOf(node) == &above);
  CHECK(cursiv::typeOf(node) == node.AstNode::type);
  CHECK(cursiv::cstNodeIdOf(node) == 42);
  // The root is the top of the tree, the document above it left out.
  CHECK(&cursiv::rootOf(node) == &above);
  CHECK(&cursiv::rootOf(above) == &above);
  // A node built for a record holds it in its own field.
  cursiv::ParseResult result(cursiv::Cst{"x"});
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  const Masking* built = builder.createNode<Masking>(0);
  CHECK(cursiv::cstNodeIdOf(*built) == 0 && built->cstNodeId == 9);
}

void run() {
  the_accessors_read_past_a_property_of_the_same_name();
  // The tables the generator wrote, read back through the reflection.
  hier::a_tag_answers_its_family();
  hier::the_tables_read_back();
  unnamed::a_base_the_grammar_does_not_index_keeps_what_is_above_it();
  infix::the_climb_contributes_its_members();
  region::the_nest_names_a_node_member();
  enm::an_enum_is_a_plain_value_member();
  enm::an_alias_of_a_folded_word_converts_in_any_case();
  bare::no_directive_no_columns();
  exact::every_alternative_is_kept();
  nodealt::both_families_are_reachable();

  // ...and the reducer that reads them.
  wiring::builds_doc();
  narrow::a_narrowed_site_records_and_filters();
  narrow::a_class_the_grammar_does_not_index_is_accepted_through_its_base();
  wiring::structural_errors();
  wiring::a_large_reduction_stops_between_values();
  wiring::a_hand_built_entry_is_answered_not_trusted();
  vocab::whole_vocabulary();
  vocab::minimal_document();
  vocab::other_variant_branch();
  vocab::conversion_failure_continues();
  vocab::assigning_again_keeps_one_reference_site();
  exact::each_payload_goes_to_its_own_slot();
  annot::annotated_terminal_goes_to_its_annotated_slot();
  annot2::the_validated_alternative_is_the_written_one();
  const cursiv::Parser& dual = parser_of<&tdual::generated::D2::createParser>();
  over::an_override_runs_the_converter_it_inherited(dual);
  over::an_override_naming_a_target_converts_to_it(dual);
  over::an_override_keeps_the_converter_it_replaced(dual);
  precreate::a_create_keeps_the_writes_before_it(dual);
  nodealt::both_node_alternatives_build();
  nodealt::the_variant_child_is_visited();
  region::adopts_and_wraps();
  nest::nest_chain();
  nest::a_walk_reads_what_a_node_contains();
  wrapper::wrapper_owns_what_follows_the_nest();
  wrapper::a_wrapper_makes_room_for_its_own_list();
  wrapper::adopts_the_wrapper_as_itself();
  move::move_keeps_the_views_valid();
  move::move_assignment_takes_the_new_tree();
  move::self_assignment_is_a_no_op();
  climb::infix_tree();
  climb::infix_left_nesting_and_trivia();
  climb::infix_single_primary();
  climbs::two_climbs_over_one_class_keep_their_own_members();
  hoist::a_hoisted_write_reaches_the_branch();
  held::the_collapse_repro_builds_a_correct_ast();
  spell::a_spelling_the_member_reads_still_converts();
  textlaw::the_law_leaves_the_safe_combinations_alone();
  textlaw::optional_strings_own_raw_and_converted_text();
  own::a_specialised_converter_reaches_its_own_target();
  own::a_member_of_that_type_is_converted_by_it();
  own::its_refusal_is_a_diagnostic_and_not_a_crash();
  own::an_enum_converter_is_the_only_reading();
  optnode::the_reflection_walks_the_optional_child();
  optnode::an_absent_one_yields_nothing();
  inl::the_inline_slot_converts();
  deferred::writes_go_to_the_branch_node();
}

}  // namespace ast_builder

namespace ast_node {

namespace {

struct N : cursiv::Extends<cursiv::AstNode> {  // the vocabulary is inherited:
                                               // bare names
  string_view name;
  vector<N*> children;
  optional<int32> level;
  variant<int64, string_view> tag;
  reference<N> target;
};
static_assert(std::is_base_of_v<cursiv::AstNode, N>);
// Checked on 64-bit targets only, where a pointer is eight bytes: the size
// catches a field added.
static_assert(sizeof(void*) != 8 || sizeof(cursiv::detail::RefHandle) == 16);
static_assert(!cursiv::hasError(cursiv::RefState::Resolved) &&
              cursiv::hasError(cursiv::RefState::ErrorNotFound));

// A diagnostic positions by range alone: its reader holds the tree.
static_assert(std::is_same_v<decltype(cursiv::ParseDiagnostic::begin),
                             cursiv::TextOffset>);
static_assert(cursiv::ParseDiagnostic{}.begin == 0 &&
              cursiv::ParseDiagnostic{}.end == 0);
static_assert(cursiv::ParseDiagnostic{}.element == cursiv::kNoElement);

const cursiv::Parser& engine() {
  return support::parser_of<&tcstn::generated::LexG::createParser>();
}

void cst_node_view_and_bind_round_trip() {
  const cursiv::ParseResult parsed = engine().parse("abc", cursiv::kNoCancel);
  CHECK(parsed.accepted);
  const cursiv::Cst& cst = parsed.cst();
  const cursiv::CstNodeView v{&cst, cst.entryRoot()};
  CHECK(static_cast<bool>(v));
  CHECK(v.text() == "abc");
  CHECK(v.begin() == 0 && v.end() == 3);
  CHECK(!cursiv::CstNodeView{});

  // bind round-trip: the name is a view the writer hands over, and the
  // position is the span of the record it was read from.
  cursiv::reference<N> r;
  cursiv::detail::RefAccess::bind(r, {v.begin(), v.end()}, "a.b");
  const auto span = cursiv::detail::RefAccess::of(r).span;
  CHECK(r.refText == "a.b" && span.begin == 0 && span.end == 3 &&
        r.resolve() == cursiv::RefState::Unresolved);
  const cursiv::reference<N> fresh;
  CHECK(cursiv::detail::RefAccess::of(fresh).span.end == 0);
}

// A single reference owns nothing: it is trivially destructible.
static_assert(std::is_trivially_destructible_v<cursiv::reference<N>>);
static_assert(std::is_default_constructible_v<cursiv::reference<N>>);
static_assert(std::is_default_constructible_v<cursiv::multi_reference<N>>);

template <class R>
concept RefProjections = std::is_invocable_v<decltype(&R::refText), const R&> &&
                         std::is_invocable_v<decltype(&R::resolve), const R&>;
static_assert(RefProjections<cursiv::reference<N>>);
static_assert(RefProjections<cursiv::multi_reference<N>>);

// multi_reference reads like a reference. The builder does not fill `items`
// -- resolution is the linker's -- so this checks what a consumer sees once
// the overload set is filled.
void multi_reference_reads() {
  cursiv::multi_reference<N> m;
  CHECK(m.empty() && m.size() == 0);
  CHECK(m.get(0) == nullptr);  // unresolved and out of range
  N a, b;
  const cursiv::detail::MultiRefItem targets[2] = {{&a, 0}, {&b, 0}};
  cursiv::detail::RefAccess::of(m).items() =
      cursiv::detail::MultiRefItems{targets[0], targets[1]};
  // A detached reference has no resolver or published result. Its manually
  // filled items become readable only once its state publishes that result.
  CHECK(m.size() == 0 && m.empty());
  CHECK(m.get(0) == nullptr);  // still unresolved -> nothing
  cursiv::detail::RefAccess::of(m).state = cursiv::RefState::Resolved;
  CHECK(m.size() == 2 && !m.empty());
  CHECK(m.get(0) == &a && m.get(1) == &b);
  CHECK(m.get(2) == nullptr);  // out of range -> null, never UB
  // One candidate class: `get(i)` needs no template argument, and the typed
  // form answers the same thing.
  CHECK(m.get<N>(0) == &a);
}

// The rank `get<T>()` compares is the one the linker writes: the first
// candidate T matches. A pack that names one class twice is the case where
// first and last differ, and the last is a rank no linker ever writes.
void the_branch_of_a_candidate_is_its_first_rank() {
  cursiv::reference<N, N> r;
  N a;
  cursiv::detail::RefAccess::of(r).node() = &a;
  cursiv::detail::RefAccess::of(r).which = 0;
  cursiv::detail::RefAccess::of(r).state = cursiv::RefState::Resolved;
  CHECK(r.get<N>() == &a);
}

void reference_defaults() {
  N n;
  CHECK(n.target.resolve() == cursiv::RefState::Unresolved);
  CHECK(n.target.get<N>() == nullptr);  // unresolved -> null, never UB
  CHECK(n.target.get() == nullptr);     // no template argument needed
  CHECK(n.parent == nullptr &&
        n.cstNodeId == cursiv::kNoNode);  // built by hand
  CHECK(n.target.refText.empty());
}

struct D : cursiv::Extends<cursiv::AstNode> {
  int payload = 0;
};

void arena_lifetimes() {
  cursiv::ParseResult result;
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  D* d = builder.createNode<D>(0);
  d->payload = 7;
  CHECK(d->parent == nullptr && d->type == &cursiv::kAstTypeTag<D>);

  struct alignas(64) Aligned : cursiv::Extends<cursiv::AstNode> {};
  struct Large : cursiv::Extends<cursiv::AstNode> {
    char text[32 * 1024];
  };
  const std::string_view parts[] = {"abc"};
  const auto text = builder.keepText(parts);
  auto* aligned = builder.createNode<Aligned>(1);
  CHECK(reinterpret_cast<std::uintptr_t>(aligned) % alignof(Aligned) == 0);
  auto* large = builder.createNode<Large>(2);
  large->text[sizeof(large->text) - 1] = 'z';
  (void)builder.createNode<D>(3);
  CHECK(large->text[sizeof(large->text) - 1] == 'z');
  CHECK(text == "abc" && d->payload == 7);
}

struct A2 : cursiv::Extends<cursiv::AstNode> {};
struct B2 : cursiv::Extends<cursiv::AstNode> {};
struct C2 : cursiv::Extends<A2> {};
struct D2 : cursiv::Extends<C2> {};

// The closure is transitive and names every base once: three levels down,
// `derivesFrom` still answers in one walk of one array.
void the_closure_is_transitive() {
  const cursiv::AstTypeTag& d = cursiv::kAstTypeTag<D2>;
  CHECK(d.derivesFrom(&cursiv::kAstTypeTag<C2>));
  CHECK(d.derivesFrom(&cursiv::kAstTypeTag<A2>));
  CHECK(d.derivesFrom(&cursiv::kAstTypeTag<cursiv::AstNode>));
  CHECK(!d.derivesFrom(&cursiv::kAstTypeTag<B2>));
  CHECK(d.baseCount == 3);
  for (std::uint32_t i = 0; i < d.baseCount; ++i)
    for (std::uint32_t j = i + 1; j < d.baseCount; ++j)
      CHECK(d.bases[i] != d.bases[j]);
}

// `ast_cast` accepts the class and its subtypes, refuses the rest, and never
// dereferences what it refuses.
void ast_cast_accepts_the_family_and_refuses_the_rest() {
  D2 d;
  d.type = &cursiv::kAstTypeTag<D2>;
  CHECK(cursiv::ast_cast<A2>(&d) == &d);
  CHECK(cursiv::ast_cast<C2>(&d) == &d);
  CHECK(cursiv::ast_cast<D2>(&d) == &d);
  CHECK(cursiv::ast_cast<const A2>(&d) == &d);
  CHECK(cursiv::ast_cast<B2>(&d) == nullptr);  // the other family

  A2 a;
  a.type = &cursiv::kAstTypeTag<A2>;
  CHECK(cursiv::ast_cast<D2>(&a) == nullptr);  // a base is not its subtype
  CHECK(cursiv::ast_cast<A2>(static_cast<cursiv::AstNode*>(nullptr)) ==
        nullptr);
  cursiv::AstNode untagged;
  CHECK(cursiv::ast_cast<A2>(&untagged) == nullptr);  // no tag, no family
}

// A reference with two candidate classes: `get<T>()` answers null on the
// branch the linker did not write, never a mis-cast pointer.
void a_two_candidate_reference_answers_by_branch() {
  cursiv::reference<A2, B2> r;
  A2 a;
  a.type = &cursiv::kAstTypeTag<A2>;
  cursiv::detail::RefAccess::of(r).node() = &a;
  cursiv::detail::RefAccess::of(r).which =
      0;  // the linker decided: the A2 branch
  cursiv::detail::RefAccess::of(r).state = cursiv::RefState::Resolved;
  CHECK(r.get<A2>() == &a);
  CHECK(r.get<B2>() == nullptr);
  B2 b;
  b.type = &cursiv::kAstTypeTag<B2>;
  cursiv::detail::RefAccess::of(r).node() = &b;
  cursiv::detail::RefAccess::of(r).which = 1;
  CHECK(r.get<B2>() == &b);
  CHECK(r.get<A2>() == nullptr);
}

// No node is copied, whatever class it is built on.
static_assert(!std::is_copy_constructible_v<D> &&
              !std::is_copy_assignable_v<D> &&
              !std::is_copy_constructible_v<C2> &&
              !std::is_copy_assignable_v<C2>);

}  // namespace

void run() {
  cst_node_view_and_bind_round_trip();
  multi_reference_reads();
  the_branch_of_a_candidate_is_its_first_rank();
  reference_defaults();
  arena_lifetimes();
  the_closure_is_transitive();
  ast_cast_accepts_the_family_and_refuses_the_rest();
  a_two_candidate_reference_answers_by_branch();
}

}  // namespace ast_node

namespace ast_reflection {

namespace {
using namespace cursiv;
using namespace tdual;
struct Manual : Extends<Derived> {};

std::vector<std::string> children(const AstReflection& reflection,
                                  const AstNode& node) {
  std::vector<std::string> result;
  reflection.visitProperties(
      node, [&](std::string_view name, std::uint32_t index, AstNode& child) {
        CHECK(child.type == &kAstTypeTag<Child>);
        result.push_back(std::string(name) + ':' + std::to_string(index));
      });
  return result;
}

void check(const Parser& parser, const AstReflection& served) {
  const auto& reflection = static_cast<const DefaultAstReflection&>(served);
  auto parsed = parser.parse(
      "child a child b tail child c item child d target a", cursiv::kNoCancel);
  CHECK(parsed.accepted && parsed.diagnostics.empty());
  auto* root = parsed.valueAs<Derived>();
  CHECK(root != nullptr);
  if (root == nullptr) return;
  const auto seen = children(reflection, *root);
  CHECK(
      (seen == std::vector<std::string>{"head:4294967295", "choice:4294967295",
                                        "tail:4294967295", "items:0"}));
  const auto target =
      reflection.referenceProperty(&kAstTypeTag<Base>, "target");
  CHECK(target != nullptr);
  CHECK(reflection.referenceProperty(&kAstTypeTag<Derived>, "target") ==
        target);
  CHECK(reflection.referenceProperty(&kAstTypeTag<Derived>, "head") == nullptr);
  CHECK(reflection.referenceProperty(&kAstTypeTag<Derived>, "missing") ==
        nullptr);
  // A value property on a derived class hides an inherited reference.
  const PropertyMetaData value{"target"};
  const PropertyMetaData* hidden[] = {target, &value};
  auto meta = reflection.metaData();
  std::vector rows(meta.propertyRows, meta.propertyRows + meta.typeCount);
  rows[reflection.typeIndexOf(&kAstTypeTag<Derived>)] = hidden;
  meta.propertyRows = rows.data();
  CHECK(DefaultAstReflection(meta).referenceProperty(&kAstTypeTag<Derived>,
                                                     "target") == nullptr);
  const auto links =
      reflection.referenceProperty(&kAstTypeTag<Derived>, "links");
  CHECK(links != nullptr);
  ReferenceInfo site;
  site.property = links;
  CHECK(site.filter().accepts(&kAstTypeTag<Child>));

  // Unknown derived tags retain their inherited children without duplicates.
  Manual manual;
  manual.type = &kAstTypeTag<Manual>;
  manual.head = root->head;
  manual.choice = root->choice;
  manual.tail = root->tail;
  manual.items = root->items;
  CHECK(reflection.typeIndexOf(manual.type) == kNoType);
  CHECK(children(reflection, manual) == seen);
  AstNode unrelated;
  CHECK(children(reflection, unrelated).empty());
}
}  // namespace

void run() {
  check(*tdual::generated::D2::createParser(),
        *tdual::generated::D2::createAstReflection());
}

}  // namespace ast_reflection

// Default converters and Parts, end to end through a real parse.
namespace convert {

namespace {

using namespace tconv;

const cursiv::Parser& engine() {
  return support::parser_of<&tconv::generated::G::createParser>();
}

void keyword_template_converters_compile_and_parse() {
  const auto result = engine().parse("keyword is", cursiv::kNoCancel);
  CHECK(result.accepted && !result.cst().recovered() &&
        result.diagnostics.empty());
  const auto* value = result.valueAs<tconv::comp::N>();
  CHECK(value && value->name == "is");
}

// A data rule with a separator -- `some(ref<IDT>, lit<".">)` matches one IDT,
// then repeats `lit<"."> + ref<IDT>` -- exactly the shape Parts is built for.
const cursiv::Parser& separated() {
  return support::parser_of<&tab::generated::All::createParser>();
}

void defaults() {
  auto i = cursiv::default_converter<std::int32_t>::convert("123");
  CHECK(i && *i.value == 123);
  auto o = cursiv::default_converter<std::int8_t>::convert("999");  // overflow
  CHECK(!o && !o.error.message.empty());
  auto f = cursiv::default_converter<double>::convert("2.5");
  CHECK(f && *f.value == 2.5);
  auto b = cursiv::default_converter<bool>::convert("true");
  CHECK(b && *b.value);
  auto b2 = cursiv::default_converter<bool>::convert("false");
  CHECK(b2 && !*b2.value);
  auto upper = cursiv::default_converter<bool>::convert("TRUE");
  CHECK(upper && *upper.value);
  auto mixed = cursiv::default_converter<bool>::convert("FaLsE");
  CHECK(mixed && !*mixed.value);
  // Only true and false are read.
  auto bx = cursiv::default_converter<bool>::convert("nope");
  CHECK(!bx && !bx.error.message.empty());
  auto sv = cursiv::default_converter<std::string_view>::convert("xyz");
  CHECK(sv && *sv.value == "xyz");
  auto bad = cursiv::default_converter<std::int32_t>::convert("abc");
  CHECK(!bad && !bad.error.message.empty());
}

void nested_text_joins_preserve_every_view() {
  cursiv::ParseResult result(cursiv::Cst{"name"});
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  std::string expected = "name";
  std::string_view text = "name";
  cursiv::ParseResultBuilder::Joined last;
  std::vector<std::pair<std::string_view, std::string>> retained;
  for (unsigned i = 0; i < 64; ++i) {
    const std::string_view prefix = i % 2 ? "a." : "";
    const std::string_view suffix = i % 2 ? "" : ".b";
    text = builder.keepText(std::array{prefix, text, suffix}, &last);
    expected = std::string(prefix) + expected + std::string(suffix);
    retained.emplace_back(text, expected);
  }
  const auto slice = text.substr(10, 5);
  const auto name =
      builder.keepText(std::array{slice, std::string_view{"!"}}, &last);
  CHECK(name == std::string(slice) + "!");
  for (const auto& [view, original] : retained) CHECK(view == original);
}

void text_helpers_keep_empty_values_present() {
  const cursiv::Document document(
      cursiv::TextDocument::create("file:///kept", "kept", 0, ""));
  const auto copied = document.keepText(std::string_view{});
  CHECK(copied.empty() && copied.data() != nullptr);

  std::string text = "value";
  const auto owned = document.keepText(text);
  text[0] = 'x';
  CHECK(owned == "value");

  // Parts whose sizes add up past what memory can hold are refused before a
  // byte of them is read.
  const std::string_view half(text.data(),
                              std::numeric_limits<std::size_t>::max() / 2 + 1);
  bool refused = false;
  try {
    (void)document.keepText(half, half);
  } catch (const std::bad_alloc&) {
    refused = true;
  }
  CHECK(refused);
}

void converters_answer_classes_of_their_own() {
  const int before = values::Tracked::live;
  {
    const auto parsed = engine().parse(
        "values %1 %22 %333 ; maybe %4 either %5 ^6 ~abcd $7 $8 $9 #payload "
        "@1 , @2 then @3 <123> sets @5 @5 @6 maps @7 @7 @8",
        cursiv::kNoCancel);
    CHECK(parsed && parsed.diagnostics.empty());
    const auto* doc = parsed.valueAs<values::Doc>();
    CHECK(doc != nullptr);
    if (doc != nullptr) {
      CHECK(doc->one.raw == "%1");
      CHECK(doc->many.size() == 2 && doc->many[1].raw == "%333" &&
            doc->many[1].parts[0] == 4);
      CHECK(doc->maybe.has_value() && doc->maybe->raw == "%4");
      CHECK(std::holds_alternative<values::Tracked>(doc->either) &&
            std::get<values::Tracked>(doc->either).raw == "%5");
      CHECK(doc->guarded.raw == "^6");
      CHECK(doc->id.bytes[1] == 'a');
      CHECK(doc->price.text() == "$7" && doc->prices.size() == 2 &&
            doc->prices[1].text() == "$9");
      CHECK(doc->payload != nullptr && doc->payload->bytes == "#payload");
      CHECK(doc->pieces.size() == 3 && doc->pieces[2] == "@2");
      CHECK(doc->forwarded.size() == 1 && doc->forwarded[0] == "@3");
      CHECK((doc->numbers == std::vector<int>{1, 2, 3}));
      CHECK(doc->tagged.size() == 2 && doc->tagged.contains("@6"));
      CHECK(doc->counted.size() == 2 && doc->counted.at("@7") == 2);
    }
    CHECK(values::Tracked::live > before);
  }
  CHECK(values::Tracked::live == before);
  {
    // A refusing converter: the member keeps its default, and a diagnostic says
    // so.
    const auto parsed = engine().parse(
        "values %1 ; either %2 ^0 ~a $1 #x @1 then @2 <0>", cursiv::kNoCancel);
    const auto* doc = parsed.valueAs<values::Doc>();
    CHECK(doc != nullptr && doc->guarded.raw.empty() && doc->numbers.empty());
    CHECK(parsed.diagnostics.size() == 2);
  }
  CHECK(values::Tracked::live == before);
}

void a_class_reached_by_two_paths_is_one_node() {
  const auto reflection = tconv::generated::G::createAstReflection();
  const auto parsed = engine().parse(
      "diamond first : int &hello second : text &world", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->fields.size() == 2);
  if (doc == nullptr || doc->fields.size() != 2) return;
  const cursiv::AstNode* const node = doc->fields[1];
  CHECK(node->parent == doc);
  const auto* const named = cursiv::ast_cast<diamond::Named>(node);
  const auto* const typed = cursiv::ast_cast<diamond::Typed>(node);
  const auto* const documented = cursiv::ast_cast<diamond::Documented>(node);
  CHECK(named != nullptr && named->name == "second");
  CHECK(typed != nullptr && typed->type == "text" && typed->name == "second");
  CHECK(documented != nullptr && documented->doc == "&WORLD" &&
        documented->name == "second");
  CHECK(cursiv::ast_cast<diamond::Doc>(node) == nullptr);
  std::size_t count = 1;
  cursiv::visitAllContents(*reflection, *parsed.value,
                           [&](cursiv::AstNode&) { ++count; });
  CHECK(count == 3);
}

// A reference targets the shared class, and a check filed over one path runs on
// the node both paths reach.
struct DiamondChecks {
  mutable int typed = 0;
  void onTyped(const diamond::Typed& node, cursiv::ValidationAcceptor&) const {
    if (!node.name.empty() && !node.type.empty()) ++typed;
  }
};

void a_class_reached_by_two_paths_links_and_validates() {
  support::World<cursiv::SharedCoreServices> world;
  auto& language = support::add_language<cursiv::CoreServices>(
      world.shared, {"conv", {".conv"}, {}},
      tconv::generated::G::createParser(),
      tconv::generated::G::createAstReflection());
  const DiamondChecks checks;
  language.validationRegistry->registerChecks<&DiamondChecks::onTyped>(checks);
  const cursiv::Document* const document = world.built(
      "file:///a.conv",
      "diamond first : int &hello second : text &world use second use missing");
  const auto* const doc = document->parseResult.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->fields.size() == 2 && doc->uses.size() == 2);
  if (doc == nullptr || doc->fields.size() != 2 || doc->uses.size() != 2)
    return;
  const diamond::Named* const target = doc->uses[0]->target.get();
  CHECK(target != nullptr && target->name == "second");
  CHECK(target == cursiv::ast_cast<diamond::Named>(doc->fields[1]));
  CHECK(doc->uses[1]->target.get() == nullptr);
  CHECK(checks.typed == 2);
}

// A node the parser did not build says nothing of where its bases sit, whether
// its tag was written by hand or never.
void a_node_typed_by_hand_is_cast_too() {
  diamond::Hand hand;
  cursiv::AstNode& node = hand;
  const diamond::Named* const named = &hand;
  node.type = &cursiv::kAstTypeTag<diamond::Hand>;
  CHECK(cursiv::ast_cast<diamond::Named>(&node) == named);
  node.type = nullptr;
  CHECK(cursiv::detail::ast_cast_unchecked<const diamond::Named>(&node) ==
        named);
}

// The view holds what is written and the `string` what it means.
void a_terminal_feeds_a_view_and_a_decoded_string() {
  const std::string source = R"(chain "a\\b" "a\\b")";
  const auto parsed = engine().parse(source, cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->raw == R"(a\\b)");
  CHECK(doc->raw.data() == source.data() + source.find('a', 6));
  CHECK(doc->decoded == "ab");
}

// A data rule passes a built string on to a class made from it, as a converter
// on the rule itself would.
void a_passed_on_string_builds_a_class() {
  const auto parsed = engine().parse(R"(chain "a" "b" @tag owned tagged @word)",
                                     cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->boxed.text == "tag" &&
        doc->owned.text == "owned");
  const auto* tagged =
      doc != nullptr ? std::get_if<chain::Boxed>(&doc->tagged) : nullptr;
  CHECK(tagged != nullptr && tagged->text == "word");
}

// A class with no empty state fills an optional and a list, and a converter
// answering a whole list of variants fills it at once.
void a_value_with_no_default_constructor_fills_a_list() {
  const auto parsed = engine().parse(R"(chain "a" "b" $one $two $three #word)",
                                     cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->first.has_value() && doc->first->text == "one");
  CHECK(doc->rest.size() == 2 && doc->rest[1].text == "three");
  CHECK(doc->mixed.size() == 2 &&
        std::get<std::string>(doc->mixed[1]) == "word");
}

// Written where it stands, and nothing past it.
void a_direct_member_with_no_empty_state_is_written_in_place() {
  const auto parsed =
      engine().parse(R"(chain "a" "b" !word)", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->only.text == "word");
  CHECK(doc->guard == 0);
}

// `as<T>` makes a `T` first: the member that takes it does not widen the range.
void a_named_type_converts_before_the_member_takes_it() {
  // An integer is a fair value for a floating member.
  const auto ratio =
      engine().parse(R"(chain "a" "b" ratio 3)", cursiv::kNoCancel);
  CHECK(ratio && ratio.diagnostics.empty());
  const auto* whole = ratio.valueAs<chain::Doc>();
  CHECK(whole != nullptr && whole->ratio == 3.0);
  const auto fits =
      engine().parse(R"(chain "a" "b" small 127)", cursiv::kNoCancel);
  CHECK(fits && fits.diagnostics.empty());
  const auto* doc = fits.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->wide == 127);
  const auto wide =
      engine().parse(R"(chain "a" "b" small 128)", cursiv::kNoCancel);
  CHECK(!wide.diagnostics.empty());
  const auto* refused = wide.valueAs<chain::Doc>();
  CHECK(refused != nullptr && refused->wide == -1);
}

// A list and an optional build the value in place: it needs no assignment.
void a_value_never_assigned_fills_a_list() {
  const auto parsed = engine().parse(
      R"(chain "a" "b" constant =first =second =third)", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->constText.has_value() && doc->constText->text == "first");
  CHECK(doc->constTexts.size() == 2 && doc->constTexts[1].text == "third");
  // An optional a converter answers whole builds its value in place too.
  const auto whole =
      engine().parse(R"(chain "a" "b" constant |whole)", cursiv::kNoCancel);
  const auto* answered = whole.valueAs<chain::Doc>();
  CHECK(whole && answered != nullptr && answered->constText.has_value() &&
        answered->constText->text == "whole");
}

// A rule that passes on a value with no empty state.
void a_passed_on_value_needs_no_empty_state() {
  const auto parsed =
      engine().parse(R"(chain "a" "b" pass $word)", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->passed.has_value() &&
        doc->passed->text == "word");
}

void a_variant_with_no_empty_state_takes_its_alternative() {
  const auto parsed =
      engine().parse(R"(chain "a" "b" pick !one !two 7)", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(std::get<chain::Ident>(doc->pick).text == "one");
  CHECK(doc->picks.size() == 2 &&
        std::get<chain::Ident>(doc->picks[0]).text == "two" &&
        std::get<std::int64_t>(doc->picks[1]) == 7);
}

// A converter may decide the alternative, or that there is no value at all.
void a_converter_answers_a_member_whole() {
  const auto parsed = engine().parse(
      R"(chain "a" "b" answer ?word ?one ?two maybe *some)", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(std::get<std::string>(doc->answer) == "word");
  CHECK(doc->answers.size() == 2 &&
        std::get<std::int64_t>(doc->answers[0]) == 1 &&
        std::get<std::string>(doc->answers[1]) == "two");
  CHECK(doc->maybe == "some");
  const auto none =
      engine().parse(R"(chain "a" "b" maybe *none)", cursiv::kNoCancel);
  CHECK(none && none.diagnostics.empty());
  const auto* empty = none.valueAs<chain::Doc>();
  CHECK(empty != nullptr && !empty->maybe.has_value());
}

void a_member_takes_what_it_can_be_assigned() {
  const auto parsed =
      engine().parse(R"(chain "a" "b" latch @word)", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->latch.text == "word");
  // A root of another class is not one of these.
  CHECK(parsed.valueAs<deep::Box>() == nullptr);
}

void a_final_class_still_converts() {
  const auto parsed =
      engine().parse(R"(chain "a" "b" trimmed ^word)", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->trimmed == "word");
}

// Walks from deep in a long chain cost the tree's size, not size times
// depth. Timed against a build in the same run.
void a_deep_tree_is_walked_once() {
  constexpr std::size_t kDepth = 48000;
  const auto word = [](std::size_t n) {
    std::string out = "n";
    for (; n != 0; n /= 26) out += static_cast<char>('a' + n % 26);
    return out;
  };
  std::string text;
  for (std::size_t i = 0; i < kDepth; ++i)
    text += "[item " + word(i) + " see " + word(i) + " ";
  text.append(kDepth, ']');
  support::World<cursiv::SharedCoreServices> world;
  const auto* const language = &support::add_language<cursiv::CoreServices>(
      world.shared, {"conv", {".conv"}, {}},
      tconv::generated::G::createParser(),
      tconv::generated::G::createAstReflection());
  const auto start = std::chrono::steady_clock::now();
  const cursiv::Document* const document =
      world.built("file:///deep.conv", std::move(text));
  const auto built = std::chrono::steady_clock::now() - start;
  CHECK(document->diagnostics.empty());
  const auto fastest = [](const auto& run) {
    auto best = std::chrono::steady_clock::duration::max();
    for (int round = 0; round < 5; ++round) {
      const auto begin = std::chrono::steady_clock::now();
      run();
      best = std::min(best, std::chrono::steady_clock::now() - begin);
    }
    return best;
  };
  std::size_t owners = 0;
  const auto symbols = fastest([&] {
    owners = cursiv::detail::collect_named_nodes(*document, *language,
                                                 cursiv::kNoCancel)
                 .owners.size();
  });
  CHECK(owners == kDepth);
  CHECK(symbols < built);
  std::size_t rows = 0;
  const auto described = fastest([&] {
    rows = language->referenceDescriptionProvider
               ->createDescriptions(*document, cursiv::kNoCancel)
               .size();
  });
  CHECK(rows == kDepth);
  CHECK(described < built);
}

// Diamonds on diamonds: a base reached by several paths is one base.
namespace diamonds {
template <int N>
struct Level;
template <int N, int Side>
struct Path : cursiv::VirtualExtends<Level<N>> {};
template <int N>
struct Level : cursiv::VirtualExtends<Path<N - 1, 0>, Path<N - 1, 1>> {};
template <>
struct Level<0> : cursiv::VirtualExtends<cursiv::AstNode> {};
static_assert(cursiv::detail::bases_of<Level<2>>::kCount == 2 * 3 + 1);
}  // namespace diamonds

void a_class_of_many_paths_states_each_base_once() {
  diamonds::Level<2> node;
  cursiv::AstNode* const base = cursiv::detail::set_type_tag(node);
  const auto direct = base->type->directBases();
  CHECK(base->type->bases[1] == &cursiv::kAstTypeTag<diamonds::Level<1>>);
  CHECK(direct.size() == 2);
  if (direct.size() == 2) {
    CHECK((direct.front() == &cursiv::kAstTypeTag<diamonds::Path<1, 0>>));
    CHECK((direct.back() == &cursiv::kAstTypeTag<diamonds::Path<1, 1>>));
  }
  const auto* const path = cursiv::ast_cast<diamonds::Path<1, 1>>(base);
  CHECK(path == static_cast<const diamonds::Path<1, 1>*>(&node));
  const auto* const low = cursiv::ast_cast<diamonds::Level<0>>(base);
  CHECK(low == static_cast<const diamonds::Level<0>*>(&node));
}

// The node a reference resolves to, whichever candidate that is.
void a_reference_names_its_target_without_a_type() {
  support::World<cursiv::SharedCoreServices> world;
  (void)support::add_language<cursiv::CoreServices>(
      world.shared, {"conv", {".conv"}, {}},
      tconv::generated::G::createParser(),
      tconv::generated::G::createAstReflection());
  const cursiv::Document* const document = world.built(
      "file:///target.conv", "diamond first : int &hello use first use none");
  const auto* const doc = document->parseResult.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->uses.size() == 2);
  if (doc == nullptr || doc->uses.size() != 2) return;
  CHECK(doc->uses[0]->target.target() == doc->fields[0]);
  CHECK(doc->uses[1]->target.target() == nullptr);
}

// A class whose `name` is a `string` declares a name as one with a view does.
static_assert(cursiv::NamedAstNode<diamond::Named>);

// A node's destructor may read what its `string_view` members name: the
// document holds that text, and lets its nodes go first.
void a_document_keeps_its_text_past_its_nodes() {
  const std::size_t before = chain::Doc::read;
  {
    support::World<cursiv::SharedCoreServices> world;
    (void)support::add_language<cursiv::CoreServices>(
        world.shared, {"conv", {".conv"}, {}},
        tconv::generated::G::createParser(),
        tconv::generated::G::createAstReflection());
    (void)world.built("file:///chain.conv",
                      R"(chain "abcdefghijklmnopqrstuvwxyz" "b")");
  }
  CHECK(chain::Doc::read != before);
}

// `vector<boolean>` is `std::vector<bool>`, whose elements are not `bool&`.
void a_list_of_booleans_holds_its_values() {
  const auto parsed = engine().parse("diamond bits + - +", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* doc = parsed.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->bits == std::vector<bool>({true, false, true}));
}

void empty_materialized_members_keep_their_value() {
  for (const std::string_view text :
       {"materialized \"\" ``", "materialized \"ab\" `cd`"}) {
    const auto parsed = engine().parse(text, cursiv::kNoCancel);
    CHECK(parsed && parsed.diagnostics.empty());
    const auto* doc = parsed.valueAs<materialized::Doc>();
    CHECK(doc != nullptr);
    if (doc == nullptr) continue;
    CHECK(doc->copied == (text == "materialized \"\" ``" ? "" : "ab"));
    CHECK(doc->written == (text == "materialized \"\" ``" ? "" : "cd"));
  }
}

// Parts that are all present but convert to empty text still write the
// member: only a member no conversion reached holds the null view.
void empty_joined_parts_keep_their_value() {
  const auto parsed = engine().parse("blank \"\" \"\"", cursiv::kNoCancel);
  CHECK(parsed && parsed.diagnostics.empty());
  const auto* value = parsed.valueAs<comp::N>();
  CHECK(value != nullptr);
  if (value == nullptr) return;
  CHECK(value->name.empty() && value->name.data() != nullptr);
  const std::string_view text = "blank \"\" name";
  const auto single = engine().parse(text, cursiv::kNoCancel);
  const auto* named = single.valueAs<comp::N>();
  CHECK(single && named && named->name == "name" &&
        named->name.data() == text.data() + 9);
  const auto joined = engine().parse("blank \"ab\" \"cd\"", cursiv::kNoCancel);
  const auto* both = joined.valueAs<comp::N>();
  CHECK(joined && both && both->name == "abcd");
}

void floating_conversion_ignores_host_rounding() {
  struct Restore {
    int mode = std::fegetround();
    ~Restore() { std::fesetround(mode); }
  } restore;
  for (const int mode : {
           FE_TONEAREST,
#ifdef FE_DOWNWARD
           FE_DOWNWARD,
#endif
#ifdef FE_UPWARD
           FE_UPWARD,
#endif
#ifdef FE_TOWARDZERO
           FE_TOWARDZERO,
#endif
       }) {
    CHECK(std::fesetround(mode) == 0);
    for (const auto& [text, expected] :
         {std::pair{"0.1", 0.1}, std::pair{"-0.1", -0.1},
          std::pair{"00000000000000000000.1", 0.1}, std::pair{"42", 42.0}}) {
      const auto converted = cursiv::default_converter<double>::convert(text);
      CHECK(converted && *converted.value == expected);
    }
  }
}

// std::from_chars refuses a leading '+' for every arithmetic type; the
// default converter strips at most one so an optional-sign grammar's "+5"
// converts like "5" instead of failing, without accepting "++5".
void leading_plus() {
  auto plus = cursiv::default_converter<std::int32_t>::convert("+5");
  CHECK(plus && *plus.value == 5);
  auto plusplus = cursiv::default_converter<std::int32_t>::convert("++5");
  CHECK(!plusplus && !plusplus.error.message.empty());
  CHECK(!cursiv::default_converter<std::int32_t>::convert("+-5"));
  CHECK(!cursiv::default_converter<float>::convert("+-2.5"));
  CHECK(!cursiv::default_converter<double>::convert("+-2.5"));
  auto minus = cursiv::default_converter<std::int32_t>::convert("-5");
  CHECK(minus && *minus.value == -5);  // untouched
  auto plusf = cursiv::default_converter<double>::convert("+2.5");
  CHECK(plusf && *plusf.value == 2.5);
}

// Only the AstNode vocabulary's numbers get a default converter: not the
// wide character types, nor plain `char`, which would read "7" as 7.
void char_like_excluded() {
  static_assert(!cursiv::detail::has_default_convert<char>);
  static_assert(!cursiv::detail::has_default_convert<wchar_t>);
  static_assert(!cursiv::detail::has_default_convert<char8_t>);
  static_assert(!cursiv::detail::has_default_convert<char16_t>);
  static_assert(!cursiv::detail::has_default_convert<char32_t>);
  // int8/uint8 (signed/unsigned char) are numbers in the vocabulary and
  // keep their default converter -- this is not "every integer type minus
  // the character ones", it is exactly the AstNode vocabulary's set.
  static_assert(cursiv::detail::has_default_convert<std::int8_t>);
  static_assert(cursiv::detail::has_default_convert<std::uint8_t>);
  static_assert(cursiv::detail::from_chars_number<std::int8_t>);
  static_assert(!cursiv::detail::from_chars_number<char>);
  // ...and text is a `string_view` of the document, or a `string` with a copy.
  static_assert(cursiv::detail::has_default_convert<std::string_view>);
  static_assert(cursiv::detail::has_default_convert<std::string>);
}

// An enum's default conversion is its enumerator names, read through
// reflection -- no converter needed to write one from plain text.
using Vis = tab::enm::Vis;

void enum_defaults() {
  auto p = cursiv::default_converter<Vis>::convert("priv");
  CHECK(p && *p.value == Vis::priv);
  auto q = cursiv::default_converter<Vis>::convert("pub");
  CHECK(q && *q.value == Vis::pub);
  auto bad = cursiv::default_converter<Vis>::convert("nope");
  CHECK(!bad && bad.error.message.find("enumerator") != std::string::npos);
  static_assert(cursiv::detail::has_default_convert<Vis>);
  // An enumeration with no fixed underlying type holds few values: only they
  // are probed.
  enum Plain { alpha, beta };
  auto b = cursiv::default_converter<Plain>::convert("beta");
  CHECK(b && *b.value == beta);
}

// The probe is a window of values, not the run [0, 64): a sentinel below zero
// and a flag set's single bits above it are enumerators like any other.
enum class Sign { negative = -3, zero = 0, positive = 3 };
enum class Perm : unsigned { none = 0, read = 1, write = 64, exec = 256 };

void enumerators_outside_the_first_run() {
  auto n = cursiv::default_converter<Sign>::convert("negative");
  CHECK(n && *n.value == Sign::negative);
  auto z = cursiv::default_converter<Sign>::convert("zero");
  CHECK(z && *z.value == Sign::zero);
  auto w = cursiv::default_converter<Perm>::convert("write");
  CHECK(w && *w.value == Perm::write);
  auto x = cursiv::default_converter<Perm>::convert("exec");
  CHECK(x && *x.value == Perm::exec);
  // The window is bounded, and what falls outside has no spellable name.
  static_assert(cursiv::detail::kEnumProbeMin < 0 &&
                cursiv::detail::kEnumProbeMax > 256);
}

// An enumerator is read by its name, letters past ASCII included.
enum class Season { Été = 0, hiver = 1 };

void an_enumerator_name_past_ascii_converts() {
  auto e = cursiv::default_converter<Season>::convert("Été");
  CHECK(e && *e.value == Season::Été);
  auto h = cursiv::default_converter<Season>::convert("hiver");
  CHECK(h && *h.value == Season::hiver);
}

void a_repair_invents_no_value() {
  // `state` stands where a name was expected: the whole word is noise.
  for (const auto text :
       {"init state Off end", "init state\tOff end", "init state\nOff end"}) {
    const cursiv::ParseResult r = engine().parse(text, cursiv::kNoCancel);
    CHECK(r.cst().recovered());
    const auto* n = r.valueAs<inv::N>();
    CHECK(n != nullptr);
    // Neither resuming inside `state` nor joining it to `Off` may evade the
    // leading !kw<"state">, which already refused the original spelling.
    if (n != nullptr) CHECK(n->name == "Off");
  }

  // The sound document reads the same value, with no repair at all.
  const cursiv::ParseResult c =
      engine().parse("init Off end", cursiv::kNoCancel);
  CHECK(c.accepted);
  CHECK(!c.cst().recovered());
  const auto* m = c.valueAs<inv::N>();
  CHECK(m != nullptr && m->name == "Off");
}

void a_leaf_converter_composes() {
  const cursiv::ParseResult r = engine().parse("a . 'b'", cursiv::kNoCancel);
  CHECK(r.accepted);
  const auto* n = r.valueAs<comp::N>();
  CHECK(n != nullptr);
  // "a.b", not "a.'b'": the quotes are not part of what the parts denote.
  if (n != nullptr) CHECK(n->name == "a.b");
}

void repaired_text_reaches_only_the_values_that_can_read_it() {
  for (const auto text : {"quoted 'abc", "a.'abc", "keyword ix"}) {
    comp::unquoteCalls = 0;
    const auto r = engine().parse(text, cursiv::kNoCancel);
    const auto* node = r.valueAs<comp::N>();
    CHECK(r.accepted && r.cst().recovered());
    CHECK(node && node->name.empty());
    CHECK(comp::unquoteCalls == 0);
  }
  const auto raw = engine().parse("raw ~abc", cursiv::kNoCancel);
  const auto* view = raw.valueAs<comp::N>();
  CHECK(raw.cst().recovered() && view && view->name == "~abc");
  const auto joined = engine().parse("joined a . ~abc", cursiv::kNoCancel);
  const auto* owned = joined.valueAs<materialized::Doc>();
  CHECK(joined.cst().recovered() && owned && owned->copied == "a.~abc");
  materialized::partCalls = 0;
  const auto count = engine().parse("count a . ~abc", cursiv::kNoCancel);
  const auto* counted = count.valueAs<chain::Doc>();
  CHECK(count.cst().recovered() && counted && counted->wide == -1);
  CHECK(materialized::partCalls == 0);
  const auto sound = engine().parse("count a . ~abc~", cursiv::kNoCancel);
  counted = sound.valueAs<chain::Doc>();
  CHECK(sound.diagnostics.empty() && counted && counted->wide > 0);
  CHECK(materialized::partCalls == 1);
  comp::unquoteCalls = 0;
  const auto valid = engine().parse("quoted 'abc'", cursiv::kNoCancel);
  const auto* converted = valid.valueAs<comp::N>();
  CHECK(valid.diagnostics.empty() && converted && converted->name == "abc");
  CHECK(comp::unquoteCalls == 1);
}

void a_repaired_token_with_a_matching_spelling_converts() {
  namespace g = tconv::generated::G;
  using namespace cursiv::engine;
  const auto terminal = [](std::string_view name) {
    for (std::uint16_t t = 0; t < g::kTables.terminalCount; ++t)
      if (engine().getGrammar().terminalName(t) == name) return t;
    return kNoToken;
  };
  cursiv::Cst cst;
  CHECK(parse(g::kTables, "a.'abc'", cst, cursiv::kNoCancel));
  cursiv::CstBuilder tree(cst);
  auto& run = tree.stream();
  for (cursiv::NodeId i = 0; i < cst.size(); ++i) {
    auto& leaf = run.at(i);
    if (leaf.subtreeSize != 1 || cst.text(leaf) != "'abc'") continue;
    cursiv::Cst scratch;
    auto& tape = cursiv::CstBuilder(scratch).stream();
    Machine m(g::kTables, cst.text(), tape, cursiv::kNoCancel);
    const auto t = terminal("QUOTED");
    CHECK(t != kNoToken);
    if (t == kNoToken) return;
    Repairer(m, true).shift(0, leaf.element(),
                            token(leaf.begin, m.src + leaf.end, t));
    leaf = tape.at(0);
    CHECK(leaf.isRecovered());
    tree.noteRepair(cursiv::DiagnosticKind::Replaced, t, leaf.begin, leaf.end);
    break;
  }
  comp::unquoteCalls = 0;
  const auto result =
      AstBuilder::build(g::kAst, std::move(cst), cursiv::kNoCancel);
  const auto* node = result.valueAs<comp::N>();
  CHECK(result.cst().recovered() && node && node->name == "a.abc");
  CHECK(comp::unquoteCalls == 1);

  const auto layer = terminal("LAYER");
  CHECK(layer != kNoToken);
  if (layer == kNoToken) return;
  cursiv::CstRun tape;
  Machine m(g::kTables, "[[]]..", tape, cursiv::kNoCancel);
  for (unsigned end = 1; end <= 6; ++end)
    CHECK(m.spells(token(0, m.src + end, layer)) == (end >= 4));

  for (std::uint16_t t = 0; t < g::kTables.terminalCount; ++t) {
    const auto words = engine().getGrammar().terminalSpellings(t);
    if (std::ranges::find(words, "is") == words.end()) continue;
    for (const std::string_view text : {"is", "is ", "isx"}) {
      Machine word(g::kTables, text, tape, cursiv::kNoCancel);
      CHECK(word.spells(token(0, word.src + 2, t)) == (text != "isx"));
    }
    return;
  }
  CHECK(false);
}

// A call that read nothing still gives its parent the text it converts to,
// in a grammar where no converter takes parts.
void an_empty_call_gives_its_text() {
  const cursiv::ParseResult none =
      engine().parse("emptycall abc", cursiv::kNoCancel);
  CHECK(none.accepted && none.diagnostics.empty());
  const auto* n0 = none.valueAs<comp::N>();
  CHECK(n0 != nullptr);
  if (n0 != nullptr) CHECK(n0->name == "noneabc");
  const cursiv::ParseResult some =
      engine().parse("emptycall ! abc", cursiv::kNoCancel);
  CHECK(some.accepted && some.diagnostics.empty());
  const auto* n1 = some.valueAs<comp::N>();
  CHECK(n1 != nullptr);
  if (n1 != nullptr) CHECK(n1->name == "!abc");
}

// A converter that reads nothing is run alone: the calls below its record, here
// one that refuses its text, are not its input.
void a_converter_without_input_runs_no_call() {
  for (const char* const text : {"fixed !ab.c/d", "fixed !az.c/d"}) {
    const cursiv::ParseResult r = engine().parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty());
    const auto* n = r.valueAs<comp::N>();
    CHECK(n != nullptr);
    if (n != nullptr) CHECK(n->name == "fixed/d");
  }
}

void parts_on_data_rule() {
  // The value is what the parts denote, and the engine joins them: spaced
  // apart, the trivia between them is not part of the name.
  const cursiv::ParseResult r =
      separated().parse("$nest pub a . b", cursiv::kNoCancel);
  CHECK(r.accepted);
  const auto* n1 = r.valueAs<tab::nested::N>();
  CHECK(n1 != nullptr && n1->name == "a.b");

  // No spaces: the same value, and the view is a slice of the source rather
  // than a freshly built buffer -- nothing was said differently, so nothing
  // is copied.
  const cursiv::ParseResult r2 =
      separated().parse("$nest pub a.b", cursiv::kNoCancel);
  CHECK(r2.accepted);
  const std::string_view src = r2.cst().text();
  const auto* n2 = r2.valueAs<tab::nested::N>();
  CHECK(n2 != nullptr && n2->name == "a.b");
  CHECK(n2->name.data() >= src.data() &&
        n2->name.data() + n2->name.size() <= src.data() + src.size());
}

void data_value_at(const char* lvl) {
  const std::string src =
      "a.b ; c /*x*/ . d ; e . f / g . h ; i /*y*/ . j ! 'quoted'";
  const cursiv::ParseResult r = engine().parse(src, cursiv::kNoCancel);
  CHECK(r.accepted);
  const auto* d = static_cast<const dv::Doc*>(r.value);
  CHECK(d != nullptr);
  if (d == nullptr) {
    std::printf("  (at %s)\n", lvl);
    return;
  }
  const bool ok = d->a == "a.b" && d->b == "c.d" && d->c == "e.f/g.h" &&
                  d->r.refText == "i.j";
  CHECK(ok);
  CHECK(d->quote == "quoted");
  if (!ok)
    std::printf("  at %s: a='%.*s' b='%.*s' c='%.*s' r='%.*s'\n", lvl,
                static_cast<int>(d->a.size()), d->a.data(),
                static_cast<int>(d->b.size()), d->b.data(),
                static_cast<int>(d->c.size()), d->c.data(),
                static_cast<int>(d->r.refText.size()), d->r.refText.data());
  // Atoms that do not touch are joined into the shared pool, alive as long
  // as the `ParseResult`; atoms that touch stay a slice of the caller's buffer.
  const std::string_view doc = r.cst().text();
  const auto in_doc = [&](std::string_view v) {
    return v.data() >= doc.data() &&
           v.data() + v.size() <= doc.data() + doc.size();
  };
  CHECK(in_doc(d->a));                    // "a.b": the atoms touch
  CHECK(!in_doc(d->b) && !in_doc(d->c));  // joined into the pool
  CHECK(!in_doc(d->r.refText));
}

void data_value_is_the_language() { data_value_at("tables"); }

// A data rule's parts are the leaves of its span, so the join is the same
// at O0 and O2, which render different records.
void parts_are_atoms_at(const char* lvl) {
  const cursiv::ParseResult r =
      engine().parse("a.b ; c.d ; e . f / g . h ; i.j", cursiv::kNoCancel);
  CHECK(r.accepted);
  const cursiv::Cst& cst = r.cst();
  // `Path`'s span, found by extent: the third field, "e . f / g . h".
  cursiv::NodeId path = cursiv::kNoNode;
  for (cursiv::NodeId i = 0; i < cst.size(); ++i)
    if (cst[i].begin == 12 && cst[i].end == 25 &&
        (path == cursiv::kNoNode || cst[i].subtreeSize < cst[path].subtreeSize))
      path = i;
  CHECK(path != cursiv::kNoNode);
  if (path == cursiv::kNoNode) {
    std::printf("  (at %s)\n", lvl);
    return;
  }
  // e . f / g . h -> the seven atoms, never the three direct children
  // (QN, "/", QN) whose own trivia would have survived the join. The value
  // the builder writes is the proof: it is what the leaves denote, joined.
  const auto* doc = r.valueAs<dv::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) {
    std::printf("  (at %s)\n", lvl);
    return;
  }
  if (doc->c != "e.f/g.h") {
    ++failures;
    std::printf("FAIL the joined path lost its atoms (at %s)\n  got [%s]\n",
                lvl, std::string(doc->c).c_str());
  }
}

void parts_are_atoms() { parts_are_atoms_at("tables"); }

// `fast_decimal` either declines or gives the same 64 bits as
// `std::from_chars`. A divergence and an over-acceptance are told apart.
std::uint64_t bits_of(double d) {
  std::uint64_t u = 0;
  std::memcpy(&u, &d, sizeof u);
  return u;
}

int diverged = 0;
int over_accepted = 0;
int took_fast = 0;
int cases = 0;

void differential(std::string_view t) {
  ++cases;
  double fast = 0.0;
  if (!cursiv::detail::fast_decimal(t, fast)) return;
  ++took_fast;
  double slow = 0.0;
  const auto [p, ec] = std::from_chars(t.data(), t.data() + t.size(), slow);
  if (ec != std::errc{} || p != t.data() + t.size()) {
    ++over_accepted;
    std::printf("FAIL over-accepted '%.*s'\n", static_cast<int>(t.size()),
                t.data());
    ++cursiv::test::failures;
    return;
  }
  if (bits_of(fast) != bits_of(slow)) {
    ++diverged;
    std::printf("FAIL diverged '%.*s': fast=%.17g slow=%.17g\n",
                static_cast<int>(t.size()), t.data(), fast, slow);
    ++cursiv::test::failures;
  }
}

void clinger_is_from_chars() {
  // The adversaries first, one by one: the signs and the bare forms, the two
  // sides of every window bound (10^22 in, 10^23 out; 2^53 in, 2^53+1 out),
  // the extremes of the format, and the spellings that must fall through.
  for (const char* s : {"0",
                        "-0",
                        "0.0",
                        "-0.0",
                        ".5",
                        "-.5",
                        "5.",
                        "5",
                        "42",
                        "-42",
                        "+1",
                        "1e22",
                        "1E22",
                        "1e23",
                        "1e-22",
                        "1e-23",
                        "1e+22",
                        "9007199254740992",
                        "9007199254740993",
                        "1.7976931348623157e308",
                        "5e-324",
                        "1e999",
                        "-1e999",
                        "2.2250738585072014e-308",
                        "0.1",
                        "3.141592653589793",
                        "1234567890123456789",
                        "12345678901234567890",
                        "1e",
                        "e5",
                        ".",
                        "-",
                        "",
                        "inf",
                        "nan",
                        "0x1p3",
                        "1 ",
                        " 1",
                        "1.2.3",
                        "1e1e1"})
    differential(s);

  // Then the sweep: splitmix64, so the corpus is byte-identical on every run
  // and machine.
  std::uint64_t rng = 0xC1149E12ULL;
  const auto next = [&rng] {
    std::uint64_t z = (rng += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  };
  char buf[64];
  for (int i = 0; i < 300000; ++i) {
    const std::uint64_t r = next();
    const int shape = static_cast<int>(r % 5);
    int n = 0;
    switch (shape) {
      case 0:  // an integer, up to 20 digits: straddles the 19-digit bound
        n = std::snprintf(buf, sizeof buf, "%llu",
                          static_cast<unsigned long long>(
                              next() >> static_cast<int>(next() % 64)));
        break;
      case 1:  // a fixed-point value, 0 to 17 fraction digits
        n = std::snprintf(
            buf, sizeof buf, "%.*f", static_cast<int>(next() % 18),
            static_cast<double>(static_cast<std::int64_t>(next())) /
                static_cast<double>(1 + (next() % 1000000)));
        break;
      case 2:  // scientific, the exponent straddling the [-22, 22] window
        n = std::snprintf(buf, sizeof buf, "%llue%+d", (next() % 1000000000ULL),
                          static_cast<int>(next() % 81) - 40);
        break;
      case 3:  // a 20-digit significand: the accumulator must refuse it
        n = std::snprintf(buf, sizeof buf, "%020llu",
                          static_cast<unsigned long long>(next()));
        break;
      default:  // %e, the round-trip spelling
        n = std::snprintf(
            buf, sizeof buf, "%.17e",
            static_cast<double>(static_cast<std::int64_t>(next())) * 1e-9);
        break;
    }
    if (n > 0) differential(std::string_view(buf, static_cast<std::size_t>(n)));
  }
  std::printf(
      "  clinger: %d spellings, %d took the fast path (%.1f%%), "
      "%d divergences, %d over-acceptances\n",
      cases, took_fast,
      100.0 * static_cast<double>(took_fast) / static_cast<double>(cases),
      diverged, over_accepted);
  CHECK(diverged == 0);
  CHECK(over_accepted == 0);
  CHECK(took_fast > cases / 4);  // the path must actually be taken

  // And the same through the public converter the grammars use.
  auto a = cursiv::default_converter<double>::convert("42");
  CHECK(a && *a.value == 42.0);
  auto b = cursiv::default_converter<double>::convert("1e999");
  CHECK(!b && !b.error.message.empty());
  auto c = cursiv::default_converter<double>::convert("0.1");
  CHECK(c && bits_of(*c.value) == bits_of(0.1));
  auto e = cursiv::default_converter<double>::convert("1.2.3");
  CHECK(!e && !e.error.message.empty());
  // float keeps the library call -- decimal -> double -> float would round
  // twice, so the fast path is not offered for it.
  auto f = cursiv::default_converter<float>::convert("0.1");
  CHECK(f && *f.value == 0.1f);
}
}  // namespace

void run() {
  defaults();
  keyword_template_converters_compile_and_parse();
  text_helpers_keep_empty_values_present();
  nested_text_joins_preserve_every_view();
  converters_answer_classes_of_their_own();
  a_class_reached_by_two_paths_is_one_node();
  a_class_reached_by_two_paths_links_and_validates();
  a_node_typed_by_hand_is_cast_too();
  a_list_of_booleans_holds_its_values();
  a_terminal_feeds_a_view_and_a_decoded_string();
  a_passed_on_string_builds_a_class();
  a_value_with_no_default_constructor_fills_a_list();
  a_direct_member_with_no_empty_state_is_written_in_place();
  a_named_type_converts_before_the_member_takes_it();
  a_value_never_assigned_fills_a_list();
  a_passed_on_value_needs_no_empty_state();
  a_variant_with_no_empty_state_takes_its_alternative();
  a_converter_answers_a_member_whole();
  a_member_takes_what_it_can_be_assigned();
  a_final_class_still_converts();
  a_deep_tree_is_walked_once();
  a_class_of_many_paths_states_each_base_once();
  a_reference_names_its_target_without_a_type();
  a_document_keeps_its_text_past_its_nodes();
  empty_materialized_members_keep_their_value();
  empty_joined_parts_keep_their_value();
  floating_conversion_ignores_host_rounding();
  leading_plus();
  char_like_excluded();
  enum_defaults();
  enumerators_outside_the_first_run();
  an_enumerator_name_past_ascii_converts();
  parts_on_data_rule();
  a_leaf_converter_composes();
  repaired_text_reaches_only_the_values_that_can_read_it();
  a_repaired_token_with_a_matching_spelling_converts();
  an_empty_call_gives_its_text();
  a_converter_without_input_runs_no_call();
  a_repair_invents_no_value();
  parts_are_atoms();
  data_value_is_the_language();
  clinger_is_from_chars();
}

}  // namespace convert

// The CST runtime alone, no grammar involved: postorder commit, subtree
// sizes and spans, growth, the parent inserted in front of trailing trivia,
// reverse navigation, what a move and a reset leave behind.
namespace cst {

namespace {

// `ab cd` as: Pair( Word[0,2), Space[2,3) hidden, Word[3,5) ). The element
// ids are 0, 1 and 2 and stay numbers here: what they name is the grammar's
// answer, and this test is about the tape.
void build_pair(cursiv::Cst& cst) {
  cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
  run.leaf(0, 2, 0);
  run.hidden(2, 3, 1);
  run.leaf(3, 5, 0);
  run.close(0, 5, 4, 2);
}

void basics() {
  cursiv::Cst cst{"ab cd"};
  build_pair(cst);

  CHECK(cst.size() == 4);
  CHECK(cst[3].subtreeSize == 4);  // the parent covers everything
  CHECK(cst[3].begin == 0 && cst[3].end == 5);
  CHECK(cst.childless(0) && cst.childless(2));
  CHECK(!cst.childless(3));
  CHECK(cst.text(0) == "ab");
  CHECK(cst.text(2) == "cd");
  CHECK(cst.text(3) == "ab cd");
  CHECK(cst[0].element() == 0 && cst[3].element() == 2);
  CHECK(cst.subtreeBegin(3) == 0);
  CHECK(cst.contains(3, 1));

  // The predicate bits: leaves are leaves, the trivia leaf is hidden, nothing
  // is recovered, the parent is neither.
  CHECK(cst.childless(0) && cst.childless(1) && cst.childless(2));
  CHECK(!cst.childless(3));
  CHECK(cst[1].isHidden() && !cst[0].isHidden() && !cst[3].isHidden());

  // Reverse children: last child first, hidden leaf included.
  std::vector<cursiv::NodeId> children;
  for (cursiv::NodeId id : cst.reverseChildren(3)) children.push_back(id);
  CHECK(children.size() == 3);
  CHECK(children[0] == 2 && children[1] == 1 && children[2] == 0);
}

// The run doubles as it grows, and every record written survives the moves.
void growth_keeps_the_records() {
  std::string big(20000, 'x');
  cursiv::Cst cst{std::string_view(big)};
  cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
  for (int i = 0; i < 10000; ++i)
    run.leaf(static_cast<cursiv::TextOffset>(i),
             static_cast<cursiv::TextOffset>(i + 1), 0);
  CHECK(cst.size() == 10000);
  CHECK(cst[0].begin == 0);
  CHECK(cst[9999].begin == 9999);
}

void a_large_document_is_reserved_for() {
  cursiv::Cst cst;
  cursiv::CstBuilder b(cst);
  b.reserveRecords(0, std::size_t{72} << 20);
  b.stream().leaf(0, 1, 0);
  CHECK(cst.size() == 1);
}

void reservation_follows_record_density() {
  class CountingMemory final : public std::pmr::memory_resource {
   public:
    std::size_t allocated = 0;

   private:
    void* do_allocate(std::size_t bytes, std::size_t align) override {
      allocated += bytes;
      return _storage.allocate(bytes, align);
    }
    void do_deallocate(void*, std::size_t, std::size_t) override {}
    bool do_is_equal(
        const std::pmr::memory_resource& other) const noexcept override {
      return this == &other;
    }
    std::pmr::monotonic_buffer_resource _storage;
  } memory;
  cursiv::CstRun run;
  run.bind(&memory);
  run.reserveRecords(
      0, sizeof(void*) < 8 ? std::size_t{64} << 20 : std::size_t{256} << 10);
  if constexpr (sizeof(void*) < 8)
    CHECK(memory.allocated <= (std::size_t{1} << 20));
  CHECK(run.records() == 0);

  run.bind(&memory);
  run.reserveRecords(
      0, sizeof(void*) < 8 ? std::size_t{4} << 20 : std::size_t{256} << 10);
  const std::size_t initial = memory.allocated;
  cursiv::CstRun moved(std::move(run));
  run = std::move(moved);
  constexpr cursiv::NodeCount count = 1024 * 1024;
  for (cursiv::NodeCount i = 0; i < count; ++i) run.leaf(i, i + 1, 0);
  CHECK(run.records() == count);
  CHECK(run.at(0).begin == 0);
  CHECK(run.at(count / 2).end == count / 2 + 1);
  CHECK(run.at(count - 1).end == count);
  if constexpr (sizeof(void*) < 8)
    CHECK(memory.allocated - initial <= (std::size_t{17} << 20));
  else
    CHECK(memory.allocated < std::size_t{count} * sizeof(cursiv::CstNode) * 4);
  const std::size_t allocated = memory.allocated;
  run.clear();
  run.leaf(0, 1, 0);
  CHECK(memory.allocated == allocated);
  run.bind(&memory);
  run.leaf(0, 1, 0);
  CHECK(memory.allocated - allocated <= 1024 * sizeof(cursiv::CstNode));
}

// A watched run reads the stop once per run of records, at the check that
// guards its capacity; the watch ends with its scope and never travels with a
// move.
void a_watched_run_answers_a_stop_within_a_run_of_records() {
  constexpr cursiv::NodeCount kRun = 64 * 1024;
  // The arena owns the records, as a tree's does.
  std::pmr::monotonic_buffer_resource arena;
  cursiv::CancellationTokenSource source;
  cursiv::CstRun run;
  run.bind(&arena);
  run.reserveRecords(std::size_t{4} * kRun);
  cursiv::NodeCount written = 0;
  bool threw = false;
  {
    cursiv::CstRun::Watch watch(run, source.get_token());
    for (; written < kRun / 2; ++written) run.leaf(written, written + 1, 0);
    source.request_stop();
    try {
      for (; written < 4 * kRun; ++written) run.leaf(written, written + 1, 0);
    } catch (const cursiv::OperationCancelled&) {
      threw = true;
    }
  }
  CHECK(threw && written <= kRun);

  // Unwatched again: the stop is no longer read, and the capacity still grows.
  for (cursiv::NodeCount i = 0; i < 4 * kRun; ++i) run.leaf(i, i + 1, 0);
  CHECK(run.records() == written + 4 * kRun);

  cursiv::CstRun watched;
  watched.bind(&arena);
  cursiv::CstRun::Watch watch(watched, source.get_token());
  cursiv::CstRun moved(std::move(watched));
  for (cursiv::NodeCount i = 0; i < 4 * kRun; ++i) moved.leaf(i, i + 1, 0);
  CHECK(moved.records() == 4 * kRun);
}

void entry_defaults() {
  cursiv::Cst cst{"ab cd"};
  build_pair(cst);
  // Entry binding is the parser's (a friend); a bare tree has none.
  CHECK(!cst.hasEntry());
  CHECK(!cst.accepted());
  CHECK(cst.entryRoot() == cursiv::kNoNode);
}

void moved_from_is_empty() {
  cursiv::Cst cst{"ab cd"};
  build_pair(cst);

  cursiv::Cst taken = std::move(cst);
  CHECK(taken.size() == 4);
  CHECK(taken.text(3) == "ab cd");

  CHECK(cst.size() == 0);
  CHECK(cst.text().empty());
  CHECK(!cst.hasEntry());
  CHECK(!cst.accepted());
  CHECK(cst.entryRoot() == cursiv::kNoNode);
  CHECK(cst.entryBegin() == 0 && cst.entryEnd() == 0);

  // Reusable afterwards: `reset` rebuilds the pool the move took away.
  cst.reset("zz");
  cursiv::CstBuilder(cst).stream().leaf(0, 2, 0);
  CHECK(cst.size() == 1 && cst.text(0) == "zz");

  // Move-assignment leaves the same state, and self-assignment is a no-op.
  cursiv::Cst sink;
  sink = std::move(cst);
  CHECK(sink.size() == 1 && cst.size() == 0);
  // Through an indirection: gcc rejects the literal self-move under
  // -Werror=self-move, and aliasing callers are exactly what the guard is for.
  const auto move_into = [](cursiv::Cst& to, cursiv::Cst& from) {
    to = std::move(from);
  };
  move_into(sink, sink);
  CHECK(sink.size() == 1 && sink.text(0) == "zz");
}

// A repair belongs to the tree: it moves with it and goes with a reset.
void diagnostics_follow_the_tree() {
  cursiv::Cst cst{"ab cd"};
  cursiv::CstBuilder b(cst);
  b.noteRepair(cursiv::DiagnosticKind::Deleted, cursiv::kNoElement, 0, 2);
  CHECK(cst.recovered() && cst.diagnostics().size() == 1);
  CHECK(cst.diagnostics()[0].kind == cursiv::DiagnosticKind::Deleted);

  cursiv::Cst taken = std::move(cst);
  CHECK(taken.recovered() && taken.diagnostics().size() == 1);
  CHECK(!cst.recovered() && cst.diagnostics().empty());

  // A work-bound note repairs nothing: it is kept, and the tree is
  // not recovered by it alone.
  cursiv::Cst bounded{"ab cd"};
  cursiv::CstBuilder(bounded).noteRepair(cursiv::DiagnosticKind::Bounded,
                                         cursiv::kNoElement, 0, 5);
  CHECK(!bounded.recovered() && bounded.diagnostics().size() == 1);
  cursiv::CstBuilder(bounded).noteRepair(cursiv::DiagnosticKind::Deleted,
                                         cursiv::kNoElement, 0, 2);
  CHECK(bounded.recovered());

  // A second parse on the same tree starts clean.
  taken.reset("zz");
  CHECK(!taken.recovered() && taken.diagnostics().empty());
  CHECK(taken.size() == 0 && taken.text() == "zz");

  // A repair equal to the one before is the same fault; one that names other
  // alternatives is another.
  cursiv::Cst closers{"ab"};
  cursiv::CstBuilder c(closers);
  const auto insert = [&c](std::vector<cursiv::ElementId> also) {
    c.noteRepair(cursiv::DiagnosticKind::Inserted, 1, 1, 1, std::move(also));
  };
  insert({2});
  insert({2});
  insert({3});
  CHECK(closers.diagnostics().size() == 2);
  CHECK(closers.diagnostics().back().also == std::vector<cursiv::ElementId>{3});
}

// The leaves are found from the records: the first ending past an offset, the
// one before a record and the next one, over parents, trivia and an empty
// record.
void leaves_are_found_from_the_records() {
  const std::string_view text = "ab cd ef";
  cursiv::Cst cst{text};
  {
    cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
    run.leaf(0, 2, 0);      // 0
    run.hidden(2, 3, 0);    // 1
    run.leaf(3, 5, 0);      // 2
    run.close(0, 5, 4, 0);  // 3, a parent
    run.hidden(5, 6, 0);    // 4, trailing trivia
    run.leaf(6, 6, 0);      // 5, an empty record
    run.leaf(6, 8, 0);      // 6
    run.close(6, 8, 3, 0);  // 7, a parent
  }
  CHECK(cst.size() == 8 && !cst.childless(3) && !cst.childless(7));
  CHECK(cst.leafAfter(0) == 0 && cst.leafAfter(1) == 0);
  CHECK(cst.leafAfter(2) == 1 && cst.leafAfter(3) == 2);
  CHECK(cst.leafAfter(5) == 4 && cst.leafAfter(6) == 6);
  CHECK(cst.leafAfter(8) == cst.size() && cst.leafAfter(99) == cst.size());
  CHECK(cst.leafBefore(4) == 2 && cst.leafBefore(6) == 5);
  CHECK(cst.leafBefore(cst.size()) == 6 && cst.leafBefore(1) == 0);
  CHECK(cst.nextLeaf(2) == 4 && cst.nextLeaf(4) == 5);
  CHECK(cst.nextLeaf(6) == cst.size());
  const cursiv::CstLeaf trivia = cst.asLeaf(4);
  CHECK(trivia.id == 4 && trivia.hidden && trivia.begin == 5 &&
        trivia.end == 6);
}

}  // namespace

void run() {
  basics();
  growth_keeps_the_records();
  a_large_document_is_reserved_for();
  reservation_follows_record_density();
  a_watched_run_answers_a_stop_within_a_run_of_records();
  entry_defaults();
  moved_from_is_empty();
  diagnostics_follow_the_tree();
  leaves_are_found_from_the_records();
}

}  // namespace cst

// Check each grammar construct against accepted and rejected input.
namespace cst_node {

namespace {

using namespace tcstn;

template <class G>
struct Gen;
template <>
struct Gen<LexG> {
  static constexpr auto make = &tcstn::generated::LexG::createParser;
};
template <>
struct Gen<InfixG> {
  static constexpr auto make = &tcstn::generated::InfixG::createParser;
};
template <>
struct Gen<OverlapG> {
  static constexpr auto make = &tcstn::generated::LexG::createParser;
};
template <>
struct Gen<WordGuardG> {
  static constexpr auto make = &tcstn::generated::LexG::createParser;
};

template <class G>
const cursiv::Parser& engine() {
  static const std::unique_ptr<cursiv::Parser> p = Gen<G>::make();
  return *p;
}

template <class G>
bool reads(std::string_view text) {
  std::string input;
  if constexpr (std::is_same_v<G, OverlapG>) input = "overlap:";
  if constexpr (std::is_same_v<G, WordGuardG>) input = "guard:";
  input += text;
  const cursiv::ParseResult r = engine<G>().parse(input, cursiv::kNoCancel);
  return r.accepted && !r.cst().recovered();
}

// Every span of a fold, a record that holds an operator, in tape order: a
// precedence table shows as the nesting of the folds.
template <class G>
std::string spans_of(std::string_view text) {
  const cursiv::ParseResult r = engine<G>().parse(text, cursiv::kNoCancel);
  if (!r.accepted) return "<refused>";
  const cursiv::Cst& cst = r.cst();
  std::string out;
  for (cursiv::NodeId i = 0; i < cst.size(); ++i) {
    bool fold = false;
    for (const cursiv::NodeId child : cst.reverseChildren(i)) {
      const std::string_view word = cst.text(child);
      fold = fold || word == "+" || word == "-" || word == "*" || word == "/" ||
             word == "^";
    }
    if (!fold) continue;
    const cursiv::CstNode& n = cst[i];
    out += '[';
    out += std::to_string(n.begin);
    out += ',';
    out += std::to_string(n.end);
    out += ')';
  }
  return out;
}

void a_refused_word_stops_the_token_where_the_predicate_did() {
  const char* trivia[] = {
      "#\na",
      "#  \na",
      "#define X\na",
      "#  define X\na",
      // The word's own boundary: `#includes` is not `#include`.
      "#includes_more\na",
      "#  includex\na",
      // A proper prefix of the word is not the word.
      "#inclu\na",
      "#includ\na",
      "#i\na",
  };
  const char* parser[] = {
      // The word is spelled: the line stays for whoever reads `#include`.
      "#include <x.h>\na",
      "#  include <x.h>\na",
      "#include\na",
      "#include \na",
  };
  for (const char* t : trivia) CHECK(reads<WordGuardG>(t));
  for (const char* t : parser) CHECK(!reads<WordGuardG>(t));
}

void ikw_reads_either_case_and_stops_at_the_boundary() {
  CHECK(reads<LexG>("entity a"));
  CHECK(reads<LexG>("ENTITY a"));
  CHECK(reads<LexG>("EnTiTy a"));
  // The boundary of `kw<>` is what refuses a longer word.
  CHECK(!reads<LexG>("entityx a"));
  CHECK(!reads<LexG>("entit a"));
}

void through_runs_to_its_literal_closer() {
  CHECK(reads<LexG>("a , /* b */ c"));
  CHECK(reads<LexG>("a , /**/ c"));
  // A closer half-spelled inside the run does not end it.
  CHECK(reads<LexG>("a , /* * / ** */ c"));
  CHECK(!reads<LexG>("a , /* b c"));
}

void repeat_counts_exactly() {
  CHECK(reads<LexG>("\\u00ff"));
  CHECK(reads<LexG>("\\u0000\\uabcd"));
  CHECK(!reads<LexG>("\\u00f"));
  CHECK(!reads<LexG>("\\u00fff"));
}

void a_frontier_of_one_byte_refuses_the_digit_behind_it() {
  CHECK(reads<LexG>("@a"));
  CHECK(reads<LexG>("@a1"));
  CHECK(reads<LexG>("@a,@b"));
  // The identifier `1` is spellable, so the refusal is the frontier's own.
  CHECK(!reads<LexG>("@1"));
  CHECK(!reads<LexG>("@a,@2b"));
}

void two_overlapping_bytes_are_decided_by_the_state() {
  // The same byte, read as either terminal, by what follows it alone.
  CHECK(reads<OverlapG>("a*b"));
  CHECK(reads<OverlapG>("a*1"));
  // A byte only one of the two spells stays decided without a fork.
  CHECK(reads<OverlapG>("a!1"));
  CHECK(reads<OverlapG>("a~1"));
  CHECK(!reads<OverlapG>("a!b"));
  CHECK(!reads<OverlapG>("a*"));
}

// Every visible record that holds others around the caret is a step of a
// selection: around a parenthesised operand, the node and the parentheses
// are two. A leaf may give way to the word just before the caret.
void every_record_around_the_caret_is_a_selection_step() {
  cursiv::Document document(
      cursiv::TextDocument::create("mem:/e.e", "e", 1, "(1+2)*3"));
  document.parseResult = engine<InfixG>().parse(
      document.textDocument().getText(), cursiv::kNoCancel);
  const cursiv::Cst& cst = document.parseResult.cst();
  for (std::uint32_t offset = 0; offset < 7; ++offset) {
    const lsp::Position caret{0, offset};
    const std::vector<lsp::SelectionRange> answer =
        cursiv::DefaultSelectionRangeProvider{}.getSelectionRanges(
            document, {&caret, 1}, cursiv::kNoCancel);
    for (cursiv::NodeId id = 0; id < cst.size(); ++id) {
      const cursiv::CstNode& node = cst[id];
      if (node.isHidden() || cst.subtreeBegin(id) == id ||
          offset < node.begin || offset >= node.end)
        continue;
      bool step = false;
      for (const lsp::SelectionRange* at = answer.empty() ? nullptr
                                                          : &answer.front();
           at != nullptr; at = at->parent.get())
        step = step || (at->range.start.character == node.begin &&
                        at->range.end.character == node.end);
      CHECK(step);
    }
  }
}

void infix_binds_by_its_levels() {
  CHECK(reads<InfixG>("1+2*3"));
  CHECK(reads<InfixG>("(1+2)*3"));
  CHECK(reads<InfixG>("1"));
  CHECK(!reads<InfixG>("1+"));
  CHECK(!reads<InfixG>("+1"));

  // A primary alone is no fold: it commits no record of the infix row.
  CHECK(spans_of<InfixG>("1").empty());
  // `*` binds tighter, so the multiplication is the inner fold either way.
  CHECK(spans_of<InfixG>("1+2*3") == "[2,5)[0,5)");
  CHECK(spans_of<InfixG>("1*2+3") == "[0,3)[0,5)");
  // Equal steps group to the left, as the table declares.
  CHECK(spans_of<InfixG>("1+2+3") == "[0,3)[0,5)");
  CHECK(spans_of<InfixG>("1*2*3") == "[0,3)[0,5)");

  CHECK(spans_of<InfixG>("~1^2^3") == "[3,6)[1,6)");
}

}  // namespace

void run() {
  ikw_reads_either_case_and_stops_at_the_boundary();
  a_refused_word_stops_the_token_where_the_predicate_did();
  through_runs_to_its_literal_closer();
  repeat_counts_exactly();
  a_frontier_of_one_byte_refuses_the_digit_behind_it();
  two_overlapping_bytes_are_decided_by_the_state();
  infix_binds_by_its_levels();
  every_record_around_the_caret_is_a_selection_step();
}

}  // namespace cst_node

// Where a member was written and a keyword spelled: an out-of-range index
// clamps, a hidden keyword is skipped, an owned child is a boundary, and a
// keyword under a directive is found.
namespace cst_utils {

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
  CHECK(cursiv::findNodesForProperty(p.root(), "name", cursiv::kNoCancel)
            .empty());
  // Asked of the Item itself, it answers.
  const std::vector<cursiv::CstNodeView> names = cursiv::findNodesForProperty(
      *p.doc().items[0], "name", cursiv::kNoCancel);
  CHECK(names.size() == 1);
  if (!names.empty()) CHECK(names[0].text() == "aa");
}

// A node whose one record is its keyword answers for that keyword, and its
// parent, for which that record is a boundary, does not.
void a_keyword_node_answers_for_its_own_keyword() {
  const Parsed p("doc mark item aa");
  const auto* doc = static_cast<Doc*>(p.r.value);
  CHECK(doc != nullptr && doc->mark.has_value());
  if (doc == nullptr || !doc->mark.has_value()) return;
  const cursiv::AstNode& mark = **doc->mark;
  const std::vector<cursiv::CstNodeView> own =
      cursiv::findNodesForKeyword(mark, "mark", cursiv::kNoCancel);
  CHECK(own.size() == 1);
  if (!own.empty()) CHECK(own[0].id == mark.cstNodeId);
  const auto one = cursiv::findNodeForKeyword(mark, "mark", cursiv::kNoCancel);
  CHECK(one);
  if (one) CHECK(one.id == mark.cstNodeId);
  CHECK(
      cursiv::findNodesForKeyword(p.root(), "mark", cursiv::kNoCancel).empty());
  CHECK(!cursiv::findNodeForKeyword(p.root(), "mark", cursiv::kNoCancel));
  CHECK(
      cursiv::findNodesForKeyword(p.root(), "item", cursiv::kNoCancel).size() ==
      1);
}

// Out of range clamps to the last occurrence; nullopt stays "never at all".
void an_out_of_range_index_clamps() {
  const Parsed p("doc item aa item bb");
  const auto second =
      cursiv::findNodeForKeyword(p.root(), "item", cursiv::kNoCancel, 1);
  CHECK(second);
  const auto far =
      cursiv::findNodeForKeyword(p.root(), "item", cursiv::kNoCancel, 9);
  CHECK(far);
  if (second && far) CHECK(far.id == second.id);
  CHECK(!cursiv::findNodeForKeyword(p.root(), "absent", cursiv::kNoCancel, 0));
}

// A keyword fused under `?=` is the directive's own record, relabelled; it is
// still the word the author spelled, and the search finds it.
void a_fused_keyword_is_still_found() {
  const Parsed p("doc locked item aa");
  CHECK(static_cast<Doc*>(p.r.value)->locked);
  const std::vector<cursiv::CstNodeView> found =
      cursiv::findNodesForKeyword(p.root(), "locked", cursiv::kNoCancel);
  CHECK(found.size() == 1);
  if (!found.empty()) CHECK(found[0].text() == "locked");
  // The unfused neighbour is found too.
  CHECK(
      cursiv::findNodesForKeyword(p.root(), "doc", cursiv::kNoCancel).size() ==
      1);
}

// A word the grammar reads in either case is that keyword in any case, written
// or asked; a word read exactly is asked exactly.
void a_folded_keyword_is_found_in_any_case() {
  const Parsed cased("EvEnTs aa");
  CHECK(cursiv::findNodesForKeyword(cased.root(), "events", cursiv::kNoCancel)
            .size() == 1);
  const auto upper =
      cursiv::findNodeForKeyword(cased.root(), "EVENTS", cursiv::kNoCancel);
  CHECK(upper);
  if (upper) CHECK(upper.text() == "EvEnTs");
  const Parsed exact("state aa");
  CHECK(cursiv::findNodesForKeyword(exact.root(), "state", cursiv::kNoCancel)
            .size() == 1);
  CHECK(cursiv::findNodesForKeyword(exact.root(), "STATE", cursiv::kNoCancel)
            .empty());
}

// A keyword a data rule reads alone is still the word the author spelled.
void a_keyword_alone_in_a_data_rule_is_found() {
  const Parsed p("use twin high");
  const std::vector<cursiv::CstNodeView> found =
      cursiv::findNodesForKeyword(p.root(), "high", cursiv::kNoCancel);
  CHECK(found.size() == 1);
  if (!found.empty()) CHECK(found[0].text() == "high");
}

// The records strictly between two others, as maximal subtrees.
void interior_nodes_walk_the_extent() {
  const Parsed p("doc item aa item bb item cc");
  const std::vector<cursiv::CstNodeView> kws =
      cursiv::findNodesForKeyword(p.root(), "item", cursiv::kNoCancel);
  CHECK(kws.size() == 3);
  if (kws.size() != 3) return;
  const std::vector<cursiv::NodeId> mid =
      cursiv::interiorNodes(p.root(), kws[0].id, kws[2].id, cursiv::kNoCancel);
  // Whatever sits between the first and third `item` covers the second.
  bool coversSecond = false;
  for (const cursiv::NodeId id : mid)
    coversSecond |= p.r.cst().subtreeBegin(id) <= kws[1].id && kws[1].id <= id;
  CHECK(coversSecond);
  // Asked of an item, the search starts at the root that holds both.
  CHECK(p.doc().items.size() == 3);
  if (p.doc().items.size() == 3)
    CHECK(cursiv::interiorNodes(*p.doc().items[2], kws[0].id, kws[2].id,
                                cursiv::kNoCancel) == mid);
  CHECK(cursiv::interiorNodes(p.root(), cursiv::kNoNode, kws[2].id,
                              cursiv::kNoCancel)
            .empty());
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
    return cursiv::interiorNodes(top, from, to, cursiv::kNoCancel, held.get());
  };
  CHECK((between(open, close) == std::vector<cursiv::NodeId>{middle}));
  CHECK((between(leftNode, close) == std::vector<cursiv::NodeId>{middle}));
  CHECK(between(open, leftNode).empty());
  CHECK((between(close, open) == std::vector<cursiv::NodeId>{middle}));
  // A node holding one endpoint only asks its container, and alone finds none.
  cursiv::AstNode inner;
  inner.cstNodeId = rightNode;
  inner.parent = &top;
  CHECK((cursiv::interiorNodes(inner, open, close, cursiv::kNoCancel,
                               held.get()) ==
         std::vector<cursiv::NodeId>{middle}));
  inner.parent = nullptr;
  CHECK(cursiv::interiorNodes(inner, open, close, cursiv::kNoCancel, held.get())
            .empty());

  cursiv::Cst forest("ab");
  cursiv::CstRun& roots = cursiv::CstBuilder(forest).stream();
  roots.leaf(0, 1, 0);
  roots.leaf(1, 2, 0);
  constexpr cursiv::NodeId first = 0, last = 1;
  const auto trees = holding(std::move(forest));
  cursiv::AstNode tree;
  tree.cstNodeId = last;
  CHECK(cursiv::interiorNodes(tree, first, last, cursiv::kNoCancel, trees.get())
            .empty());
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
      const auto inside =
          cursiv::interiorNodes(nodes[i], leaves[3 * i], leaves[3 * i + 2],
                                cursiv::kNoCancel, held.get());
      found += inside.size() == 1 && inside.front() == leaves[3 * i + 1];
    }
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    CHECK(found == kDepth);
    return elapsed;
  };
  const auto nearTip = search(kDepth / 16);
  CHECK(search(kDepth) < nearTip * 8);
}

// A hidden record is found by rule name; the leaf a caret resolves to is the
// last visible one at or before the offset, hidden ones stepped over; and
// the node that owns it is found from there.
void find_hidden_nodes_and_leaf_and_owner_answer_a_caret() {
  constexpr std::string_view kText = "doc # note\nitem aa item bb";
  const Parsed p(kText);

  const std::vector<cursiv::CstNodeView> notes =
      cursiv::findHiddenNodes(p.root(), "NOTE", cursiv::kNoCancel);
  CHECK(notes.size() == 1);
  if (!notes.empty()) CHECK(notes[0].text() == "# note");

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
  CHECK(cursiv::findNodesForProperty(root, "name", cursiv::kNoCancel).empty());
  CHECK(!cursiv::findNodeForProperty(root, "name", cursiv::kNoCancel));
  CHECK(cursiv::findNodesForKeyword(root, "doc", cursiv::kNoCancel).empty());
  CHECK(!cursiv::findNodeForKeyword(root, "doc", cursiv::kNoCancel));
  CHECK(cursiv::findHiddenNodes(root, "NOTE", cursiv::kNoCancel).empty());
}

// The map follows the result through a move, by construction and by
// assignment: the tree travels by pointer and the vector keeps its buffer.
void the_map_follows_the_result_through_a_move() {
  Parsed p("doc item aa item bb");
  const std::vector<cursiv::CstNodeView> before =
      cursiv::findNodesForKeyword(p.root(), "item", cursiv::kNoCancel);
  CHECK(before.size() == 2);

  cursiv::ParseResult moved = std::move(p.r);
  CHECK(!static_cast<bool>(p.r) && p.r.value == nullptr);
  CHECK(moved.cst().owned().data() == moved.nodes().data());

  // Held by another document, it answers as it did. Its root's parent is still
  // the first one, so the holder is named rather than walked up to.
  Parsed other("doc item cc");
  struct References : cursiv::DefaultDocumentReferences {
    using DefaultDocumentReferences::DefaultDocumentReferences;
    std::weak_ptr<const cursiv::Grammar> grammar;
    ~References() noexcept override { CHECK(!grammar.expired()); }
  };
  auto references = std::make_unique<References>(
      *tab::generated::All::kAst.meta, other.r.cst());
  std::shared_ptr<const cursiv::Grammar> grammar(std::make_shared<int>(),
                                                 other.r.cst().grammar());
  references->grammar = grammar;
  other.r.bindGrammar(std::move(grammar));
  other.r.references = std::move(references);
  other.r = std::move(moved);
  const std::vector<cursiv::CstNodeView> after = cursiv::findNodesForKeyword(
      other.root(), "item", cursiv::kNoCancel, other.document);
  CHECK(after.size() == 2);
  if (before.size() == 2 && after.size() == 2)
    CHECK(before[0].id == after[0].id && before[1].id == after[1].id);
  CHECK(other.r.cst().owned().data() == other.r.nodes().data());
}

// The single answer at index zero is the list's first, whether the member is
// written by a child, by the node's own record, or never.
void index_zero_answers_what_the_list_answers() {
  const Parsed p("doc item aa item bb item cc");
  const auto* doc = static_cast<Doc*>(p.r.value);
  CHECK(doc != nullptr && doc->items.size() == 3);
  if (doc == nullptr || doc->items.size() != 3) return;

  const std::vector<cursiv::CstNodeView> keywords =
      cursiv::findNodesForKeyword(p.root(), "item", cursiv::kNoCancel);
  CHECK(keywords.size() == 3);
  const auto first =
      cursiv::findNodeForKeyword(p.root(), "item", cursiv::kNoCancel);
  const auto zero =
      cursiv::findNodeForKeyword(p.root(), "item", cursiv::kNoCancel, 0);
  CHECK(first && zero && !keywords.empty());
  if (first && zero && !keywords.empty()) {
    CHECK(first.id == keywords.front().id);
    CHECK(zero.id == keywords.front().id);
  }

  // `name` is the member the Item's own record fills: the node answers for
  // itself, in both spellings.
  const cursiv::AstNode& item = *doc->items[1];
  const std::vector<cursiv::CstNodeView> names =
      cursiv::findNodesForProperty(item, "name", cursiv::kNoCancel);
  const auto name =
      cursiv::findNodeForProperty(item, "name", cursiv::kNoCancel);
  CHECK(!names.empty() && name);
  if (!names.empty() && name) CHECK(name.id == names.front().id);
  if (name) CHECK(name.text() == "bb");

  CHECK(cursiv::findNodesForProperty(p.root(), "nosuch", cursiv::kNoCancel)
            .empty());
  CHECK(!cursiv::findNodeForProperty(p.root(), "nosuch", cursiv::kNoCancel));
  CHECK(!cursiv::findNodeForKeyword(p.root(), "nosuch", cursiv::kNoCancel));
}

// Every index answers the list's clamped entry, on both sides -- including a
// member the node's own record fills, past the end.
void every_index_clamps_to_the_list() {
  const Parsed p("doc item aa item bb item cc");
  const std::vector<cursiv::CstNodeView> keywords =
      cursiv::findNodesForKeyword(p.root(), "item", cursiv::kNoCancel);
  CHECK(keywords.size() == 3);
  for (const std::size_t k : {0u, 1u, 2u, 3u, 99u}) {
    const auto at =
        cursiv::findNodeForKeyword(p.root(), "item", cursiv::kNoCancel, k);
    CHECK(at);
    if (at && !keywords.empty())
      CHECK(at.id ==
            keywords[std::min<std::size_t>(k, keywords.size() - 1)].id);
  }
  const auto* doc = static_cast<Doc*>(p.r.value);
  if (doc == nullptr || doc->items.empty()) return;
  const cursiv::AstNode& item = *doc->items[0];
  const std::vector<cursiv::CstNodeView> names =
      cursiv::findNodesForProperty(item, "name", cursiv::kNoCancel);
  CHECK(names.size() == 1);
  const auto past =
      cursiv::findNodeForProperty(item, "name", cursiv::kNoCancel, 5);
  CHECK(past);
  if (past && !names.empty()) CHECK(past.id == names.front().id);
}

// A tree with a long member list: every answer equals the same walk that asks
// the owned nodes' records, by binary search, where a construction ends.
void the_cursor_answers_what_a_search_answers() {
  std::string text = "doc mark";
  for (int i = 0; i < 200; ++i) text += " item aa";
  const Parsed p(text);
  const auto* doc = static_cast<Doc*>(p.r.value);
  CHECK(doc != nullptr && doc->items.size() == 200 && doc->mark.has_value());
  if (doc == nullptr || doc->items.size() != 200 || !doc->mark.has_value())
    return;
  const cursiv::Cst& cst = p.r.cst();

  std::vector<cursiv::NodeId> ownedIds;
  for (const cursiv::AstNode* const node : p.r.nodes())
    ownedIds.push_back(node->cstNodeId);
  // A member's writer is asked before the boundary, a keyword after it.
  const auto reference = [&](cursiv::NodeId root, auto&& matches,
                             bool writerFirst) {
    std::vector<cursiv::NodeId> out;
    const auto owned = [&](cursiv::NodeId id) {
      return std::binary_search(ownedIds.begin(), ownedIds.end(), id);
    };
    const auto walk = [&](auto&& self, cursiv::NodeId at) -> void {
      for (const cursiv::NodeId child : cst.reverseChildren(at)) {
        if (!writerFirst && owned(child)) continue;
        if (matches(child)) {
          out.push_back(child);
          continue;
        }
        if (owned(child)) continue;
        if (!cst.childless(child)) self(self, child);
      }
    };
    walk(walk, root);
    std::reverse(out.begin(), out.end());
    return out;
  };
  const auto withOwn = [&](cursiv::NodeId root,
                           std::vector<cursiv::NodeId> found) {
    if (engine().getGrammar().recordFills(cst[root], "name"))
      found.insert(found.begin(), root);
    return found;
  };
  const cursiv::Grammar& grammar = engine().getGrammar();
  const auto spells = [&](cursiv::NodeId id, std::string_view word) {
    const cursiv::CstNode& n = cst[id];
    return n.subtreeSize == 1 && !n.isHidden() && cst.text(id) == word &&
           grammar.recordIsLiteral(n);
  };
  const auto keywordAt = [&](cursiv::NodeId root, std::string_view word) {
    if (spells(root, word)) return std::vector<cursiv::NodeId>{root};
    return reference(
        root, [&](cursiv::NodeId id) { return spells(id, word); }, false);
  };
  const auto name = [&](cursiv::NodeId id) {
    return grammar.recordWrites(cst[id], "name");
  };
  const auto same = [](const std::vector<cursiv::CstNodeView>& got,
                       const std::vector<cursiv::NodeId>& want) {
    if (got.size() != want.size()) return false;
    for (std::size_t i = 0; i < got.size(); ++i)
      if (got[i].id != want[i]) return false;
    return true;
  };
  for (const cursiv::AstNode* const node :
       std::initializer_list<const cursiv::AstNode*>{
           p.r.value, *doc->mark, doc->items[0], doc->items[100],
           doc->items[199]}) {
    const cursiv::NodeId root = node->cstNodeId;
    for (const std::string_view word : {"item", "mark"})
      CHECK(same(cursiv::findNodesForKeyword(*node, word, cursiv::kNoCancel),
                 keywordAt(root, word)));
    CHECK(same(cursiv::findNodesForProperty(*node, "name", cursiv::kNoCancel),
               withOwn(root, reference(root, name, true))));
  }
}

// A name whose text spells a keyword is not one: the grammar is asked last,
// and it still refuses the name leaf.
void a_data_rule_that_spells_a_keyword_is_not_one() {
  const Parsed p("doc item item");
  const std::vector<cursiv::CstNodeView> found =
      cursiv::findNodesForKeyword(p.root(), "item", cursiv::kNoCancel);
  CHECK(found.size() == 1);
  const auto* doc = static_cast<Doc*>(p.r.value);
  CHECK(doc != nullptr && doc->items.size() == 1);
  if (doc != nullptr && doc->items.size() == 1) {
    CHECK(doc->items[0]->name == "item");
    CHECK(cursiv::findNodesForKeyword(*doc->items[0], "item", cursiv::kNoCancel)
              .empty());
  }
}

}  // namespace

// Readers also accept deeply nested concrete regions with no AST ownership
// boundary. A search must not use one call-stack frame per composite.
void deep_concrete_regions_need_no_recursive_stack() {
  const Parsed parsed("doc # note\nitem aa");
  const auto notes =
      cursiv::findHiddenNodes(parsed.root(), "NOTE", cursiv::kNoCancel);
  CHECK(notes.size() == 1);
  const auto stamp = notes.front().node().element();

  cursiv::Cst cst("# note");
  cursiv::CstBuilder builder(cst);
  builder.stream().hidden(0, 6, stamp);
  for (cursiv::NodeCount depth = 0; depth < 100000; ++depth)
    builder.stream().close(0, 6, builder.stream().records() + 1, 0);
  builder.bindModel(engine().getGrammar(), {});
  // A document holds the hand-built tree, which owns no node: nothing stops
  // the walk.
  cursiv::Document holder(
      cursiv::TextDocument::create("file:///deep", "deep", 0, "# note"));
  holder.parseResult = cursiv::ParseResult(std::move(cst));
  cursiv::AstNode root;
  root.cstNodeId = holder.parseResult.cst().size() - 1;
  const auto found =
      cursiv::findHiddenNodes(root, "NOTE", cursiv::kNoCancel, &holder);
  CHECK(found.size() == 1 && found.front().id == 0);
  CHECK(found.front().text() == "# note");
}

void only_retained_nodes_keep_their_property_origins() {
  cursiv::Cst cst("ab");
  auto& records = cursiv::CstBuilder(cst).stream();
  records.leaf(0, 1, 0);
  records.close(0, 1, 2, 0);
  records.leaf(1, 2, 0);
  records.close(0, 2, 4, 0);
  cursiv::ParseResult result(std::move(cst));
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  auto* discarded = builder.createNode<tcstn::ast::Expr>(0);
  builder.moveNode(*discarded, 1, true);
  auto* root = builder.createNode<tcstn::ast::Expr>(2);
  builder.moveNode(*root, 2, true);
  builder.moveNode(*root, 3, true);
  builder.finish(root, cursiv::AstBuildError::None);
  const auto origins = result.propertyOrigins();
  CHECK(result.nodes().size() == 1 && result.value == root);
  CHECK(origins.size() == 1 && origins.front().record == 2 &&
        origins.front().owner == root);
}

// A record holds a node while one is built from it: a node that leaves it,
// moved or discarded, takes the mark away unless another node shares it.
void a_record_holds_a_node_while_one_is_built_from_it() {
  cursiv::Cst cst("ab");
  auto& records = cursiv::CstBuilder(cst).stream();
  records.leaf(0, 1, 0);
  records.close(0, 1, 2, 0);
  records.leaf(1, 2, 0);
  records.close(0, 2, 4, 0);
  cursiv::ParseResult result(std::move(cst));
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
  builder.finish(root, cursiv::AstBuildError::None);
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
      const auto sites = cursiv::findNodesForProperty(
          node, field, cursiv::kNoCancel, &document);
      const auto first = cursiv::findNodeForProperty(
          node, field, cursiv::kNoCancel, 0, &document);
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
    return cursiv::findNodesForKeyword(node, word, cursiv::kNoCancel, &document)
        .size();
  };
  CHECK(count(*root, "+") == 1 && count(*root, "*") == 0);
  CHECK(count(*root, "(") == 1 && count(*root, ")") == 1);
  CHECK(count(*root->right, "*") == 1 && count(*root->right, "+") == 0);
  CHECK(count(*root->right, "(") == 1 && count(*root->right, ")") == 1);
}

void run() {
  only_retained_nodes_keep_their_property_origins();
  a_record_holds_a_node_while_one_is_built_from_it();
  a_property_site_belongs_to_the_node_that_took_it();
  a_keyword_of_an_adopted_node_stays_its_own();
  deep_concrete_regions_need_no_recursive_stack();
  a_feature_is_found_and_an_owned_child_is_a_boundary();
  an_out_of_range_index_clamps();
  a_fused_keyword_is_still_found();
  interior_nodes_walk_the_extent();
  interior_nodes_exclude_the_endpoint_branches();
  interior_nodes_skip_what_follows_the_close();
  find_hidden_nodes_and_leaf_and_owner_answer_a_caret();
  the_tree_names_the_grammar_that_built_it();
  the_map_follows_the_result_through_a_move();
  index_zero_answers_what_the_list_answers();
  every_index_clamps_to_the_list();
  the_cursor_answers_what_a_search_answers();
  a_data_rule_that_spells_a_keyword_is_not_one();
  a_keyword_node_answers_for_its_own_keyword();
  a_folded_keyword_is_found_in_any_case();
  a_keyword_alone_in_a_data_rule_is_found();
}

}  // namespace cst_utils

namespace reference_resolution {

namespace {
using namespace cursiv;
using namespace std::chrono_literals;
struct Node : AstNode {};
using Ref = reference<Node>;
using Multi = multi_reference<Node>;

struct Resolver : detail::RefResolver {
  std::function<Node*(std::uint32_t)> one;
  std::function<RefState(detail::MultiRefItems&)> many;
  RefState resolve(const detail::RefAccess& ref) const override {
    if (ref.isMulti()) return many(ref.items());
    ref.node() = one(ref.handle);
    return ref.node() ? RefState::Resolved : RefState::ErrorNotFound;
  }
};

// Forces one reference as the linker does: a phase carrying `token`.
struct Owner : AstNode {
  const Ref* ref = nullptr;
};
constexpr detail::RefFn kForce =
    [](const AstNode& o, std::uint32_t) noexcept -> const detail::RefAccess& {
  return detail::RefAccess::of(*static_cast<const Owner&>(o).ref);
};
constexpr detail::AstMetaData kForceMeta{.refs = &kForce};
void force(const Ref& ref, const CancellationToken& token) {
  Owner owner;
  owner.ref = &ref;
  const Cst cst;
  DefaultDocumentReferences references(kForceMeta, cst);
  references.handles.push_back({&owner});
  references.force(references.handles, token);
}

// What a stub hands back: the targets it gathered, named once at the end.
detail::MultiRefItems named(const std::vector<detail::MultiRefItem>& store) {
  return store;
}

template <class R>
RefState raw(const R& r) {
  return cursiv::detail::RefAccess::of(r).load();
}

// Counted in turns given away, not in seconds: a loaded machine runs the
// threads awaited as often in a turn as an idle one.
template <class R>
void observed(const R& r) {
  for (unsigned turns = 0;
       raw(r) != detail::kRefObserved && turns != (1u << 20); ++turns)
    std::this_thread::yield();
  CHECK(raw(r) == detail::kRefObserved);
}

// The steps the test has taken, for the watchdog to read.
std::atomic<unsigned> g_steps{0};
void step() { g_steps.fetch_add(1, std::memory_order_relaxed); }

void a_shared_dependency_is_computed_once() {
  Resolver resolver;
  Node target;
  std::array<Ref, 3> refs;
  for (unsigned i = 0; i < refs.size(); ++i) {
    cursiv::detail::RefAccess::of(refs[i]).resolver = &resolver;
    cursiv::detail::RefAccess::of(refs[i]).handle = i;
  }
  std::array<std::atomic<unsigned>, 3> calls{};
  std::latch entered(1), release(1), readers(2);
  resolver.one = [&](unsigned id) {
    ++calls[id];
    if (id == 2) {
      entered.count_down();
      release.wait();
      return &target;
    }
    readers.count_down();
    return refs[2].get();
  };
  std::array<Node*, 3> results{};
  std::jthread producer([&] { results[2] = refs[2].get(); });
  entered.wait();
  std::jthread a([&] { results[0] = refs[0].get(); });
  std::jthread b([&] { results[1] = refs[1].get(); });
  readers.wait();
  observed(refs[2]);
  CHECK(detail::public_ref_state(raw(refs[2])) == RefState::Resolving);
  release.count_down();
  producer.join();
  a.join();
  b.join();
  for (unsigned i = 0; i < refs.size(); ++i) {
    CHECK(results[i] == &target);
    CHECK(calls[i] == 1);
  }
}

// Each thread's provider reads the next thread's reference with nothing in
// hand; `nested` puts a second resolution of the same thread in the loop.
void cycles_cross_threads(unsigned count, bool nested) {
  Resolver resolver;
  const unsigned stride = nested ? 2 : 1;
  std::vector<Ref> refs(count * stride);
  for (unsigned i = 0; i < refs.size(); ++i) {
    cursiv::detail::RefAccess::of(refs[i]).resolver = &resolver;
    cursiv::detail::RefAccess::of(refs[i]).handle = i;
  }
  std::barrier entered(static_cast<std::ptrdiff_t>(count));
  resolver.one = [&](unsigned id) {
    if (nested && id % stride == 0) return refs[id + 1].get();
    entered.arrive_and_wait();
    return refs[((id / stride + 1) % count) * stride].get();
  };
  std::vector<RefState> results(count);
  std::vector<std::jthread> threads;
  for (unsigned i = 0; i < count; ++i)
    threads.emplace_back([&, i] { results[i] = refs[i * stride].resolve(); });
  for (auto& thread : threads) thread.join();
  for (const auto& r : refs) CHECK(raw(r) == RefState::ErrorCycle);
  for (const RefState result : results) CHECK(result == RefState::ErrorCycle);
}

// Every link of the loop says cycle, through either reference kind.
void a_cycle_on_one_thread_is_detected() {
  Resolver resolver;
  std::array<Ref, 3> refs;
  for (unsigned i = 0; i < refs.size(); ++i) {
    cursiv::detail::RefAccess::of(refs[i]).resolver = &resolver;
    cursiv::detail::RefAccess::of(refs[i]).handle = i;
  }
  resolver.one = [&](unsigned id) {
    return refs[(id + 1) % refs.size()].get();
  };
  force(refs[0], kNoCancel);
  for (auto& r : refs) CHECK(raw(r) == RefState::ErrorCycle);

  // A multi reference takes the same guard.
  Ref one;
  Multi many;
  cursiv::detail::RefAccess::of(one).resolver =
      cursiv::detail::RefAccess::of(many).resolver = &resolver;
  resolver.one = [&](unsigned) {
    return many.size() != 0 ? many.get(0) : nullptr;
  };
  resolver.many = [&](detail::MultiRefItems&) {
    return one.get() != nullptr ? RefState::Resolved : RefState::ErrorNotFound;
  };
  CHECK(many.resolve() == RefState::ErrorCycle);
  CHECK(raw(one) == RefState::ErrorCycle && raw(many) == RefState::ErrorCycle);
}

void readers_see_a_complete_multi_reference() {
  Resolver resolver;
  Node a, b;
  Multi ref;
  cursiv::detail::RefAccess::of(ref).resolver = &resolver;
  std::latch entered(1), release(1);
  unsigned calls = 0;
  std::vector<detail::MultiRefItem> store;
  resolver.many = [&](detail::MultiRefItems& out) {
    ++calls;
    store.push_back({&a, 0});
    entered.count_down();
    release.wait();
    store.push_back({&b, 0});
    out = named(store);
    return RefState::Resolved;
  };
  std::array<bool, 8> correct{};
  std::jthread producer([&] { (void)ref.resolve(); });
  entered.wait();
  std::vector<std::jthread> readers;
  for (unsigned i = 0; i < correct.size(); ++i)
    readers.emplace_back([&, i] {
      correct[i] = ref.size() == 2 && ref.get(0) == &a && ref.get(1) == &b;
    });
  observed(ref);
  release.count_down();
  producer.join();
  for (auto& reader : readers) reader.join();
  for (bool ok : correct) CHECK(ok);
  CHECK(calls == 1);
}

void cancelling_a_wait_unwinds_its_dependent_reference() {
  Resolver resolver;
  Node target;
  Ref a, b;
  cursiv::detail::RefAccess::of(a).resolver =
      cursiv::detail::RefAccess::of(b).resolver = &resolver;
  cursiv::detail::RefAccess::of(b).handle = 1;
  CancellationTokenSource stop;
  const auto token = stop.get_token();
  std::latch entered(1), release(1);
  resolver.one = [&](unsigned id) {
    if (id == 0) return b.get();
    entered.count_down();
    release.wait();
    return &target;
  };
  std::jthread producer([&] { (void)b.resolve(); });
  entered.wait();
  bool cancelled = false;
  std::jthread reader([&] {
    try {
      force(a, token);
    } catch (const OperationCancelled&) {
      cancelled = true;
    }
  });
  observed(b);
  stop.request_stop();
  reader.join();
  CHECK(cancelled);
  CHECK(raw(a) == RefState::Unresolved &&
        cursiv::detail::RefAccess::of(a).node() == nullptr);
  release.count_down();
  producer.join();
  CHECK(a.get() == &target);
}

void a_cancelled_producer_can_be_replaced_without_duplicate_items() {
  Resolver resolver;
  Node a, b;
  Multi ref;
  cursiv::detail::RefAccess::of(ref).resolver = &resolver;
  std::latch entered(1), release(1);
  std::latch secondEntered(1), secondRelease(1);
  unsigned calls = 0;
  std::vector<detail::MultiRefItem> store;
  resolver.many = [&](detail::MultiRefItems& out) {
    store.clear();
    store.push_back({&a, 0});
    if (++calls == 1) {
      entered.count_down();
      release.wait();
      throw OperationCancelled();
    }
    secondEntered.count_down();
    secondRelease.wait();
    store.push_back({&b, 0});
    out = named(store);
    return RefState::Resolved;
  };
  bool cancelled = false;
  std::jthread producer([&] {
    try {
      (void)ref.resolve();
    } catch (const OperationCancelled&) {
      cancelled = true;
    }
  });
  entered.wait();
  std::array<std::size_t, 6> sizes{};
  std::vector<std::jthread> readers;
  for (unsigned i = 0; i < sizes.size(); ++i)
    readers.emplace_back([&, i] { sizes[i] = ref.size(); });
  observed(ref);
  release.count_down();
  producer.join();
  secondEntered.wait();
  // Readers of the cancelled computation must register again if
  // they wake after a new producer has already claimed the same reference.
  observed(ref);
  secondRelease.count_down();
  for (auto& reader : readers) reader.join();
  CHECK(cancelled && calls == 2);
  for (auto size : sizes) CHECK(size == 2);
  CHECK(ref.get(0) == &a && ref.get(1) == &b);
}

void exceptions_wake_the_readers() {
  Resolver resolver;
  Ref ref;
  cursiv::detail::RefAccess::of(ref).resolver = &resolver;
  std::latch entered(1), release(1);
  resolver.one = [&](unsigned) -> Node* {
    entered.count_down();
    release.wait();
    throw std::runtime_error("provider failed");
  };
  bool threw = false;
  std::jthread producer([&] {
    try {
      (void)ref.resolve();
    } catch (const std::runtime_error&) {
      threw = true;
    }
  });
  entered.wait();
  RefState result = RefState::Unresolved;
  std::jthread reader([&] { result = ref.resolve(); });
  observed(ref);
  release.count_down();
  producer.join();
  reader.join();
  CHECK(threw && result == RefState::ErrorThrown);
}

void rebinding_a_multi_reference_discards_its_previous_targets() {
  Resolver resolver;
  Node a, b;
  Node* target = &a;
  Multi ref;
  cursiv::detail::RefAccess::of(ref).resolver = &resolver;
  std::vector<detail::MultiRefItem> store;
  resolver.many = [&](detail::MultiRefItems& out) {
    store.assign(1, {target, 0});
    out = named(store);
    return RefState::Resolved;
  };
  cursiv::detail::RefAccess::bind(ref, {}, "a");
  CHECK(ref.size() == 1 && ref.get(0) == &a);
  target = &b;
  cursiv::detail::RefAccess::bind(ref, {}, "b");
  CHECK(ref.size() == 1 && ref.get(0) == &b);
}

// The phase is cancelled between the linker's poll and the wait under it.
void an_already_cancelled_wait_never_registers_a_callback_under_lock() {
  Resolver resolver;
  Node target;
  Ref ref, outer;
  cursiv::detail::RefAccess::of(ref).resolver =
      cursiv::detail::RefAccess::of(outer).resolver = &resolver;
  cursiv::detail::RefAccess::of(outer).handle = 1;
  CancellationTokenSource stop;
  std::latch entered(1), release(1);
  resolver.one = [&](unsigned id) {
    if (id == 1) {
      stop.request_stop();
      return ref.get();
    }
    entered.count_down();
    release.wait();
    return &target;
  };
  std::jthread producer([&] { (void)ref.resolve(); });
  entered.wait();
  bool cancelled = false;
  try {
    force(outer, stop.get_token());
  } catch (const OperationCancelled&) {
    cancelled = true;
  }
  CHECK(cancelled && raw(outer) == RefState::Unresolved);
  release.count_down();
  producer.join();
}

// Two threads, one link plural: the loop is found through either reference.
void a_cycle_across_threads_through_a_multi_reference() {
  Resolver resolver;
  Ref one;
  Multi many;
  cursiv::detail::RefAccess::of(one).resolver =
      cursiv::detail::RefAccess::of(many).resolver = &resolver;
  std::barrier entered(2);
  resolver.one = [&](unsigned) {
    entered.arrive_and_wait();
    return many.size() != 0 ? many.get(0) : nullptr;
  };
  resolver.many = [&](detail::MultiRefItems&) {
    entered.arrive_and_wait();
    return one.get() != nullptr ? RefState::Resolved : RefState::ErrorNotFound;
  };
  RefState first = RefState::Unresolved;
  RefState second = RefState::Unresolved;
  {
    std::jthread a([&] { first = one.resolve(); });
    std::jthread b([&] { second = many.resolve(); });
  }
  CHECK(first == RefState::ErrorCycle && second == RefState::ErrorCycle);
}

// References whose `RefResolver` reads each one's out-edges: a DAG resolves, a
// ring is a cycle.
struct Graph : detail::RefResolver {
  std::vector<Ref> refs;
  std::vector<std::vector<unsigned>> edges;
  Node target;
  mutable std::atomic<unsigned> cycles{0};

  explicit Graph(unsigned n) : refs(n), edges(n) {
    for (unsigned i = 0; i < n; ++i) {
      cursiv::detail::RefAccess::of(refs[i]).resolver = this;
      cursiv::detail::RefAccess::of(refs[i]).handle = i;
    }
  }
  RefState resolve(const detail::RefAccess& ref) const override {
    const auto id = ref.handle;
    bool failed = false;
    for (const unsigned child : edges[id]) {
      std::this_thread::yield();
      const RefState s = refs[child].resolve();
      if (s == RefState::ErrorCycle) ++cycles;
      failed = failed || s != RefState::Resolved;
    }
    if (failed) return RefState::ErrorNotFound;
    ref.node() = const_cast<Node*>(&target);
    return RefState::Resolved;
  }
};

// Threads started at random links, half of them under a phase that may be
// cancelled while they wait on each other.
void race_through(const Graph& graph, std::mt19937& rng, unsigned threads,
                  bool cancel) {
  step();
  CancellationTokenSource stop;
  std::vector<std::jthread> running;
  for (unsigned t = 0; t < threads; ++t) {
    const Ref& start = graph.refs[rng() % graph.refs.size()];
    const bool rooted = rng() % 2 == 0;
    running.emplace_back([&stop, &start, rooted] {
      try {
        if (rooted)
          force(start, stop.get_token());
        else
          (void)start.resolve();
      } catch (const OperationCancelled&) {
      }
    });
  }
  if (cancel) {
    std::this_thread::sleep_for(std::chrono::microseconds(rng() % 200));
    stop.request_stop();
  }
}

// However the threads interleave in a DAG, no read answers a cycle: a false one
// would be kept for good.
void threads_through_a_dag_never_see_a_cycle() {
  std::mt19937 rng(7);
  // Cover every graph size and worker count. The latch and barrier cases
  // below force the specific wait and cancellation interleavings.
  for (unsigned round = 0; round < 21; ++round) {
    const unsigned n = 6 + round % 20;
    Graph graph(n);
    for (unsigned i = 0; i < n; ++i)
      for (unsigned j = i + 1; j < n; ++j)
        if (rng() % 4 == 0) graph.edges[i].push_back(j);
    race_through(graph, rng, 2 + round % 7, round % 3 == 0);
    for (const Ref& r : graph.refs) CHECK(!detail::ref_running(raw(r)));
    for (const Ref& r : graph.refs) CHECK(r.resolve() == RefState::Resolved);
    CHECK(graph.cycles.load() == 0);
  }
}

// Around a ring, every link ends a cycle; a cancelled wait is no link of it,
// so a cancelled round ends in errors that are read again as one.
void threads_around_a_ring_all_see_the_cycle() {
  std::mt19937 rng(11);
  // Seven sizes and three cancellation phases complete a cycle in 21 rounds.
  for (unsigned round = 0; round < 21; ++round) {
    const unsigned n = 2 + round % 7;
    Graph graph(n);
    for (unsigned i = 0; i < n; ++i) graph.edges[i].push_back((i + 1) % n);
    const bool cancel = round % 3 == 0;
    race_through(graph, rng, 2 + round % 7, cancel);
    for (const Ref& r : graph.refs) CHECK(!detail::ref_running(raw(r)));
    for (const Ref& r : graph.refs) {
      const RefState s = r.resolve();
      CHECK(cancel ? hasError(s) : s == RefState::ErrorCycle);
    }
  }
}

}  // namespace

void run() {
  a_cycle_on_one_thread_is_detected();
  rebinding_a_multi_reference_discards_its_previous_targets();
#if defined(__wasi__) && !defined(_REENTRANT)
  return;
#endif
  // A test that takes no step for 15 s is stalled, loaded or not; the
  // watchdog reports it even when run directly, outside ctest's timeout.
  std::jthread watchdog([](std::stop_token stop) {
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    for (unsigned seen = g_steps.load();;) {
      wake.wait_for(lock, stop, 15s, [] { return false; });
      if (stop.stop_requested()) return;
      if (g_steps.load() == seen) {
        std::fputs("syntax_tree: no step in 15 s\n", stderr);
        std::abort();
      }
      seen = g_steps.load();
    }
  });
  const auto then = [](auto&& test) {
    test();
    step();
  };
  then(a_shared_dependency_is_computed_once);
  then(readers_see_a_complete_multi_reference);
  then(cancelling_a_wait_unwinds_its_dependent_reference);
  then(exceptions_wake_the_readers);
  then(an_already_cancelled_wait_never_registers_a_callback_under_lock);
  then(threads_through_a_dag_never_see_a_cycle);
  then(threads_around_a_ring_all_see_the_cycle);
  // Each scenario forces its interleaving; keep thread startup bounded.
  for (unsigned i = 0; i < 5; ++i) {
    cycles_cross_threads(2, false);
    cycles_cross_threads(3, true);
    a_cancelled_producer_can_be_replaced_without_duplicate_items();
    a_cycle_across_threads_through_a_multi_reference();
    step();
  }
}

}  // namespace reference_resolution

namespace node_on_its_own {

// A node with another base, made on its own, keeps its members and is freed
// through its `AstNode`.
struct Plain {
  int before = 7;
};
struct Later : cursiv::Extends<Plain, cursiv::AstNode> {
  int after = 3;
};

void run() {
  const cursiv::AstNodePtr node = cursiv::detail::new_ast_node<Later>();
  CHECK(node->type == &cursiv::kAstTypeTag<Later>);
  CHECK(node->parent == nullptr && node->cstNodeId == cursiv::kNoNode);
  const auto* const later = static_cast<const Later*>(node.get());
  CHECK(later->before == 7 && later->after == 3);
}

}  // namespace node_on_its_own

namespace block_arena {

// Wasm linear memory, as an allocator without coalescing sees it: it only
// grows, and a freed range serves again only a request that fits in it. The
// bytes come from the heap; only their place in that memory is modelled.
class LinearMemory final : public std::pmr::memory_resource {
 public:
  std::size_t peak = 0;
  std::size_t last = 0;
  std::size_t blocks() const { return _placed.size(); }

 private:
  void* do_allocate(std::size_t bytes, std::size_t align) override {
    last = bytes;
    // Out of memory well before the address space is.
    if (bytes > std::numeric_limits<std::size_t>::max() / 4)
      throw std::bad_alloc();
    // The smallest freed range that holds it, else new memory at the top.
    auto range = bytes;
    if (const auto fit = _free.lower_bound(bytes); fit != _free.end()) {
      range = *fit;
      _free.erase(fit);
    } else {
      _top += bytes;
      peak = std::max(peak, _top);
    }
    auto* p = std::pmr::new_delete_resource()->allocate(bytes, align);
    _placed.emplace(p, range);
    return p;
  }
  void do_deallocate(void* p, std::size_t bytes, std::size_t align) override {
    const auto range = _placed.find(p);
    _free.insert(range->second);
    _placed.erase(range);
    std::pmr::new_delete_resource()->deallocate(p, bytes, align);
  }
  [[nodiscard]] bool do_is_equal(
      const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }

  std::size_t _top = 0;
  std::multiset<std::size_t> _free;
  // Each live request, and the size of the range it took.
  std::map<void*, std::size_t> _placed;
};

void a_small_tree_shares_one_block_after_a_large_tree() {
  LinearMemory memory;
  cursiv::detail::BlockArena pool(&memory);
  (void)pool.allocate(1024 * 1024, 8);
  pool.release();
  (void)pool.allocate(1024, 8);
  CHECK(memory.last <= 2048);
  const auto peak = memory.peak;
  (void)pool.allocate(3, 1);
  auto* const node = pool.make<std::uint64_t>();
  CHECK(reinterpret_cast<std::uintptr_t>(node) % alignof(std::uint64_t) == 0);
  CHECK(memory.peak == peak);
}

// Model a growing record array interleaved with fixed-size allocations.
std::size_t parse(std::pmr::memory_resource& pool, std::size_t step) {
  constexpr std::size_t kChunk = std::size_t{64} << 10;
  const auto records = step * (std::size_t{700} << 10);
  for (std::size_t i = 0; i < 4 * step; ++i) (void)pool.allocate(kChunk, 16);
  (void)pool.allocate(records, 16);
  for (std::size_t i = 0; i < 4 * step; ++i) (void)pool.allocate(kChunk, 16);
  return 8 * step * kChunk + records;
}

// A document that grows at every reparse needs little more memory than
// its largest parse.
void a_growing_document_reuses_its_blocks() {
  LinearMemory memory;
  cursiv::detail::BlockArena pool(&memory);
  std::size_t largest = 0;
  for (std::size_t step = 1; step <= 40; ++step) {
    largest = std::max(largest, parse(pool, step));
    pool.release();
  }
  CHECK(memory.peak <= 2 * largest);
}

// A request whose block header and alignment do not fit beside it in a
// size_t is refused before any block is taken, and a large one is never
// taken from the current block by a pointer sum that wraps around.
void a_request_past_the_address_space_is_refused() {
  LinearMemory memory;
  cursiv::detail::BlockArena pool(&memory);
  const auto refused = [&pool](std::size_t bytes) {
    try {
      (void)pool.allocate(bytes, 16);
    } catch (const std::bad_alloc&) {
      return true;
    }
    return false;
  };
  constexpr auto kMax = std::numeric_limits<std::size_t>::max();
  CHECK(refused(kMax - 16));
  (void)pool.allocate(64, 16);
  CHECK(refused(kMax - 16));
  // Past the largest power of two: asked as is, which the memory refuses.
  CHECK(refused(kMax / 2 + 2));
  // ...and the pool still allocates what it can hold.
  CHECK(reinterpret_cast<std::uintptr_t>(pool.allocate(64, 16)) % 16 == 0);
}

// A run that outgrows a block of its own gives it back: the nodes that follow
// the records fit in what it left, but for one block.
void an_outgrown_run_gives_its_buffer_back() {
  LinearMemory memory;
  cursiv::detail::BlockArena pool(&memory);
  cursiv::CstRun run;
  run.bind(&pool);
  for (cursiv::TextOffset i = 0; i < (1u << 21); ++i) run.leaf(i, i + 1, 0);
  const std::size_t peak = memory.peak;
  for (int i = 0; i < 256; ++i) (void)pool.allocate(std::size_t{64} << 10, 8);
  CHECK(memory.peak <= peak + cursiv::detail::BlockArena::kCap);
}

// A large allocation in a shared block stays there even after a new block
// takes over.
void a_large_request_inside_a_block_stays_in_it() {
  constexpr auto kHalf = cursiv::detail::BlockArena::kCap / 2;
  constexpr auto kLarge = kHalf + (std::size_t{64} << 10);
  for (const bool advance : {false, true}) {
    LinearMemory memory;
    cursiv::detail::BlockArena pool(&memory);
    // Fill four half-size blocks so the next one reaches the cap.
    for (int i = 0; i < 4; ++i) (void)pool.allocate(kHalf - 4096, 8);
    (void)pool.allocate(4096, 8);
    const auto blocks = memory.blocks();
    void* const large = pool.allocate(kLarge, 64);
    CHECK(memory.blocks() == blocks);
    if (advance) (void)pool.allocate(kHalf - 4096, 8);
    pool.deallocate(large, kLarge, 64);
    CHECK(memory.blocks() == blocks + advance);
    (void)pool.allocate(8, 8);
    pool.release();
    CHECK(memory.blocks() == 0);
  }
}

void run() {
  a_small_tree_shares_one_block_after_a_large_tree();
  a_growing_document_reuses_its_blocks();
  a_request_past_the_address_space_is_refused();
  an_outgrown_run_gives_its_buffer_back();
  a_large_request_inside_a_block_stays_in_it();
}

}  // namespace block_arena

int main() {
  const auto run = [](const char* section, void (*test)()) {
    // Keep the current section visible even if CTest terminates the process.
    std::fprintf(stderr, "syntax_tree: %s\n", section);
    test();
  };
  run("ast_builder", ast_builder::run);
  run("ast_node", ast_node::run);
  run("ast_reflection", ast_reflection::run);
  run("convert", convert::run);
  run("cst", cst::run);
  run("node_on_its_own", node_on_its_own::run);
  run("cst_node", cst_node::run);
  run("cst_utils", cst_utils::run);
  run("reference_resolution", reference_resolution::run);
  run("block_arena", block_arena::run);
  return cursiv::test::report("syntax_tree_test");
}
