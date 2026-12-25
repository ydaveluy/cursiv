// Navigation over a multi reference: a declaration one targets stands
// for its whole overload set -- in the answer under the caret, and in the
// rows find-references emits.

#include "cursiv/references/DefaultReferences.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "core/references/NarrowedSiteGrammar.hpp"
#include "core/references/SharedRecordGrammar.hpp"
#include "cursiv/AstAssertions.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectedFindReferences.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/references/Linker.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "languages/multiref/MultiRefGrammar.hpp"
#include "multiref/generated/MultiG/Module.hpp"
#include "narrowedsite/generated/NarrowedSite/Module.hpp"
#include "sharedrecord/generated/SharedRecord/Module.hpp"
#include "support/CountingReferences.hpp"
#include "support/Sites.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/references/WorkspaceScopeProvider.hpp"

namespace {

using support::CountingReferences;
using support::site;

namespace ct = cursiv::test;

// With LSP services too: the editor gets the same answer about a group.
struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* mref = &support::add_language<cursiv::LspServices>(
      shared, {"multiref", {".mref"}, {}},
      fmulti::generated::MultiG::createParser(),
      fmulti::generated::MultiG::createAstReflection());

  cursiv::Document* built(std::string text) const {
    return support::built(shared, "file:///q.mref", std::move(text));
  }

  [[nodiscard]] cursiv::Declaration declarations(
      const cursiv::Document& document, cursiv::TextOffset offset) const {
    return mref->references->findDeclarations(document, offset,
                                              cursiv::kNoCancel);
  }
};

fmulti::ast::Pick& pick(const cursiv::Document& document) {
  return *document.parseResult.valueAs<fmulti::ast::Model>()->query->pick;
}

void reading_a_multi_reference_before_scopes_keeps_it_pending() {
  const World world;
  bool pending = false;
  const support::Listening early(
      *world.shared.documentBuilder,
      {.documentPhase = [&](cursiv::Document& document,
                            cursiv::DocumentState state) {
        if (state == cursiv::DocumentState::IndexedContent)
          pending = pick(document).name.empty() && !document.hasLinkingErrors();
      }});
  const auto* const document = world.built("SELECT t FROM t, t");
  CHECK(pending);
  CHECK(pick(*document).name.size() == 2);
  CHECK(document->diagnostics.empty());
}

void navigation_uses_the_documents_language_id() {
  World world;
  auto document = world.shared.documentFactory->fromTextDocument(
      cursiv::TextDocument::create("file:///without-extension", "multiref", 1,
                                   "SELECT t FROM t, t"),
      cursiv::kNoCancel);
  world.shared.documents->addDocument(document);
  cursiv::Document* const set[] = {document.get()};
  world.shared.documentBuilder->build(set, cursiv::kNoCancel);
  const auto declaration = world.declarations(*document, 14);
  CHECK(declaration.targets.size() == 2);
  if (declaration.targets.size() != 2) return;
  const auto references = world.mref->references->findReferences(
      {declaration.targets.data(), 1}, {.includeDeclaration = true},
      cursiv::kNoCancel);
  CHECK(references.size() == 3);
  CHECK(references[1].sourceBegin == 14 && references[1].sourceEnd == 15);
  CHECK(references[2].sourceBegin == 17 && references[2].sourceEnd == 18);
}

// One more site of the document's `Pick::name`, over `span`, and unlinks the
// document so that the next link reads both.
void add_site(const World& world, cursiv::Document& document,
              fmulti::ast::Pick& owner, cursiv::TextRange span,
              std::string_view text) {
  world.mref->linker->unlink(document);
  auto& references = *document.parseResult.references;
  owner.parent = pick(document).parent;
  owner.type = pick(document).type;
  auto& site = cursiv::detail::RefAccess::of(owner.name);
  cursiv::detail::RefAccess::bind(owner.name, span, text);
  site.resolver = &references;
  site.handle = static_cast<std::uint32_t>(references.handles.size());
  cursiv::detail::RefHandle handle = references.handles.front();
  handle.owner = &owner;
  references.handles.push_back(handle);
}

// A multi reference is told apart by the whole span of its name: another one
// that starts at the same offset adds none of its targets to the group.
void a_group_is_its_own_sites_targets() {
  fmulti::ast::Pick wider;
  const World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  add_site(world, *document, wider, {7, 11}, "t");
  world.mref->linker->link(*document, cursiv::kNoCancel);
  const auto& site = cursiv::detail::RefAccess::of(wider.name);
  CHECK(site.load() == cursiv::RefState::Resolved);
  site.items().push_back({document->parseResult.value, 0});
  const auto declaration = world.declarations(*document, 14);
  CHECK(declaration.targets.size() == 2);
  CHECK(std::ranges::find(declaration.targets, document->parseResult.value) ==
        declaration.targets.end());
}

