// The AST tables through the erased reflection, then the reducer: one case
// per member form, its structural errors, and its two shapes of its own.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "aball/generated/All/Module.hpp"
#include "aball/generated/All/Table.hpp"
#include "abbare/generated/G/Module.hpp"
#include "core/syntax-tree/AstBuilderGrammars.hpp"
#include "core/syntax-tree/ConvertGrammars.hpp"
#include "core/syntax-tree/DualGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/engine/ast/Actions.hpp"
#include "cursiv/engine/parser/Language.hpp"
#include "cursiv/grammar/Conversion.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/GrammarUtils.hpp"
#include "cursiv/grammar/PayloadOf.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/AstWalk.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/DefaultAstReflection.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ParseResultBuilder.hpp"
#include "cursiv/utils/typelist.hpp"
#include "cursiv/workspace/Document.hpp"
#include "duallr/generated/D2/Module.hpp"
#include "support/Throws.hpp"
#include "support/World.hpp"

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
  CHECK(static_cast<bool>(r));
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
  CHECK(static_cast<bool>(r) && r.diagnostics.empty());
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

struct Sides : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> left;
  vector<string_view> right;
};
template <auto Side>
using SideWrite = cursiv::engine::Row<cursiv::engine::WriteKind::append, Sides,
                                      cursiv::detail::field_tag<Side>, void,
                                      cursiv::detail::text_payload<void>>;
struct SidesWrites {
  using rows =
      cursiv::TypeList<std::type_identity<Sides>, SideWrite<&Sides::left>,
                       SideWrite<&Sides::right>>;
};

// Lists that take turns in one node each have short runs of values.
void lists_that_take_turns_stop_together() {
  using namespace cursiv;
  using namespace cursiv::engine;
  static CancellationTokenSource stop;
  static std::size_t written;
  constexpr auto count = 2 * AstBuilder::kStopRecords;
  Cst tree;
  tree.reset(std::string(count, 'x'));
  {
    CstBuilder tape(tree);
    tape.stream().reserveRecords(count + 1);
    for (NodeId i = 0; i < count; ++i) tape.stream().leaf(i, i + 1, i % 2);
    tape.stream().close(0, count, count + 1, 2);
    tape.finish(count, true);
  }
  const AstRecord fill{
      [](AstBuilder& b, NodeId id, const CstNode& n, Pending* top,
         DeferredWrite) {
        Pending* const first = AstBuilder::inside(id, n, top);
        auto* const sides = b.out.createNode<Sides>(id);
        stop.request_stop();
        CHECK(support::throws<OperationCancelled>(
            [&] { fill_class<SidesWrites, 0, 1, 2>(b, sides, first, top); }));
        written = sides->left.size() + sides->right.size();
        return first;
      },
      {}};
  const DeferredWrite deferred[] = {{1, 0}, {2, 1}};
  AstTables tables{};
  tables.meta = tab::generated::All::kAst.meta;
  tables.writeCount = 2;
  tables.elementCount = tables.recordCount = 3;
  tables.deferred = deferred;
  tables.records = &fill;
  CHECK(support::throws<OperationCancelled>([&] {
    (void)AstBuilder::build(tables, std::move(tree), stop.get_token());
  }));
  CHECK(written == AstBuilder::kStopRecords);
}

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
  const AstRecord fill{[](AstBuilder& b, NodeId id, const CstNode& n,
                          Pending* top, DeferredWrite) {
                         Pending* const first = AstBuilder::inside(id, n, top);
                         fill_class<CancelledWrites, 0>(
                             b, b.out.createNode<Doc>(id), first, top);
                         return first;
                       },
                       {}};
  const AstRecord gather{[](AstBuilder& b, NodeId id, const CstNode&,
                            Pending* top, DeferredWrite) {
                           std::span<const std::string_view> parts;
                           (void)b.parts(id, parts);
                           return top;
                         },
                         {}};
  const AstRecord wrap{
      [](AstBuilder& b, NodeId id, const CstNode& n, Pending* top,
         DeferredWrite) {
        top = b.push(
            top, {id, kNoAction, detail::kNoIndex, b.out.createNode<Doc>(id)});
        (void)b.wrapped(AstBuilder::inside(id, n, top), top, id);
        CHECK(false);
        return top;
      },
      {}};
  const AstRecord fold{[](AstBuilder& b, NodeId id, const CstNode&,
                          Pending* top, DeferredWrite) {
                         visit();
                         (void)b.folds(id);
                         CHECK(false);
                         return top;
                       },
                       {}};
  const AstWrite write = [](AstBuilder&, AstNode*, const Pending&,
                            const Pending*) { visit(); };
  const AstText convert[] = {
      {[](AstBuilder&, NodeId, std::span<const std::string_view>,
          std::string_view& out) {
        visit();
        out = "x";
        return true;
      }}};
  const AstText* block = convert;
  const DeferredWrite deferred{0, 0};
  const ElementFacts word{.folds = true, .doc = {}};
  const std::uint16_t row = 0;
  const GrammarFacts grammar{
      .elements = &word, .elementOf = &row, .elementCount = 1, .words = {}};
  AstTables tables{};
  tables.grammar = &grammar;
  tables.meta = tab::generated::All::kAst.meta;
  tables.writeCount = 1;
  tables.elementCount = tables.recordCount = 2;
  tables.deferred = &deferred;
  tables.write = write;
  tables.texts.blocks = &block;
  for (const auto root : {fill, gather, wrap, fold}) {
    Cst tree;
    tree.reset(source);
    {
      CstBuilder tape(tree);
      tape.stream().reserveRecords(count + 1);
      for (NodeId i = 0; i < count; ++i) tape.stream().leaf(i, i + 1, 0);
      tape.stream().close(0, count, count + 1, 1);
      tape.finish(count, true);
    }
    tables.records = &root;
    stop = CancellationTokenSource{};
    calls = 0;
    CHECK(support::throws<OperationCancelled>([&] {
      (void)AstBuilder::build(tables, std::move(tree), stop.get_token());
    }));
    CHECK(calls > 0 && calls < count);
  }
}

