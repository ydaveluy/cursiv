// The symbols each document exports to the workspace, and the references that
// point at them.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <deque>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/references/Linker.hpp"
#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DefaultAstReflection.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/NameQuery.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/Sites.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/core/references/WorkspaceScopeProvider.hpp"
#include "ws/generated/Workspace/Module.hpp"

namespace {

struct World : support::CoreWorkspace {
  // A document taken all the way to `IndexedReferences`.
  std::shared_ptr<cursiv::Document> built(const std::string& uri,
                                          std::string text) const {
    auto document = shared.documentFactory->fromString(
        std::move(text), std::move(uri), cursiv::kNoCancel);
    shared.documents->addDocument(document);
    shared.indexManager->updateContent(*document, cursiv::kNoCancel);
    support::compute_scopes(*ws, *document);
    ws->linker->link(*document, cursiv::kNoCancel);
    shared.indexManager->updateReferences(*document, cursiv::kNoCancel);
    document->state = cursiv::DocumentState::IndexedReferences;
    return document;
  }

  std::vector<std::string> exported(
      const cursiv::AstTypeTag* type = nullptr) const {
    std::vector<std::string> names;
    (void)shared.indexManager->visitElements(
        type, {}, [&names](const cursiv::AstNodeDescription& d) {
          names.emplace_back(d.name);
          return true;
        });
    return names;
  }
};

bool has(const std::vector<std::string>& all, std::string_view name) {
  for (const std::string& one : all)
    if (one == name) return true;
  return false;
}

void a_type_filter_includes_derived_types() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "datatype String\nentity Person { age : String }\n");
  const auto types = world.exported(&cursiv::kAstTypeTag<ws::ast::Type>);
  CHECK(types.size() == 2);
  CHECK(has(types, "String") && has(types, "Person"));
  const auto datatypes =
      world.exported(&cursiv::kAstTypeTag<ws::ast::DataType>);
  CHECK(datatypes.size() == 1 && has(datatypes, "String"));
  CHECK(world.exported(&cursiv::kAstTypeTag<ws::ast::Feature>).empty());
}

void a_nested_lookup_sees_updated_exports_during_a_visit() {
  const World world;
  auto& index = *world.shared.indexManager;
  CHECK(index.findByName({"Same", true}) == nullptr);
  const auto first = world.built("file:///a.ws", "datatype Same");
  const auto second = world.built("file:///b.ws", "datatype Same");
  CHECK(world.exported().size() == 2);

  std::vector<cursiv::DocumentId> visited;
  CHECK(index.visitByName({"Same", true}, [&](const auto& entry) {
    visited.push_back(entry.documentId);
    if (entry.documentId == first->id) {
      CHECK(index.removeContent(second->id));
      CHECK(world.exported().size() == 1);
      unsigned matches = 0;
      CHECK(index.visitByName({"Same", true}, [&](const auto& current) {
        CHECK(current.documentId == first->id);
        ++matches;
        return true;
      }));
      CHECK(matches == 1);
    }
    return true;
  }));
  CHECK((visited == std::vector{first->id, second->id}));
}

// A view already read takes in edited, added and removed documents, and stays
// in URI order.
void exports_stay_in_uri_order_through_changes() {
  const World world;
  auto& index = *world.shared.indexManager;
  const auto uris = [&] {
    std::string order;
    (void)index.visitElements(nullptr, {}, [&](const auto& entry) {
      order += world.shared.documents->getDocument(entry.documentId)->uri[8];
      order += entry.name;
      order += ' ';
      return true;
    });
    return order;
  };
  for (const auto* uri : {"file:///f.ws", "file:///b.ws", "file:///d.ws"})
    (void)world.built(uri, "datatype Same");
  CHECK(uris() == "bSame dSame fSame ");

  const auto edit = [&](std::string_view uri, std::string text) {
    const auto document = world.shared.documents->getDocument(uri);
    const cursiv::TextDocumentContentChangeEvent whole[] = {
        {std::nullopt, std::move(text)}};
    CHECK(world.shared.documentFactory->updateTextDocument(
        *document, whole, document->textDocument().version() + 1));
  };
  auto& builder = *world.shared.documentBuilder;
  edit("file:///d.ws", "datatype Edited");
  const std::string_view edited[] = {"file:///d.ws"};
  builder.update(edited, {}, cursiv::kNoCancel);
  CHECK(uris() == "bSame dEdited fSame ");

  // Several changes between two reads: one document twice, two new ones at
  // both ends, one gone and one left without exports.
  edit("file:///d.ws", "datatype Again");
  builder.update(edited, {}, cursiv::kNoCancel);
  edit("file:///d.ws", "datatype Last");
  builder.update(edited, {}, cursiv::kNoCancel);
  (void)world.built("file:///z.ws", "datatype New");
  (void)world.built("file:///a.ws", "datatype New");
  const std::string_view gone[] = {"file:///b.ws"};
  builder.update({}, gone, cursiv::kNoCancel);
  edit("file:///f.ws", "\n");
  const std::string_view emptied[] = {"file:///f.ws"};
  builder.update(emptied, {}, cursiv::kNoCancel);
  CHECK(uris() == "aNew dLast zNew ");
}