// The narrowest name under the caret keeps it, even one that resolved to
// nothing: the target of the name around it is not offered.
void a_failed_name_inside_a_resolved_one_keeps_the_caret() {
  fmulti::ast::Pick inner;
  const World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  add_site(world, *document, inner, {3, 6}, "absent");
  cursiv::detail::RefAccess::of(pick(*document).name).span = {0, 10};
  world.mref->linker->link(*document, cursiv::kNoCancel);
  CHECK(pick(*document).name.size() == 2);
  const auto declaration = world.declarations(*document, 4);
  CHECK(declaration.targets.empty());
  CHECK(declaration.span.begin == 3 && declaration.span.end == 6);

  const auto diagnostics = world.mref->documentValidator->validateDocument(
      *document, cursiv::kNoCancel);
  CHECK(diagnostics.size() == 1);
  if (diagnostics.empty()) return;
  const auto& diagnostic = diagnostics.front();
  const auto* property = diagnostic.dataField(cursiv::kLinkingProperty);
  CHECK(property && property->string() == "name");
  const auto* container = diagnostic.dataField(cursiv::kLinkingContainerType);
  CHECK(container && container->string() == "Pick");
}

void navigation_resolves_a_reference_at_computed_scopes() {
  struct CancellingScope final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    cursiv::CancellationTokenSource* source = nullptr;
    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo& context,
        std::string_view name) const override {
      const auto* found = DefaultScopeProvider::getScopeEntry(context, name);
      if (source != nullptr) source->request_stop();
      return found;
    }
  };
  const support::CoreWorkspace world;
  auto scope = std::make_unique<CancellingScope>(*world.ws);
  auto* const customScope = scope.get();
  world.ws->scopeProvider = std::move(scope);
  const std::string text = "datatype T entity E { f : T g : T }";
  cursiv::Document* const document = world.add("file:///lazy.ws", text);

  // The build stops once the scopes are computed.
  cursiv::CancellationTokenSource buildCancellation;
  {
    const support::Listening cut(
        *world.shared.documentBuilder,
        {.documentPhase = [&](cursiv::Document&, cursiv::DocumentState state) {
          if (state == cursiv::DocumentState::ComputedScopes)
            buildCancellation.request_stop();
        }});
    cursiv::Document* const set[] = {document};
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      world.shared.documentBuilder->build(set, buildCancellation.get_token());
    }));
  }
  CHECK(document->state.load() == cursiv::DocumentState::ComputedScopes);

  const auto offset = static_cast<cursiv::TextOffset>(text.find("T g"));
  cursiv::CancellationTokenSource lookupCancellation;
  customScope->source = &lookupCancellation;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.ws->references->findDeclarations(
        *document, offset, lookupCancellation.get_token());
  }));
  customScope->source = nullptr;
  const auto found = world.ws->references->findDeclarations(*document, offset,
                                                            cursiv::kNoCancel);
  CHECK(found.targets.size() == 1);
  CHECK(found.span.begin == offset && found.span.end == offset + 1);
}

void cancelled_visits_stop_even_without_a_target() {
  const World world;
  const auto& refs = *world.built("SELECT x FROM t")->parseResult.references;
  CHECK(refs.anyUnresolved());
  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  const auto ignore = [](const auto&...) {};
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { refs.visitResolved(refs.handles, stop.get_token(), ignore); }));
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { refs.visitUnresolved(stop.get_token(), ignore); }));
}

void unlinking_during_a_visit_drops_the_remaining_targets() {
  const World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  auto& refs = *document->parseResult.references;
  unsigned visited = 0;
  refs.visitResolved(refs.handles, cursiv::kNoCancel,
                     [&](auto, auto, const cursiv::AstNode&, bool) {
                       ++visited;
                       world.mref->linker->unlink(*document);
                     });
  CHECK(visited == 1);
}