void structural_errors() {
  // A tree that never parsed: nothing to materialise.
  cursiv::Cst empty;
  cursiv::ParseResult none = cursiv::engine::AstBuilder::build(
      tab::generated::All::kAst, std::move(empty), cursiv::kNoCancel);
  CHECK(!none);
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
      b.stream().reserveRecords(1);
      b.stream().leaf(0, 3, 0);
      b.finish(5000000, true);
    }
    CHECK(!cst.hasEntry());
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(!r);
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
      b.stream().reserveRecords(1);
      b.stream().leaf(0, 3, 0);
      b.noteRepair(cursiv::DiagnosticKind::Deleted, cursiv::kNoElement, 0, 3);
      b.finish(cursiv::kNoNode, false);
    }
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(!r);
    CHECK(r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted);
  }
  // (2) In range and unreducible. A single hidden leaf as the root: the scan
  // skips it, nothing is pushed, and the result is the empty stack -- which is
  // `nullptr` and a diagnostic, and not whatever the allocator left there.
  {
    cursiv::Cst cst;
    cst.reset("doc item a");
    {
      cursiv::CstBuilder b(cst);
      b.stream().reserveRecords(1);
      b.stream().hidden(0, 3, 0);
      b.finish(0, true);
    }
    CHECK(cst.hasEntry());
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(r.value == nullptr);
    CHECK(r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::ConversionError);
  }
  // (3) The root exists, but its extent underflows or reaches before the tape.
  for (const cursiv::NodeCount extent : {0u, 2u, 0xffffffffu}) {
    cursiv::Cst cst;
    cst.reset("doc item a");
    {
      cursiv::CstBuilder b(cst);
      b.stream().reserveRecords(1);
      b.stream().close(0, 3, extent, 0);
      b.finish(0, true);
    }
    CHECK(cst.hasEntry());
    cursiv::ParseResult r = cursiv::engine::AstBuilder::build(
        tables, std::move(cst), cursiv::kNoCancel);
    CHECK(r.value == nullptr);
    CHECK(r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::ConversionError);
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
  CHECK(static_cast<bool>(r));
}

void assigning_again_keeps_one_reference_site() {
  support::World<> world;
  auto& language = support::add_language<cursiv::CoreServices>(
      world.shared, {"all", {".all"}, {}}, tab::generated::All::createParser(),
      tab::generated::All::createAstReflection());
  constexpr std::string_view kText = "$rebind aa cc ee ff";
  cursiv::Document document(cursiv::TextDocument::create(
      "file:///a.all", "all", 0, std::string(kText)));
  document.language = &language;
  auto r = engine().parse(kText, cursiv::kNoCancel);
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
  r.references->document = &document;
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
// documents: a payload reads through either.
namespace wrapped {

struct Fence {};
using Plus = std::remove_cvref_t<decltype(cursiv::GrammarSpec::lit<"+">)>;
template <class E>
using payload = typename cursiv::detail::payload_of<E>::type;
static_assert(
    std::is_same_v<payload<cursiv::detail::Mark<Fence, Plus>>, payload<Plus>>);
static_assert(
    std::is_same_v<payload<cursiv::detail::Doc<Plus, "plus">>, payload<Plus>>);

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
  const cursiv::Parser& engine = ::engine();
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
  const cursiv::Parser& engine = ::engine();
  cursiv::ParseResult rn = engine.parse("$annot 42", cursiv::kNoCancel);
  auto* const n = rn.valueAs<Val>();
  CHECK(static_cast<bool>(rn) && rn.diagnostics.empty());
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
  CHECK(static_cast<bool>(r));
  CHECK(v != nullptr && std::holds_alternative<std::int32_t>(v->n));
  CHECK(v != nullptr && std::get<std::int32_t>(v->n) == 42);
}

}  // namespace annot2