void homonyms_follow_normalized_uri_order() {
  for (unsigned permutation = 0; permutation < 4; ++permutation) {
    const World world;
    const auto first = world.shared.documentFactory->fromString(
        "datatype Same\ndatatype Same\ndatatype FirstOnly\n", "file:/a.ws",
        cursiv::kNoCancel);
    const auto second = world.shared.documentFactory->fromString(
        "datatype Same\ndatatype SecondOnly\n", "file:///b.ws",
        cursiv::kNoCancel);
    CHECK(first->uri == "file:///a.ws");
    const bool reverseIds = (permutation & 1) != 0;
    world.shared.documents->addDocument(reverseIds ? second : first);
    world.shared.documents->addDocument(reverseIds ? first : second);
    CHECK((first->id < second->id) != reverseIds);

    auto& index = *world.shared.indexManager;
    const bool reversePublication = (permutation & 2) != 0;
    index.updateContent(reversePublication ? *second : *first,
                        cursiv::kNoCancel);
    index.updateContent(reversePublication ? *first : *second,
                        cursiv::kNoCancel);
    const auto firstExports =
        world.ws->scopeComputation->collectExportedSymbols(*first,
                                                           cursiv::kNoCancel);
    const auto secondExports =
        world.ws->scopeComputation->collectExportedSymbols(*second,
                                                           cursiv::kNoCancel);
    CHECK(firstExports.size() == 3 && secondExports.size() == 2);
    if (firstExports.size() != 3 || secondExports.size() != 2) continue;

    using Symbol = std::pair<cursiv::DocumentId, cursiv::NodeId>;
    const std::vector<Symbol> expected = {
        {first->id, firstExports[0].symbolId},
        {first->id, firstExports[1].symbolId},
        {second->id, secondExports[0].symbolId}};
    const auto checkOrder = [&] {
      const auto* found = index.findByName({"Same", true});
      CHECK(found != nullptr);
      if (found != nullptr)
        CHECK(Symbol(found->documentId, found->symbolId) == expected.front());

      std::vector<Symbol> matches;
      CHECK(index.visitByName(
          {"Same", true}, [&](const cursiv::AstNodeDescription& description) {
            matches.emplace_back(description.documentId, description.symbolId);
            return true;
          }));
      CHECK(matches == expected);

      const cursiv::DocumentId documents[] = {second->id, first->id};
      std::vector<std::string> names;
      CHECK(index.visitElements(
          nullptr, documents,
          [&](const cursiv::AstNodeDescription& description) {
            names.emplace_back(description.name);
            return true;
          }));
      CHECK((names == std::vector<std::string>{"Same", "Same", "FirstOnly",
                                               "Same", "SecondOnly"}));
    };
    checkOrder();
    index.updateContent(*second, cursiv::kNoCancel);
    index.updateContent(*first, cursiv::kNoCancel);
    checkOrder();
    for (int i = 0; i < 40; ++i)
      (void)world.built("file:///extra" + std::to_string(i) + ".ws",
                        "datatype Extra");
    checkOrder();
    CHECK(index.removeContent(first->id));
    const auto* remaining = index.findByName({"Same", true});
    CHECK(remaining != nullptr && remaining->documentId == second->id);
    index.updateContent(*first, cursiv::kNoCancel);
    checkOrder();
  }
}

// A fresh view fills its shards on demand, from whichever reader needs one
// first: readers racing on the same snapshot must each see all of it.
void racing_readers_see_the_whole_view() {
  const World world;
  std::vector<std::shared_ptr<cursiv::Document>> documents;
  for (int i = 0; i < 64; ++i)
    documents.push_back(
        world.built("file:///d" + std::to_string(i) + ".ws",
                    "datatype Same\ndatatype T" + std::to_string(i) + "\n"));
  const auto& index = *world.shared.indexManager;
  std::atomic<int> wrong{0};
  world.shared.taskScheduler->parallelFor(
      cursiv::CancellationToken{}, std::views::iota(0, 32), [&](int) {
        for (int i = 0; i < 64; ++i) {
          const auto* found = index.findByName({"T" + std::to_string(i), true});
          if (found == nullptr || found->documentId != documents[i]->id)
            ++wrong;
        }
        const auto* same = index.findByName({"Same", true});
        if (same == nullptr || same->documentId != documents.front()->id)
          ++wrong;
      });
  CHECK(wrong == 0);
}