// A written column can refer to both table items at once.
void a_declaration_stands_for_its_group() {
  const World world;
  cursiv::Document* const document = world.built("SELECT t FROM t, t");
  //                                          0123456789012345678

  // Caret on the first table item's name: the answer is the whole group,
  // whichever member the caret sat on.
  const cursiv::Declaration found = world.declarations(*document, 14);
  CHECK(found.targets.size() == 2);
  if (found.targets.size() != 2) return;

  // find-references from one member: the group's two declarations and the
  // one written site, in reading order.
  const std::vector<cursiv::ReferenceDescription> rows =
      world.mref->references->findReferences({found.targets.data(), 1},
                                             {.includeDeclaration = true},
                                             cursiv::kNoCancel);
  CHECK(rows.size() == 3);
  if (rows.size() != 3) return;
  CHECK(rows[0].sourceBegin == 7 && rows[0].multiReference);
  CHECK(rows[1].sourceBegin == 14 &&
        rows[1].sourceDocumentId == rows[1].targetDocumentId);
  CHECK(rows[2].sourceBegin == 17 &&
        rows[2].sourceDocumentId == rows[2].targetDocumentId);

  // ...and the editor is answered those same three sites, from that caret.
  ct::expectFindReferences(*world.mref,
                           {.text = "SELECT <|t|> FROM <|><|t|>, <|t|>",
                            .includeDeclaration = true});
}

// Without the declarations, only the written site remains -- the group adds
// rows to `includeDeclaration`, never to the plain question.
void the_group_does_not_leak_into_plain_references() {
  const World world;
  // The caret sits on a table item, and the answer is the written name alone.
  ct::expectFindReferences(*world.mref, {.text = "SELECT <|t|> FROM <|>t, t",
                                         .includeDeclaration = false});
}

// Two documents submitted together take the builder's real pool path
// (`DefaultDocumentBuilder`'s `parallelFor`), not the single-document case
// every other test here takes: each keeps its own group.
void two_documents_built_together_keep_their_own_group() {
  const World world;
  const auto documents = support::built(
      world.shared, {{"file:///a.mref", "SELECT t FROM t, t"},
                     {"file:///b.mref", "SELECT u FROM u, u, u"}});
  CHECK(world.declarations(*documents[0], 14).targets.size() == 2);
  CHECK(world.declarations(*documents[1], 14).targets.size() == 3);
}

// A site every target of a multi reference reaches is one row: the first
// target's, however many share it.
void a_shared_site_keeps_the_first_target_s_row() {
  const World world;
  std::string text = "SELECT t FROM t";
  for (int i = 0; i < 39; ++i) text += ", t";
  cursiv::Document* const document = world.built(std::move(text));
  const cursiv::Declaration found = world.declarations(*document, 7);
  CHECK(found.targets.size() == 40);
  if (found.targets.size() != 40) return;
  const std::vector<cursiv::ReferenceDescription> rows =
      world.mref->references->findReferences(found.targets, {},
                                             cursiv::kNoCancel);
  CHECK(rows.size() == 1);
  if (rows.size() != 1) return;
  CHECK(rows[0].sourceBegin == 7);
  CHECK(rows[0].targetSymbolId == found.targets.front()->cstNodeId);
}

// Every member of a wide group asks for its declarations: each site is one
// row, in reading order, and a declaration's row names its own member.
void a_wide_group_draws_each_declaration_once() {
  constexpr std::size_t kMembers = 200;
  const World world;
  std::string text = "SELECT t FROM t";
  for (std::size_t i = 1; i < kMembers; ++i) text += ", t";
  cursiv::Document* const document = world.built(std::move(text));
  const cursiv::Declaration found = world.declarations(*document, 7);
  CHECK(found.targets.size() == kMembers);
  if (found.targets.size() != kMembers) return;
  const CountingReferences references(*world.mref);
  const auto rows = references.findReferences(
      found.targets, {.includeDeclaration = true}, cursiv::kNoCancel);
  CHECK(references.nodes == 1 && references.sites == 1);
  CHECK(rows.size() == kMembers + 1);
  if (rows.size() != kMembers + 1) return;
  CHECK(rows[0].sourceBegin == 7 && rows[0].multiReference);
  CHECK(rows[0].targetSymbolId == found.targets.front()->cstNodeId);
  for (std::size_t i = 1; i < rows.size(); ++i) {
    CHECK(rows[i - 1].sourceBegin < rows[i].sourceBegin);
    CHECK(rows[i].targetSymbolId == found.targets[i - 1]->cstNodeId);
  }
}

// The FROM items of every document, or of the one `only` names, are exported:
// a multi reference elsewhere sees them.
struct ExportItems final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;
  std::string_view only;

  std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    std::vector<cursiv::AstNodeDescription> exported;
    const auto* model = document.parseResult.valueAs<fmulti::ast::Model>();
    if (model == nullptr || model->query == nullptr ||
        (!only.empty() && document.uri != only))
      return exported;
    for (auto* item : model->query->items) {
      cursiv::throwIfCancelled(token);
      addExportedSymbol(*item, exported, document);
    }
    return exported;
  }
};