// An override replacing only a body keeps the base's converter, as type
// deduction does.
namespace over {

using N = tdual::N;
using Base = tdual::G;
using DerivedHex =
    typename cursiv::detail::Normalize<tdual::D2>::template rule<Base::HEX>;

// The chain answers the base's converter, and with it the base's type.
static_assert(std::is_same_v<cursiv::detail::converter_rule_t<DerivedHex>,
                             Base::HEX::slot>);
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

// An override that names a target type replaces its base's converter: that
// type's own conversion reads the text.
using DecimalHex =
    typename cursiv::detail::Normalize<tdual::D2>::template rule<Base::DEC>;
static_assert(
    std::is_same_v<cursiv::detail::rule_type_t<DecimalHex>, std::uint64_t>);
static_assert(std::is_same_v<cursiv::detail::converter_rule_t<DecimalHex>,
                             cursiv::default_converter<std::uint64_t>>);

// An override that restates only the body keeps the converter of the rule it
// overrode -- the middle grammar's, not the base's.
using ChainHex =
    typename cursiv::detail::Normalize<tdual::D2>::template rule<Base::TEN>;
static_assert(
    std::is_same_v<cursiv::detail::rule_type_t<ChainHex>, std::uint32_t>);
static_assert(std::is_same_v<cursiv::detail::converter_rule_t<ChainHex>,
                             cursiv::detail::text_conv<tdual::D1::tens_conv>>);

// The numbers a converter gives fit the member, or the write does not compile.
template <class Member, class Given, class Rule = void>
inline constexpr bool kHolds =
    cursiv::engine::holds_value<Member, Given, Rule>();
static_assert(kHolds<std::int64_t, std::int32_t>);
static_assert(kHolds<std::int16_t, std::uint8_t>);
static_assert(kHolds<double, std::int64_t> && kHolds<float, double>);
static_assert(!kHolds<std::string, double> && kHolds<std::string, char>);
static_assert(kHolds<std::string, std::string_view>);
static_assert(!kHolds<std::int32_t, std::int64_t>);
static_assert(!kHolds<std::uint64_t, std::int8_t>);
static_assert(!kHolds<std::int64_t, std::uint64_t>);
static_assert(!kHolds<std::int64_t, double> && !kHolds<bool, int>);
enum class Small : std::uint8_t {};
static_assert(kHolds<Small, Small> && !kHolds<Small, int>);
// The rule of a choice between constants is asked each of them.
struct Constants : cursiv::GrammarSpec {
  template <auto V>
  struct Given : rule<as<0>(kw<"a">) | as<V>(kw<"b">)> {};
  template <auto V>
  struct One : rule<as<V>(kw<"a">)> {};
};
static_assert(kHolds<std::uint8_t, int, Constants::Given<255>>);
static_assert(!kHolds<std::uint8_t, int, Constants::Given<256>>);
static_assert(!kHolds<std::uint32_t, int, Constants::Given<-1>>);
static_assert(kHolds<Small, int, Constants::Given<255>>);
enum class Wide : int { small = 3, big = 300 };
static_assert(kHolds<std::uint8_t, Wide, Constants::One<Wide::small>>);
static_assert(!kHolds<std::uint8_t, Wide, Constants::One<Wide::big>>);
static_assert(kHolds<std::int32_t, double, Constants::One<1.0>>);
static_assert(!kHolds<std::int32_t, double, Constants::One<1.5>>);

void an_override_keeps_a_converter_unless_it_names_a_type(
    const cursiv::Parser& parser) {
  const auto value = [&](std::string_view text) {
    const cursiv::ParseResult r = cursiv::test::expectCleanParse(parser, text);
    const N* const n = r.valueAs<N>();
    return n != nullptr ? n->n : 0;
  };
  CHECK(value("0X1f") == 4000);    // the converter inherited from the base
  CHECK(value("dec 10") == 10);    // the conversion of the type it names
  CHECK(value("ten 0Y1f") == 40);  // the converter of the middle grammar
}

}  // namespace over