// A writer clears the view while readers fill its shards: every answer is
// whole. The writer rewrites the rows read, so an answer is used inside the
// view only.
void readers_fill_a_view_a_writer_clears() {
  const World world;
  std::vector<std::shared_ptr<cursiv::Document>> documents;
  for (int i = 0; i < 48; ++i) {
    std::string text = "datatype Same\n";
    for (int k = 0; k < 16; ++k)
      text += "datatype N" + std::to_string(i) + "_" + std::to_string(k) + "\n";
    documents.push_back(
        world.built("file:///d" + std::to_string(i) + ".ws", std::move(text)));
  }
  auto& index = *world.shared.indexManager;
  std::atomic<bool> stop{false};
  std::atomic<int> wrong{0};
  std::vector<std::jthread> readers;
  for (unsigned r = 0; r < 4; ++r)
    readers.emplace_back([&, r] {
      unsigned x = 12345u + r;
      while (!stop.load()) {
        x = x * 1103515245u + 12345u;
        const unsigned i = (x >> 8) % 48;
        const std::string name =
            "n" + std::to_string(i) + "_" + std::to_string((x >> 16) % 16);
        if (index.findByName({name, false}) == nullptr) ++wrong;
        bool right = false;
        (void)index.visitByName({name, false},
                                [&](const cursiv::AstNodeDescription& d) {
                                  right = d.documentId == documents[i]->id;
                                  return false;
                                });
        if (!right) ++wrong;
        int same = 0;
        (void)index.visitByName({"SAME", false},
                                [&same](const cursiv::AstNodeDescription&) {
                                  ++same;
                                  return true;
                                });
        if (same != 48) ++wrong;
      }
    });
  for (unsigned w = 0; w < 400; ++w)
    index.updateContent(*documents[w % 48], cursiv::kNoCancel);
  stop = true;
  readers.clear();
  CHECK(wrong == 0);
}

// Each visit sees all of a source's references or none of them.
void readers_build_the_inverse_view_beside_its_writer() {
  const World world;
  const auto target = world.built("file:///t.ws", "datatype T\n");
  std::vector<std::shared_ptr<cursiv::Document>> users;
  for (int i = 0; i < 16; ++i)
    users.push_back(
        world.built("file:///u" + std::to_string(i) + ".ws",
                    "entity E" + std::to_string(i) + " { a : T\n b : T }\n"));
  auto& index = *world.shared.indexManager;
  cursiv::NodeId symbol = cursiv::kNoNode;
  (void)index.visitElements(nullptr, {},
                            [&](const cursiv::AstNodeDescription& d) {
                              if (d.name == "T") symbol = d.symbolId;
                              return symbol == cursiv::kNoNode;
                            });
  CHECK(symbol != cursiv::kNoNode);
  const auto count = [&] {
    std::size_t rows = 0;
    (void)index.visitReferences({target->id, symbol}, cursiv::kNoCancel,
                                [&rows](const cursiv::ReferenceDescription&) {
                                  ++rows;
                                  return true;
                                });
    return rows;
  };
  CHECK(count() == 32);

  std::atomic<bool> stop{false};
  std::atomic<int> wrong{0};
  std::vector<std::jthread> readers;
  for (int r = 0; r < 4; ++r)
    readers.emplace_back([&] {
      while (!stop.load()) {
        const std::size_t rows = count();
        if (rows != 32 && rows != 30) ++wrong;
      }
    });
  // Right after its own write, the writer finds what it wrote.
  for (int w = 0; w < 300; ++w) {
    (void)index.removeReferences(users.front()->id);
    index.updateReferences(*users.front(), cursiv::kNoCancel);
    if (count() != 32) ++wrong;
  }
  stop = true;
  readers.clear();
  CHECK(wrong == 0);
  CHECK(count() == 32);
}