// A group whose members sit at the same offset of identical documents: its
// declarations are drawn once, not once for each member.
void a_group_over_identical_documents_is_drawn_once() {
  constexpr std::size_t kMembers = 2000;
  const World world;
  world.mref->scopeComputation = std::make_unique<ExportItems>(*world.mref);
  std::vector<std::pair<std::string, std::string>> sources{
      {"file:///consumer.mref", "SELECT t FROM u"}};
  for (std::size_t i = 0; i < kMembers; ++i)
    sources.emplace_back("file:///t" + std::to_string(i) + ".mref",
                         "SELECT x FROM t");
  const auto documents = support::built(world.shared, std::move(sources));
  const cursiv::Declaration found = world.declarations(*documents.front(), 7);
  CHECK(found.targets.size() == kMembers);
  const CountingReferences references(*world.mref);
  const auto rows = references.findReferences(
      found.targets, {.includeDeclaration = true}, cursiv::kNoCancel);
  CHECK(references.nodes == 1 && references.sites == 1);
  CHECK(rows.size() == kMembers + 1);
}

// Asking for many targets at once answers what asking each alone gives, row
// for row, each site once: over groups that overlap, under a document filter,
// and when a language splits the groups.
void many_targets_answer_as_each_target_alone() {
  struct Split final : cursiv::DefaultReferences {
    using DefaultReferences::DefaultReferences;
    std::vector<const cursiv::AstNode*> getSelfNodes(
        const cursiv::AstNode& node,
        const cursiv::CancellationToken&) const override {
      return {&node};
    }
  };
  World world;
  auto exports = std::make_unique<ExportItems>(*world.mref);
  exports->only = "file:///e.mref";
  world.mref->scopeComputation = std::move(exports);
  // `a` and `b` see their own `t` and `e`'s: `e`'s items belong to `a`'s
  // group, which reaches past what `b` names.
  const auto set =
      support::built(world.shared, {{"file:///a.mref", "SELECT t FROM t"},
                                    {"file:///b.mref", "SELECT t FROM t, t"},
                                    {"file:///e.mref", "SELECT x FROM t, t"}});
  const cursiv::Document& b = *set[1];

  const cursiv::DefaultReferences plain(*world.mref);
  // Only another file names these declarations as members of a group.
  const cursiv::AstNode* exported = ct::findNode<fmulti::ast::Item>(*set[2]);
  const auto declarations = plain.findReferences(
      {&exported, 1}, {.includeDeclaration = true, .documentId = set[2]->id},
      cursiv::kNoCancel);
  CHECK(declarations.size() == 2);
  CHECK(plain
            .findReferences({&exported, 1}, {.documentId = set[2]->id},
                            cursiv::kNoCancel)
            .empty());
  const Split split(*world.mref);
  using Options = cursiv::FindReferencesOptions;
  const Options asks[] = {{.includeDeclaration = true},
                          {.includeDeclaration = true, .documentId = b.id},
                          {}};
  const auto site = [](const cursiv::ReferenceDescription& row) {
    return std::tuple{row.sourceDocumentId, row.sourceBegin, row.sourceEnd};
  };
  const cursiv::References* const kinds[] = {&plain, &split};
  for (const cursiv::References* const references : kinds)
    for (const cursiv::Document* const at : {set[0], set[1]})
      for (const Options& ask : asks) {
        const std::vector<const cursiv::AstNode*> targets =
            world.declarations(*at, 7).targets;
        CHECK(targets.size() == (at == set[0] ? 3U : 4U));
        std::vector<cursiv::ReferenceDescription> alone;
        for (const cursiv::AstNode* const target : targets) {
          const auto rows =
              references->findReferences({&target, 1}, ask, cursiv::kNoCancel);
          alone.insert(alone.end(), rows.begin(), rows.end());
        }
        std::ranges::stable_sort(alone, {}, site);
        const auto repeats = std::ranges::unique(alone, {}, site);
        alone.erase(repeats.begin(), repeats.end());
        CHECK(references->findReferences(targets, ask, cursiv::kNoCancel) ==
              alone);
      }
  const std::vector<cursiv::ReferenceDescription> fromB = plain.findReferences(
      world.declarations(b, 7).targets, asks[0], cursiv::kNoCancel);
  CHECK(fromB.size() == 7 && fromB.front().sourceDocumentId == set[0]->id);
}