// A create keeps the writes made before it in the sequence: the node it makes
// holds them.
namespace precreate {

void a_create_keeps_the_writes_before_it(const cursiv::Parser& parser) {
  cursiv::ParseResult r = cursiv::test::expectCleanParse(parser, "fn run ()");
  const auto* f = r.valueAs<tdual::Function>();
  CHECK(f != nullptr && f->name == "run");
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
  const cursiv::Parser& engine = ::engine();
  cursiv::ParseResult ra = engine.parse("@ax", cursiv::kNoCancel);
  auto* const ha = ra.valueAs<H>();
  CHECK(static_cast<bool>(ra));
  CHECK(ha != nullptr && std::holds_alternative<A*>(ha->v));
  CHECK(ha != nullptr && std::get<A*>(ha->v)->a == "ax");

  // The second alternative -- the one a head-only target cannot find.
  cursiv::ParseResult rb = engine.parse("#by", cursiv::kNoCancel);
  auto* const hb = rb.valueAs<H>();
  CHECK(static_cast<bool>(rb));
  CHECK(hb != nullptr && std::holds_alternative<B*>(hb->v));
  CHECK(hb != nullptr && std::get<B*>(hb->v)->b == "by");
  CHECK(hb != nullptr && std::get<B*>(hb->v)->parent == hb);
}

// A node held in a variant is a child the reflection visits.
void the_variant_child_is_visited() {
  const cursiv::Parser& engine = ::engine();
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

// A walk reads what a node contains, a parent first; a walk up finds the
// nearest node of a class, the node itself first.
void a_walk_reads_what_a_node_contains() {
  cursiv::ParseResult r =
      engine().parse("$nest pub a . b !!", cursiv::kNoCancel);
  N* const outer = r.valueAs<N>();
  CHECK(outer != nullptr && outer->child != nullptr);
  if (outer == nullptr || outer->child == nullptr) return;
  std::vector<const cursiv::AstNode*> all;
  cursiv::visitAllContents(
      refl(), *outer, [&](cursiv::AstNode& node) { all.push_back(&node); });
  CHECK((all == std::vector<const cursiv::AstNode*>{outer->child,
                                                    outer->child->child}));
  std::vector<const cursiv::AstNode*> direct;
  cursiv::visitContents(
      refl(), *outer, [&](cursiv::AstNode& node) { direct.push_back(&node); });
  CHECK((direct == std::vector<const cursiv::AstNode*>{outer->child}));
  CHECK(cursiv::containerOfType<N>(outer->child) == outer->child);
  CHECK(cursiv::containerOfType<tab::climb::Bin>(outer) == nullptr);
  CHECK(cursiv::containerOfType<N>(nullptr) == nullptr);
}

// Siblings come in member order, and pruning one keeps the next.
void a_walk_visits_siblings_in_member_order() {
  using tab::climb::Bin;
  const cursiv::ParseResult r =
      engine().parse("$climb 1*2+3", cursiv::kNoCancel);
  const auto* const sum = r.valueAs<Bin>();
  const auto* const product =
      sum != nullptr ? cursiv::ast_cast<Bin>(sum->left) : nullptr;
  CHECK(product != nullptr);
  if (product == nullptr) return;
  std::vector<const cursiv::AstNode*> seen;
  cursiv::visitAllContents(
      refl(), *sum, [&](cursiv::AstNode& node) { seen.push_back(&node); });
  CHECK((seen == std::vector<const cursiv::AstNode*>{
                     product, product->left, product->right, sum->right}));
  seen.clear();
  cursiv::visitAllContents(refl(), *sum, [&](cursiv::AstNode& node) {
    seen.push_back(&node);
    return &node == product ? cursiv::AstWalk::Prune : cursiv::AstWalk::Enter;
  });
  CHECK((seen == std::vector<const cursiv::AstNode*>{product, sum->right}));
  CHECK(cursiv::containerOfType<Bin>(product->left) == product);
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
  CHECK(static_cast<bool>(r));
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
  CHECK(doc->held != nullptr);
  if (doc->held == nullptr) return;
  CHECK(doc->held->name == want);
  CHECK(doc->held->type->name == "L");
  CHECK(doc->held->parent == doc);
  CHECK(r.diagnostics.empty());
}

void a_rule_adopts_the_node_a_region_built() {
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
      cursiv::test::expectCleanParse(engine(), "$text abc 'xy' 42 HELLO");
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
    const auto parsed = cursiv::test::expectCleanParse(engine(), source);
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
  const auto& refl = ::refl();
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
  const cursiv::DefaultAstReflection& refl = ::refl();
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
  CHECK(static_cast<bool>(r) && r.diagnostics.empty());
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

int main() {
  cursiv::test::countExpectations();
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
  wiring::lists_that_take_turns_stop_together();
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
  over::an_override_keeps_a_converter_unless_it_names_a_type(dual);
  precreate::a_create_keeps_the_writes_before_it(dual);
  nodealt::both_node_alternatives_build();
  nodealt::the_variant_child_is_visited();
  region::adopts_and_wraps();
  nest::nest_chain();
  nest::a_walk_reads_what_a_node_contains();
  nest::a_walk_visits_siblings_in_member_order();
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
  held::a_rule_adopts_the_node_a_region_built();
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
  return cursiv::test::report("AstBuilder_test");
}