// The inverse edge: who points at this symbol.
void a_symbol_knows_what_points_at_it() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "datatype String\nentity Person { age : String }\n");

  // The `String` datatype is what `age : String` names.
  const cursiv::AstNode* const target =
      document->parseResult.references->handles.front().owner;
  CHECK(&cursiv::rootOf(*target) == document->parseResult.value);

  const cursiv::AstNodeDescription* string = nullptr;
  (void)world.shared.indexManager->visitElements(
      nullptr, {}, [&string](const cursiv::AstNodeDescription& d) {
        if (d.name == "String") string = &d;
        return string == nullptr;
      });
  CHECK(string != nullptr);

  std::vector<cursiv::ReferenceDescription> incoming;
  (void)world.shared.indexManager->visitReferences(
      {string->documentId, string->symbolId}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        incoming.push_back(row);
        return true;
      });
  CHECK(incoming.size() == 1);
  CHECK(incoming.front().sourceDocumentId == incoming.front().targetDocumentId);
  // `Feature::type` names one target, not several.
  CHECK(!incoming.front().multiReference);
  CHECK(incoming.front().sourceDocumentId == document->id);
  CHECK(document->textDocument().getText().substr(
            incoming.front().sourceBegin,
            incoming.front().sourceEnd - incoming.front().sourceBegin) ==
        "String");

  // A document indexed for the first time is seen by the next read: the view
  // read above does not outlive it.
  const cursiv::DocumentId declaring = string->documentId;
  const cursiv::NodeId symbol = string->symbolId;
  const auto other =
      world.built("file:///b.ws", "entity Other { f : String }\n");
  std::size_t now = 0;
  (void)world.shared.indexManager->visitReferences(
      {declaring, symbol}, cursiv::kNoCancel,
      [&now](const cursiv::ReferenceDescription&) {
        ++now;
        return true;
      });
  CHECK(now == 2);

  // The rows stay in source order as a document stops pointing at the symbol
  // and points at it again.
  const auto third =
      world.built("file:///c.ws", "entity Third { g : String }\n");
  const auto sources = [&] {
    std::vector<cursiv::DocumentId> found;
    (void)world.shared.indexManager->visitReferences(
        {declaring, symbol}, cursiv::kNoCancel,
        [&found](const cursiv::ReferenceDescription& row) {
          found.push_back(row.sourceDocumentId);
          return true;
        });
    return found;
  };
  const std::vector all{document->id, other->id, third->id};
  for (const auto source : all) {
    CHECK(!world.shared.indexManager->visitReferences(
        {declaring, symbol, source}, cursiv::kNoCancel,
        [&](const cursiv::ReferenceDescription& row) {
          CHECK(row.sourceDocumentId == source);
          return false;
        }));
  }
  // A nested query sees the removal while the outer visit keeps its sources.
  std::vector<cursiv::DocumentId> visited;
  CHECK(world.shared.indexManager->visitReferences(
      {declaring, symbol}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        visited.push_back(row.sourceDocumentId);
        if (row.sourceDocumentId == row.targetDocumentId) {
          CHECK(world.shared.indexManager->removeReferences(other->id));
          CHECK(sources() == (std::vector{document->id, third->id}));
          CHECK(world.shared.indexManager->visitReferences(
              {declaring, symbol, other->id}, cursiv::kNoCancel,
              [](const cursiv::ReferenceDescription&) { return false; }));
        }
        return true;
      }));
  CHECK(visited == all);
  world.shared.indexManager->updateReferences(*other, cursiv::kNoCancel);
  CHECK(sources() == all);

  // A symbol nobody names has no incoming edge.
  CHECK(world.shared.indexManager->visitReferences(
      {document->id, cursiv::kNoNode}, cursiv::kNoCancel,
      [](const cursiv::ReferenceDescription&) { return false; }));
}

// Incoming rows follow the source's text, though its provider lists the
// feature's reference before the `extends` written ahead of it.
void incoming_rows_follow_the_text() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "entity B {}\nentity E extends B { f : B }\n");
  const auto described =
      world.ws->referenceDescriptionProvider->createDescriptions(
          *document, cursiv::kNoCancel);
  CHECK(!std::ranges::is_sorted(described.forTarget(document->id), {},
                                &cursiv::ReferenceSite::sourceBegin));
  const auto* model = document->parseResult.valueAs<ws::ast::Workspace>();
  std::vector<cursiv::TextOffset> sites;
  (void)world.shared.indexManager->visitReferences(
      {document->id, model->elements[0]->cstNodeId}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        sites.push_back(row.sourceBegin);
        return true;
      });
  CHECK(sites.size() == 2);
  CHECK(std::ranges::is_sorted(sites));
}

// A symbol can span several batches. Each batch can also be ordered
// internally while the boundary between two batches is out of order.
void a_symbol_can_span_reference_batches() {
  struct Provider final : cursiv::ReferenceDescriptionProvider {
    bool reversed = false;
    cursiv::ReferenceDescriptions createDescriptions(
        const cursiv::Document& document,
        const cursiv::CancellationToken&) const override {
      cursiv::ReferenceDescriptions result;
      cursiv::ReferenceBatches batches = {
          {{0, 1, 1}, {2, 3, 4}}, {}, {{4, 5, 4}}, {{6, 7, 4}, {8, 9, 7}}};
      if (reversed) std::ranges::reverse(batches);
      result.append(document.id, std::move(batches));
      return result;
    }
  };

  const World world;
  auto provider = std::make_unique<Provider>();
  auto& source = *provider;
  world.ws->referenceDescriptionProvider = std::move(provider);
  const auto document = world.built("file:///batches.ws", "datatype T");
  const auto& index = *world.shared.indexManager;
  const auto offsets = [&](cursiv::NodeId symbol) {
    std::vector<cursiv::TextOffset> found;
    CHECK(index.visitReferences({document->id, symbol}, cursiv::kNoCancel,
                                [&](const cursiv::ReferenceDescription& row) {
                                  found.push_back(row.sourceBegin);
                                  return true;
                                }));
    return found;
  };
  const std::vector<cursiv::TextOffset> expected{2, 4, 6};
  CHECK(offsets(4) == expected);
  CHECK(offsets(0).empty());
  CHECK(offsets(3).empty());
  CHECK(offsets(5).empty());
  CHECK(offsets(8).empty());

  // A filtered visit keeps its source alive across removal.
  std::vector<cursiv::TextOffset> visited;
  CHECK(index.visitReferences(
      {document->id, 4, document->id}, cursiv::kNoCancel,
      [&](const cursiv::ReferenceDescription& row) {
        if (visited.empty())
          CHECK(world.shared.indexManager->removeReferences(document->id));
        visited.push_back(row.sourceBegin);
        return true;
      }));
  CHECK(visited == expected);
  CHECK(offsets(4).empty());

  source.reversed = true;
  world.shared.indexManager->updateReferences(*document, cursiv::kNoCancel);
  CHECK(offsets(4) == expected);
  CHECK(offsets(7) == std::vector<cursiv::TextOffset>{8});
}