void a_multi_reference_tracks_new_global_candidates(bool ignoreCase) {
  World world;
  world.mref->scopeComputation = std::make_unique<ExportItems>(*world.mref);
  if (ignoreCase)
    world.mref->scopeProvider =
        std::make_unique<ws::WorkspaceScopeProvider>(*world.mref);

  constexpr std::string_view kA = "file:///a.mref";
  constexpr std::string_view kB = "file:///b.mref";
  constexpr std::string_view kC = "file:///c.mref";
  constexpr std::string_view kZ = "file:///z.mref";
  const auto buildExport = [&](std::string_view uri, const std::string& name) {
    return support::built(world.shared, uri, "SELECT " + name + " FROM " + name)
        ->id;
  };

  (void)buildExport(kB, "Shared");
  const auto* const consumer = support::built(
      world.shared, kC,
      ignoreCase ? "SELECT sHaReD FROM Local" : "SELECT Shared FROM Local");
  const auto* root = consumer->parseResult.value;
  const auto revision = consumer->buildRevision;
  const auto expectTargets =
      [&](std::initializer_list<std::string_view> expected) {
        CHECK(consumer->parseResult.value == root);
        CHECK(consumer->buildRevision == revision);
        CHECK(consumer->state.load() == cursiv::DocumentState::Validated);
        CHECK(!consumer->hasLinkingErrors());
        const auto& reference = pick(*consumer).name;
        std::vector<std::string_view> actual;
        for (std::size_t i = 0; i < reference.size(); ++i) {
          const auto* target = reference.get(i);
          CHECK(target != nullptr && target->getDocument() != nullptr);
          if (target != nullptr && target->getDocument() != nullptr)
            actual.push_back(target->getDocument()->uri);
        }
        CHECK(actual == std::vector<std::string_view>(expected));
      };
  expectTargets({kB});

  const auto a = buildExport(kA, ignoreCase ? "SHARED" : "Shared");
  expectTargets({kA, kB});
  (void)buildExport(kZ, ignoreCase ? "shared" : "Shared");
  expectTargets({kA, kB, kZ});

  const std::string_view deleted[] = {kA};
  world.shared.documentBuilder->update({}, deleted, cursiv::kNoCancel);
  CHECK(!world.shared.documents->hasDocument(kA));
  expectTargets({kB, kZ});

  CHECK(buildExport(kA, ignoreCase ? "SHARED" : "Shared") == a);
  expectTargets({kA, kB, kZ});
}

// Throws on `Boom`; asked for `good`, first reads another document's multi
// reference, as a provider consulting another site may.
struct PeekingMultiProvider final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  using DefaultScopeProvider::visitScopeEntries;
  const fmulti::ast::Pick* other = nullptr;

  [[nodiscard]] bool visitScopeEntries(
      const cursiv::ReferenceInfo& context, std::string_view name,
      cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
      const override {
    if (name == "Boom") throw std::runtime_error("provider exploded");
    if (name == "good" && other != nullptr) (void)other->name.size();
    return cursiv::DefaultScopeProvider::visitScopeEntries(context, name,
                                                           visitor);
  }
};

// The exception stays on the multi reference whose provider threw, whichever
// document links first: the site that read it still resolves, and only the
// failed one is reported.
void a_throwing_provider_stays_on_its_multi_reference(bool failedFirst) {
  World world;
  // Inline, so the documents link in the order they are given.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  auto provider = std::make_unique<PeekingMultiProvider>(*world.mref);
  PeekingMultiProvider* const peeking = provider.get();
  world.mref->scopeProvider = std::move(provider);
  cursiv::Document* const good =
      world.add("file:///good.mref", "SELECT good FROM good");
  cursiv::Document* const bad =
      world.add("file:///bad.mref", "SELECT Boom FROM good");
  peeking->other = &pick(*bad);

  std::vector<cursiv::Document*> order{good, bad};
  if (failedFirst) std::ranges::reverse(order);
  world.shared.documentBuilder->build(order, cursiv::kNoCancel);

  CHECK(good->state.load() == cursiv::DocumentState::Validated);
  CHECK(pick(*good).name.resolve() == cursiv::RefState::Resolved);
  CHECK(pick(*good).name.size() == 1);
  CHECK(good->diagnostics.empty());
  CHECK(pick(*bad).name.resolve() == cursiv::RefState::ErrorThrown);
  CHECK(bad->diagnostics.size() == 1);
}