void large_reference_visits_can_be_cancelled_and_retried() {
  const World world;
  constexpr int kCount = 4096;
  std::string text = "datatype T\nentity E {\n";
  for (int i = 0; i < kCount; ++i) text += "f" + std::to_string(i) + " : T\n";
  text += "}\n";
  const auto document = world.built("file:///refs.ws", text);
  const auto* model = document->parseResult.valueAs<ws::ast::Workspace>();
  const auto target = model->elements.front()->cstNodeId;
  const auto visit = [&](const cursiv::CancellationToken& token, auto&& hit) {
    (void)world.shared.indexManager->visitReferences(
        {document->id, target}, token,
        [&](const cursiv::ReferenceDescription&) {
          hit();
          return true;
        });
  };
  const auto window = [&](const cursiv::CancellationToken& token, auto&& hit) {
    document->parseResult.references->visitIn(
        0, static_cast<cursiv::TextOffset>(text.size()), token,
        [&](auto, auto, const auto&, bool) { hit(); },
        [](auto, auto, auto, const auto&) { CHECK(false); });
  };
  const auto check = [&](auto&& walk) {
    cursiv::CancellationTokenSource stop;
    int seen = 0;
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      walk(stop.get_token(), [&] {
        if (++seen == 1) stop.request_stop();
      });
    }));
    CHECK(seen > 0 && seen < kCount);
    seen = 0;
    CHECK(support::throws<cursiv::OperationCancelled>(
        [&] { walk(stop.get_token(), [&] { ++seen; }); }));
    CHECK(seen == 0);
    walk(cursiv::kNoCancel, [&] { ++seen; });
    CHECK(seen == kCount);
  };
  check(visit);
  check(window);
}

// Removing a document takes both halves with it.
void removing_a_document_forgets_it() {
  const World world;
  const auto document = world.built(
      "file:///a.ws", "datatype String\nentity Person { age : String }\n");
  CHECK(!world.exported().empty());

  CHECK(world.shared.indexManager->remove(document->id));
  CHECK(world.exported().empty());
  // Nothing left to remove.
  CHECK(!world.shared.indexManager->remove(document->id));
}

// Indexing a document again takes back the names it no longer declares.
void an_update_replaces_the_names_of_its_document() {
  const World world;
  const auto before = world.built("file:///a.ws", "datatype Before\n");
  const auto after = world.shared.documentFactory->fromString(
      "datatype After\n", "file:///a.ws", cursiv::kNoCancel);
  after->id = before->id;
  cursiv::IndexManager& index = *world.shared.indexManager;
  CHECK(index.findByName({"Before", true}) != nullptr);
  index.updateContent(*after, cursiv::kNoCancel);
  CHECK(index.findByName({"Before", true}) == nullptr);
  CHECK(index.findByName({"After", true}) != nullptr);
}

// A change rebuilds only what pointed at it.
void only_what_points_at_a_change_is_affected() {
  const World world;
  const auto a = world.built("file:///a.ws", "datatype String\n");
  const auto b =
      world.built("file:///b.ws", "datatype Other\nentity E { f : Other }\n");

  // `b` names only its own symbols, so `a` changing leaves it alone.
  const std::unordered_set<cursiv::DocumentId> changed = {a->id};
  CHECK(world.shared.indexManager->affectedDocuments(changed).empty());
  // ...and a local edge is not what affects it: its own change resets it
  // whole, before this is ever asked.
  const std::unordered_set<cursiv::DocumentId> itself = {b->id};
  CHECK(world.shared.indexManager->affectedDocuments(itself).empty());
}

// The index may group the ids it compares: among 64 ids in a row one falls in
// the group of the target, and still only the target affects its reader.
void affected_checks_tell_close_ids_apart() {
  const World world;
  const auto target = world.built("file:///target.ws", "datatype Remote\n");
  const auto dependent = world.built(
      "file:///dependent.ws",
      "datatype Local\nentity Use { remote : Remote local : Local }\n");
  auto& index = *world.shared.indexManager;
  const std::unordered_set affected{dependent->id};
  for (int i = 0; i < 64; ++i) {
    const auto other = world.shared.documents->getOrCreateDocumentId(
        "file:///other" + std::to_string(i) + ".ws");
    CHECK(index.affectedDocuments({other}).empty());
    CHECK(index.affectedDocuments({other, dependent->id}).empty());
    CHECK(index.affectedDocuments({other, target->id, dependent->id}) ==
          affected);
  }
  CHECK(index.affectedDocuments({dependent->id}).empty());
  CHECK(index.affectedDocuments({target->id}) == affected);
  CHECK(index.indexedDocumentCount() == 2);
  CHECK(index.removeReferences(dependent->id));
  CHECK(index.affectedDocuments({target->id}).empty());
  CHECK(index.indexedDocumentCount() == 1);
  index.updateReferences(*dependent, cursiv::kNoCancel);
  CHECK(index.affectedDocuments({target->id}) == affected);
}

void repeated_targets_and_changes_reach_only_their_importers() {
  const World world;
  std::vector<std::shared_ptr<cursiv::Document>> exports;
  std::string fields;
  for (int i = 0; i < 80; ++i) {
    const auto name = "T" + std::to_string(i);
    exports.push_back(
        world.built("file:///" + name + ".ws", "datatype " + name + "\n"));
    fields += " a" + std::to_string(i) + " : " + name;
  }
  const auto other = world.built("file:///other.ws", "datatype Other\n");
  const auto user = world.built("file:///user.ws",
                                "entity E {" + fields + " b : T0 c : T79 }");
  auto& index = *world.shared.indexManager;
  const std::unordered_set expected{user->id};
  for (const auto& target : exports)
    CHECK(index.affectedDocuments({target->id}) == expected);
  index.updateContent(*other, cursiv::kNoCancel);
  CHECK(index.affectedDocuments({}).empty());
  index.updateContent(*exports.back(), cursiv::kNoCancel);
  CHECK(index.affectedDocuments({}) == expected);
  index.updateReferences(*user, cursiv::kNoCancel);
  for (const auto& target : exports)
    index.updateContent(*target, cursiv::kNoCancel);
  CHECK(index.affectedDocuments({}) == expected);
  CHECK(index.remove(user->id));
  for (const auto& target : exports)
    CHECK(index.affectedDocuments({target->id}).empty());
}

void imported_names_follow_reference_removal_and_replacement() {
  const World world;
  const auto x = world.built("file:///x.ws", "datatype X\n");
  const auto y = world.built("file:///y.ws", "datatype Y\n");
  const auto a = world.built("file:///a.ws", "entity A { x : X y : Y }\n");
  const auto b = world.built("file:///b.ws", "entity B { x : X y : Y }\n");
  const auto c = world.built("file:///c.ws", "entity C { x : X }\n");
  const auto d = world.built("file:///d.ws", "entity D { y : Y }\n");
  auto& index = *world.shared.indexManager;
  const auto checkAffected = [&](const cursiv::Document& exporter,
                                 cursiv::DocumentId expected) {
    index.updateContent(exporter, cursiv::kNoCancel);
    const auto affected = index.affectedDocuments({});
    for (const auto& document : {a, b, c, d})
      CHECK(affected.contains(document->id) == (document->id == expected));
  };

  index.updateReferences(*a, cursiv::kNoCancel);
  CHECK(index.removeReferences(b->id));
  CHECK(index.removeReferences(a->id));
  checkAffected(*x, c->id);
  index.updateReferences(*c, cursiv::kNoCancel);
  checkAffected(*y, d->id);
  index.updateReferences(*d, cursiv::kNoCancel);

  index.updateReferences(*b, cursiv::kNoCancel);
  CHECK(index.removeReferences(c->id));
  CHECK(index.removeReferences(d->id));
  checkAffected(*x, b->id);
  index.updateReferences(*b, cursiv::kNoCancel);
  checkAffected(*y, b->id);
  index.updateReferences(*b, cursiv::kNoCancel);
  CHECK(index.removeReferences(b->id));
  checkAffected(*x, cursiv::kNoDocument);
  checkAffected(*y, cursiv::kNoDocument);
}

// One table, both policies: the by-name index is keyed case-folded, the
// query's `caseSensitive` picks the comparison, and every symbol keeps its
// spelling.
void one_table_answers_both_policies() {
  const World world;
  const auto document = world.built(
      "file:///case.ws",
      "datatype STRING\ndatatype String\nentity Owner { f : String }\n");
  (void)document;
  const cursiv::IndexManager& index = *world.shared.indexManager;
  // Exact: each spelling answers for itself, and only for itself.
  const cursiv::AstNodeDescription* exact = index.findByName({"String", true});
  CHECK(exact != nullptr && exact->name == "String");
  exact = index.findByName({"STRING", true});
  CHECK(exact != nullptr && exact->name == "STRING");
  CHECK(index.findByName({"StrinG", true}) == nullptr);

  // Folded: the first spelling in export order answers for the class.
  const cursiv::AstNodeDescription* folded =
      index.findByName({"StrinG", false});
  CHECK(folded != nullptr && folded->name == "STRING");

  // The folded visit walks the whole class; the exact one only its spelling.
  std::vector<std::string> names;
  CHECK(index.visitByName({"string", false},
                          [&](const cursiv::AstNodeDescription& d) {
                            names.emplace_back(d.name);
                            return true;
                          }));
  CHECK(names.size() == 2);
  CHECK(names[0] == "STRING" && names[1] == "String");
  names.clear();
  CHECK(index.visitByName({"string", true},
                          [&](const cursiv::AstNodeDescription& d) {
                            names.emplace_back(d.name);
                            return true;
                          }));
  CHECK(names.empty());
}