// Exports both nodes of the pair: a child is no top-level symbol until a
// language widens its exports, as this one does.
struct ExportPair final : cursiv::DefaultScopeComputation {
  using DefaultScopeComputation::DefaultScopeComputation;

  std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken&) const override {
    std::vector<cursiv::AstNodeDescription> exported;
    auto* const model = document.parseResult.valueAs<tsr::Model>();
    if (model == nullptr || model->pair == nullptr) return exported;
    addExportedSymbol(*model->pair, exported, document);
    if (model->pair->child != nullptr)
      addExportedSymbol(*model->pair->child, exported, document);
    return exported;
  }
};

struct RecordWorld : support::World<> {
  cursiv::CoreServices* srm = &support::add_language<cursiv::CoreServices>(
      shared, {"sharedrecord", {".srm"}, {}},
      tsr::generated::SharedRecord::createParser(),
      tsr::generated::SharedRecord::createAstReflection(),
      [](cursiv::CoreServices& language) {
        language.scopeComputation = std::make_unique<ExportPair>(language);
      });
};

void an_unresolved_reference_names_every_type_it_accepts() {
  const RecordWorld world;
  const cursiv::Document* const document =
      world.built("file:///absent.srm", "same;absent");
  CHECK(document->diagnostics.size() == 1);
  if (document->diagnostics.empty()) return;
  CHECK(document->diagnostics.front().message ==
        "Could not resolve reference to Outer or Inner named 'absent'.");
}

// `same;same`: an `Outer` and its `Inner` share one CST record and symbol,
// and are still two nodes. Find-references lists their one declaration site
// and their one reference once each.
void two_nodes_on_one_record_are_two_targets() {
  const RecordWorld world;
  const cursiv::Document* const raw =
      world.built("file:///same.srm", "same;same");
  //                                   012345678

  const auto* const model = raw->parseResult.valueAs<tsr::Model>();
  CHECK(model != nullptr && model->pair != nullptr &&
        model->pair->child != nullptr && model->use != nullptr);
  if (model == nullptr || model->pair == nullptr ||
      model->pair->child == nullptr || model->use == nullptr)
    return;
  const tsr::Outer* const outer = model->pair;
  const tsr::Inner* const inner = outer->child;
  CHECK(outer->cstNodeId == inner->cstNodeId);
  CHECK(raw->diagnostics.empty());

  const auto& target = model->use->target;
  CHECK(target.size() == 2);
  CHECK(target.get<tsr::Outer>(0) == outer);
  CHECK(target.get<tsr::Inner>(1) == inner);

  const cursiv::AstNode* const declared[] = {outer, inner};
  for (const cursiv::AstNode* const node : declared) {
    const std::vector<cursiv::ReferenceDescription> rows =
        world.srm->references->findReferences(
            {&node, 1}, {.includeDeclaration = true}, cursiv::kNoCancel);
    CHECK(rows.size() == 2);
    if (rows.size() != 2) continue;
    CHECK(rows[0].sourceBegin == 0 && rows[0].sourceEnd == 4);
    CHECK(rows[1].sourceBegin == 5 && rows[1].sourceEnd == 9);
  }
}

// A caret before any node reads its reference from the root: the rule the
// grammar opens there still owns the member.
void a_reference_before_any_node_reads_from_the_root() {
  const RecordWorld world;
  const cursiv::Document* const document =
      world.built("file:///root.srm", "same;same");
  cursiv::NextFeature next;
  next.property = world.srm->astReflection->referenceProperty(
      &cursiv::kAstTypeTag<tsr::Use>, "target");
  next.entered = true;
  cursiv::AstNodePtr entered;
  const std::optional<cursiv::ReferenceInfo> info =
      cursiv::detail::reference_at_caret(*world.srm->astReflection, *document,
                                         nullptr, next, entered);
  CHECK(info.has_value() && info->container == entered.get() &&
        entered != nullptr && entered->parent == document->parseResult.value);
}