// Beyond ASCII, an insensitive name matches each case of each letter, in the
// document and across the workspace, and never two letters for one. A
// case-sensitive language beside it still reads the same index exactly.
void insensitive_names_fold_every_letter() {
  World world;
  cursiv::CoreServices* const ci = &support::add_language<cursiv::CoreServices>(
      world.shared, {"workspace-ci", {".wsci"}, {}},
      ws::generated::Workspace::createParser(),
      ws::generated::Workspace::createAstReflection(),
      [](cursiv::CoreServices& language) {
        language.scopeProvider =
            std::make_unique<ws::WorkspaceScopeProvider>(language);
      });
  world.built("file:///lib.ws",
              "datatype École\ndatatype Ωmega\ndatatype kelvin\n");
  const auto site =
      world.built("file:///use.ws", "datatype Σοφία\nentity E { a : École }\n");

  const cursiv::ReferenceInfo context =
      static_cast<const cursiv::DefaultAstReflection&>(*world.ws->astReflection)
          .metaData()
          .referenceInfo(site->parseResult.references->handles.front());
  const auto found = [&](std::string_view name) -> std::string {
    const cursiv::AstNodeDescription* const entry =
        ci->scopeProvider->getScopeEntry(context, name);
    return entry != nullptr ? std::string(entry->name) : std::string();
  };
  CHECK(found("ÉCOLE") == "École");
  CHECK(world.ws->scopeProvider->getScopeEntry(context, "ÉCOLE") == nullptr);
  CHECK(found("ΩMEGA") == "Ωmega");
  CHECK(found("ΣΟΦΊΑ") == "Σοφία");
  CHECK(found("ςοφία") == "Σοφία");
  // Cases of another length in UTF-8 match only themselves.
  CHECK(found("\u2126MEGA").empty());   // the Ohm sign
  CHECK(found("\u212Aelvin").empty());  // the Kelvin sign
}

// Only what resolved is described: a reference pointing nowhere makes no row,
// so the inverse table never answers with an edge to nothing.
void only_the_resolved_are_described() {
  const World world;
  const auto document = world.built(
      "file:///a.ws",
      "datatype String\nentity E { a : String }\nentity F { b : Missing }\n");
  const auto rows = world.ws->referenceDescriptionProvider->createDescriptions(
      *document, cursiv::kNoCancel);
  CHECK(rows.size() == 1);
  CHECK(rows.forTarget(document->id).front().targetSymbolId != cursiv::kNoNode);
}