// ...and a reference to one of them is no reference to the other: `b`'s
// `same` names `a`'s `Outer`, not the `Inner` on its record.
void a_reference_to_one_node_of_a_record_is_not_the_others() {
  const RecordWorld world;
  const cursiv::Document* const a = world.built("file:///a.srm", "inner;inner");
  const cursiv::Document* const b = world.built("file:///b.srm", "other;same");
  const auto* const model = a->parseResult.valueAs<tsr::Model>();
  CHECK(model != nullptr && model->pair != nullptr &&
        model->pair->child != nullptr);
  if (model == nullptr || model->pair == nullptr ||
      model->pair->child == nullptr)
    return;
  const auto only = [](const std::vector<cursiv::ReferenceDescription>& rows,
                       const cursiv::Document& source) {
    return rows.size() == 1 && rows[0].sourceDocumentId == source.id &&
           rows[0].sourceBegin == 6;
  };
  const cursiv::AstNode* const inner[] = {model->pair->child};
  const cursiv::AstNode* const outer[] = {model->pair};
  CHECK(only(
      world.srm->references->findReferences(inner, {}, cursiv::kNoCancel), *a));
  CHECK(only(
      world.srm->references->findReferences(outer, {}, cursiv::kNoCancel), *b));
  CHECK(world.srm->references
            ->findReferences(outer, {.documentId = a->id}, cursiv::kNoCancel)
            .empty());
  CHECK(only(world.srm->references->findReferences(outer, {.documentId = b->id},
                                                   cursiv::kNoCancel),
             *b));
}

// The references one translated text stands for share its span, and each keeps
// its own group.
void translated_references_keep_their_own_group() {
  struct Uses final : cursiv::SourceTranslator {
    void translate(std::string_view /*uri*/, std::string_view source,
                   cursiv::SourceTranslation& out,
                   const cursiv::CancellationToken& /*token*/) const override {
      if (const auto at = source.find('@'); at != source.npos)
        out.replace(at, at + 1, "use a all a use b all b");
    }
  };
  support::World<> world;
  auto& language = support::add_language<cursiv::CoreServices>(
      world.shared, {"narrowedsite", {".ns"}, {}},
      tns::generated::NarrowedSite::createParser(),
      tns::generated::NarrowedSite::createAstReflection());
  language.sourceTranslator = std::make_unique<Uses>();
  const auto* const document = world.built("file:///p.ns", "one a one b @");
  CHECK(document->diagnostics.empty());
  const auto& items = document->parseResult.valueAs<tns::Doc>()->items;
  const cursiv::AstNode* const a = items[0];
  const cursiv::AstNode* const b = items[1];

  const auto targets = [&](cursiv::TextOffset offset) {
    return language.references
        ->findDeclarations(*document, offset, cursiv::kNoCancel)
        .targets;
  };
  using Targets = std::vector<const cursiv::AstNode*>;
  CHECK(targets(4) == Targets{a});
  CHECK(targets(10) == Targets{b});
  CHECK(targets(12) == (Targets{a, b}));
  // The declaration's name, then the text both of its uses come from.
  for (const auto& [target, name] : {std::pair{a, 4u}, std::pair{b, 10u}}) {
    const auto rows = language.references->findReferences(
        {&target, 1}, {.includeDeclaration = true}, cursiv::kNoCancel);
    CHECK(rows.size() == 2 && rows[0].sourceBegin == name &&
          rows[1].sourceBegin == 12);
  }
}

// A window's visit is the whole table's, kept to the names that touch it, in
// the same order: from every offset, over resolved, failed, multi, qualified
// and repaired names. A caret is a window of no width.
void a_window_visits_what_touches_it(const cursiv::Document& document) {
  using Seen = std::vector<
      std::tuple<bool, cursiv::TextOffset, cursiv::TextOffset, const void*>>;
  const cursiv::DocumentReferences& table = *document.parseResult.references;
  const cursiv::Cst& cst = document.parseResult.cst();
  const auto size = static_cast<cursiv::TextOffset>(cst.text().size());
  std::size_t wrong = 0;
  std::size_t held = 0;
  for (const cursiv::TextOffset width : {0U, 4U, size})
    for (cursiv::TextOffset from = 0; from <= size; ++from) {
      const cursiv::TextOffset to = std::min(from + width, size);
      Seen whole;
      Seen in;
      const auto touches = [from, to](cursiv::TextOffset begin,
                                      cursiv::TextOffset end) {
        return begin <= to && end >= from;
      };
      table.visitResolved(table.handles, cursiv::kNoCancel,
                          [&](cursiv::TextOffset begin, cursiv::TextOffset end,
                              const cursiv::AstNode& target, bool) {
                            if (touches(begin, end))
                              whole.emplace_back(true, begin, end, &target);
                          });
      // A failure whose name is gone is drawn at 0..0 and touches no window.
      table.visitUnresolved(
          cursiv::kNoCancel,
          [&](cursiv::LinkingErrorKind, cursiv::TextOffset begin,
              cursiv::TextOffset end, const cursiv::ReferenceInfo& site) {
            if (end != 0 && touches(begin, end))
              whole.emplace_back(false, begin, end, site.container);
          });
      table.visitIn(
          from, to, cursiv::kNoCancel,
          [&](cursiv::TextOffset begin, cursiv::TextOffset end,
              const cursiv::AstNode& target,
              bool) { in.emplace_back(true, begin, end, &target); },
          [&](cursiv::LinkingErrorKind, cursiv::TextOffset begin,
              cursiv::TextOffset end, const cursiv::ReferenceInfo& site) {
            in.emplace_back(false, begin, end, site.container);
          });
      if (in != whole) ++wrong;
      if (!whole.empty()) ++held;
    }
  CHECK(wrong == 0);
  CHECK(held != 0);
}

void every_window_visits_what_touches_it() {
  const World world;
  // Two ranks on one name, as two members read from one word would be: both
  // are visited, in rank order.
  cursiv::Document* const twice = world.built("SELECT t FROM t, t");
  auto& handles = twice->parseResult.references->handles;
  handles.push_back(handles.front());
  a_window_visits_what_touches_it(*twice);

  // The index was built before the parser mapped the name back to its source.
  constexpr std::string_view source = "SELECT expanded FROM t, t";
  auto translation = std::make_unique<cursiv::SourceTranslation>(source);
  translation->replace(7, 15, "t");
  translation->finish();
  CHECK(translation->text() == twice->parseResult.cst().text());
  twice->parseResult.bindTranslation(source, std::move(translation));
  a_window_visits_what_touches_it(*twice);
  // The name is reported where the document spells it.
  std::vector<std::pair<cursiv::TextOffset, cursiv::TextOffset>> names;
  const auto note = [&](cursiv::TextOffset begin, cursiv::TextOffset end) {
    names.emplace_back(begin, end);
  };
  const cursiv::DocumentReferences& table = *twice->parseResult.references;
  table.visitResolved(table.handles, cursiv::kNoCancel,
                      [&](cursiv::TextOffset begin, cursiv::TextOffset end,
                          const cursiv::AstNode&, bool) { note(begin, end); });
  table.visitUnresolved(
      cursiv::kNoCancel,
      [&](cursiv::LinkingErrorKind, cursiv::TextOffset begin,
          cursiv::TextOffset end,
          const cursiv::ReferenceInfo&) { note(begin, end); });
  CHECK(!names.empty() && std::ranges::all_of(names, [](const auto& name) {
    return name == std::pair<cursiv::TextOffset, cursiv::TextOffset>{7, 15};
  }));
  a_window_visits_what_touches_it(
      *support::built(world.shared, "file:///x.mref", "SELECT x FROM t, u"));

  for (const char* const text :
       {"package p { datatype T entity B { } }\n"
        "entity E extends p . B { f : p . T g : Missing h : T }",
        "entity E { f : T g : } datatype T entity F extends { h : T }"}) {
    const support::CoreWorkspace workspace;
    a_window_visits_what_touches_it(*workspace.built("file:///w/a.ws", text));
  }

  const RecordWorld shared;
  a_window_visits_what_touches_it(
      *shared.built("file:///same.srm", "same;same"));
  a_window_visits_what_touches_it(
      *shared.built("file:///absent.srm", "same;absent"));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  cancelled_visits_stop_even_without_a_target();
  unlinking_during_a_visit_drops_the_remaining_targets();
  an_unresolved_reference_names_every_type_it_accepts();
  reading_a_multi_reference_before_scopes_keeps_it_pending();
  navigation_uses_the_documents_language_id();
  a_group_is_its_own_sites_targets();
  a_failed_name_inside_a_resolved_one_keeps_the_caret();
  navigation_resolves_a_reference_at_computed_scopes();
  a_declaration_stands_for_its_group();
  the_group_does_not_leak_into_plain_references();
  two_documents_built_together_keep_their_own_group();
  a_shared_site_keeps_the_first_target_s_row();
  a_wide_group_draws_each_declaration_once();
  a_group_over_identical_documents_is_drawn_once();
  many_targets_answer_as_each_target_alone();
  a_multi_reference_tracks_new_global_candidates(false);
  a_multi_reference_tracks_new_global_candidates(true);
  a_throwing_provider_stays_on_its_multi_reference(false);
  a_throwing_provider_stays_on_its_multi_reference(true);
  two_nodes_on_one_record_are_two_targets();
  a_reference_to_one_node_of_a_record_is_not_the_others();
  translated_references_keep_their_own_group();
  a_reference_before_any_node_reads_from_the_root();
  every_window_visits_what_touches_it();
  return cursiv::test::report("DefaultReferences_test");
}