// Providers may report distinct nodes on one declaration record, repeat a
// target non-adjacently, or mix single and plural sites on one source span.
// Index rows retain the first occurrence of each complete description.
void large_reference_groups_keep_their_order_and_identity() {
  // One reference per edge.
  struct Target : cursiv::AstNode {};
  struct Edge : cursiv::AstNode {
    cursiv::TextOffset begin = 0, end = 0;
    cursiv::AstNode* target = nullptr;
    bool multi = false;
    std::stop_source* cancel = nullptr;
    cursiv::reference<Target> one;
    cursiv::multi_reference<Target> many;
  };
  static constexpr cursiv::detail::RefFn kEdge =
      [](const cursiv::AstNode& owner,
         std::uint32_t) noexcept -> const cursiv::detail::RefAccess& {
    const auto& edge = static_cast<const Edge&>(owner);
    if (edge.cancel != nullptr) edge.cancel->request_stop();
    return edge.multi ? cursiv::detail::RefAccess::of(edge.many)
                      : cursiv::detail::RefAccess::of(edge.one);
  };
  static constexpr cursiv::detail::AstMetaData kEdges{.refs = &kEdge};

  const support::CoreWorkspace world([](cursiv::CoreServices& services) {
    services.shared().taskScheduler =
        std::make_unique<cursiv::TaskScheduler>(3);
  });
  cursiv::Document document(cursiv::TextDocument::create(
      "file:///groups.ws", "workspace", 0, "reference references"));
  cursiv::Document other(cursiv::TextDocument::create(
      "file:///other.ws", "workspace", 0, "declaration"));
  document.id = static_cast<cursiv::DocumentId>(7);
  other.id = static_cast<cursiv::DocumentId>(8);
  std::vector<cursiv::AstNode> targets(66);
  for (std::size_t i = 0; i < targets.size(); ++i) {
    targets[i].parent = &document;
    targets[i].cstNodeId = static_cast<cursiv::NodeId>((i * 17) % 64);
  }
  targets[64].cstNodeId = targets[0].cstNodeId;
  targets[65].cstNodeId = targets[0].cstNodeId;
  targets[65].parent = &other;
  std::deque<Edge> edges;
  const auto add = [&](cursiv::TextOffset begin, cursiv::TextOffset end,
                       cursiv::AstNode& target, bool multi) {
    Edge& edge = edges.emplace_back();
    edge.begin = begin;
    edge.end = end;
    edge.target = &target;
    edge.multi = multi;
    const auto fill = [&](auto& ref) {
      cursiv::detail::RefAccess::bind(ref, {begin, end}, {});
      auto& site = cursiv::detail::RefAccess::of(ref);
      if (multi)
        site.items().push_back({&target, 0});
      else
        site.node() = &target;
      site.state = cursiv::RefState::Resolved;
    };
    multi ? fill(edge.many) : fill(edge.one);
  };
  for (std::size_t i = 0; i < 64; ++i) {
    add(0, 9, targets[i], true);
    if (i != 0) add(0, 9, targets[0], true);
  }
  // The same span continues across several scheduler runs.
  for (std::size_t i = 0; i < 3 * cursiv::detail::kReferenceRun; ++i)
    add(0, 9, targets[i % 64], true);
  add(0, 9, targets[64], true);  // same record
  add(0, 9, targets[65], true);  // another document
  add(0, 9, targets[0], false);  // another site kind
  add(0, 9, targets[0], false);
  add(10, 20, targets[0], false);
  add(10, 20, targets[0], false);
  // A source span revisited after another run starts a fresh group, even
  // when it is large again and visits the same targets in another order.
  for (std::size_t i = 64; i-- > 0;) {
    add(0, 9, targets[i], true);
    if (i != 63) add(0, 9, targets[63], true);
  }
  auto references = std::make_unique<cursiv::DocumentReferences>(
      kEdges, document.parseResult.cst());
  for (Edge& edge : edges) references->handles.push_back({&edge, 0, 0, 0});
  document.parseResult.references = std::move(references);

  const auto described =
      world.ws->referenceDescriptionProvider->createDescriptions(
          document, cursiv::kNoCancel);
  // The provider writes every site in traversal order, repeats included.
  std::vector<cursiv::ReferenceSite> local, remote;
  for (const auto& edge : edges)
    (edge.target->parent == &other ? remote : local)
        .push_back({edge.begin, edge.end, edge.target->cstNodeId, edge.multi});
  const auto collect = [&](cursiv::DocumentId id) {
    auto sites = described.forTarget(id);
    return std::vector<cursiv::ReferenceSite>(sites.begin(), sites.end());
  };
  CHECK(described.targets().size() == 2);
  CHECK(collect(document.id) == local);
  CHECK(collect(other.id) == remote);

  // The index keeps one row per site, target and kind.
  document.language = world.ws;
  auto& index = *world.ws->shared().indexManager;
  index.updateReferences(document, cursiv::kNoCancel);
  const auto indexed = [&](cursiv::DocumentId id, cursiv::NodeId symbol) {
    std::vector<cursiv::ReferenceSite> found;
    CHECK(index.visitReferences({id, symbol}, cursiv::kNoCancel,
                                [&](const cursiv::ReferenceDescription& row) {
                                  found.push_back({row.sourceBegin,
                                                   row.sourceEnd, symbol,
                                                   row.multiReference});
                                  return true;
                                }));
    return found;
  };
  const auto first = targets[0].cstNodeId;
  CHECK(
      (indexed(document.id, first) ==
       std::vector<cursiv::ReferenceSite>{
           {0, 9, first, false}, {0, 9, first, true}, {10, 20, first, false}}));
  CHECK((indexed(other.id, first) ==
         std::vector<cursiv::ReferenceSite>{{0, 9, first, true}}));
  for (std::size_t i = 1; i < 64; ++i) {
    const auto symbol = targets[i].cstNodeId;
    CHECK((indexed(document.id, symbol) ==
           std::vector<cursiv::ReferenceSite>{{0, 9, symbol, true}}));
  }

  std::stop_source stop;
  edges[40].cancel = &stop;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.ws->referenceDescriptionProvider->createDescriptions(
        document, stop.get_token());
  }));
}

}  // namespace

int main() {
  readers_fill_a_view_a_writer_clears();
  readers_build_the_inverse_view_beside_its_writer();
  a_type_filter_includes_derived_types();
  a_nested_lookup_sees_updated_exports_during_a_visit();
  exports_stay_in_uri_order_through_changes();
  homonyms_follow_normalized_uri_order();
  racing_readers_see_the_whole_view();
  a_symbol_knows_what_points_at_it();
  incoming_rows_follow_the_text();
  a_symbol_can_span_reference_batches();
  large_reference_visits_can_be_cancelled_and_retried();
  removing_a_document_forgets_it();
  an_update_replaces_the_names_of_its_document();
  only_what_points_at_a_change_is_affected();
  affected_checks_tell_close_ids_apart();
  repeated_targets_and_changes_reach_only_their_importers();
  imported_names_follow_reference_removal_and_replacement();
  one_table_answers_both_policies();
  insensitive_names_fold_every_letter();
  only_the_resolved_are_described();
  large_reference_groups_keep_their_order_and_identity();
  return cursiv::test::report("DefaultIndexManager_test");
}
