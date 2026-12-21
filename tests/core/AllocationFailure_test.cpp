// What a refused allocation leaves behind in the parser, the workspace
// and its services.
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <iterator>
#include <latch>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "conv/generated/G/Module.hpp"
#include "core/syntax-tree/ConvertGrammars.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/parser/Routes.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/execution/WorkerPool.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/ImportedNames.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ParseResultBuilder.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/text/TextBuilder.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/ConcurrentTable.hpp"
#include "cursiv/utils/DocumentCache.hpp"
#include "cursiv/utils/Published.hpp"
#include "cursiv/validation/DefaultValidationRegistry.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"
#include "support/PendingTables.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/generated/Workspace/Module.hpp"

namespace {
std::atomic<int> failAfter{-1};
std::atomic<std::thread::id> failThread;
std::atomic<int> allocations{0};
std::atomic<int> stopAfter{-1};
std::stop_source* stopper = nullptr;
void fail_allocation(int after) {
  failThread = std::this_thread::get_id();
  failAfter.store(after, std::memory_order_release);
}
// Aligned allocations are refused once, and counted, apart from the plain
// forms that `failAfter` and `allocations` follow.
std::atomic<bool> refuseAligned{false};
std::atomic<int> alignedAllocations{0};
void refuse_aligned_allocation() {
  failThread = std::this_thread::get_id();
  refuseAligned.store(true, std::memory_order_release);
}
}  // namespace

// One controlled allocation failure on the submitting thread. Other workers
// can finish normally, which is the lifetime guarantee under test.
void* operator new(std::size_t size) {
  if (failAfter.load(std::memory_order_acquire) >= 0 &&
      failThread.load(std::memory_order_relaxed) ==
          std::this_thread::get_id() &&
      failAfter.fetch_sub(1, std::memory_order_relaxed) == 0)
    throw std::bad_alloc();
  if (stopAfter.load(std::memory_order_relaxed) >= 0 &&
      stopAfter.fetch_sub(1, std::memory_order_relaxed) == 0)
    stopper->request_stop();
  if (void* p = std::malloc(size == 0 ? 1 : size)) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    return p;
  }
  throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
// The nothrow forms go through the plain one, as the standard library's do; a
// sanitizer's own would hand this `delete` memory it never counted.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  try {
    return ::operator new(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  return ::operator new(size, std::nothrow);
}
void operator delete(void* p) noexcept {
  if (p != nullptr) {
    allocations.fetch_sub(1, std::memory_order_relaxed);
    std::free(p);
  }
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }

// Aligned by hand inside a block from `malloc`, whose address is kept just
// below the aligned block for `delete`: every form is defined here, so a
// sanitizer's own never gets a block it did not allocate.
void* operator new(std::size_t size, std::align_val_t alignment) {
  if (refuseAligned.load(std::memory_order_acquire) &&
      failThread.load(std::memory_order_relaxed) ==
          std::this_thread::get_id() &&
      refuseAligned.exchange(false, std::memory_order_relaxed))
    throw std::bad_alloc();
  const auto align = static_cast<std::size_t>(alignment);
  void* const block = std::malloc(size + align + sizeof(void*));
  if (block == nullptr) throw std::bad_alloc();
  const std::uintptr_t room =
      (reinterpret_cast<std::uintptr_t>(block) + sizeof(void*) + align - 1) &
      ~(std::uintptr_t{align} - 1);
  reinterpret_cast<void**>(room)[-1] = block;
  alignedAllocations.fetch_add(1, std::memory_order_relaxed);
  return reinterpret_cast<void*>(room);
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
  return ::operator new(size, alignment);
}
void* operator new(std::size_t size, std::align_val_t alignment,
                   const std::nothrow_t&) noexcept {
  try {
    return ::operator new(size, alignment);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void* operator new[](std::size_t size, std::align_val_t alignment,
                     const std::nothrow_t&) noexcept {
  return ::operator new(size, alignment, std::nothrow);
}
void operator delete(void* p, std::align_val_t) noexcept {
  if (p != nullptr) {
    alignedAllocations.fetch_sub(1, std::memory_order_relaxed);
    std::free(static_cast<void**>(p)[-1]);
  }
}
void operator delete[](void* p, std::align_val_t alignment) noexcept {
  ::operator delete(p, alignment);
}
void operator delete(void* p, std::size_t,
                     std::align_val_t alignment) noexcept {
  ::operator delete(p, alignment);
}
void operator delete[](void* p, std::size_t,
                       std::align_val_t alignment) noexcept {
  ::operator delete(p, alignment);
}
void operator delete(void* p, std::align_val_t alignment,
                     const std::nothrow_t&) noexcept {
  ::operator delete(p, alignment);
}
void operator delete[](void* p, std::align_val_t alignment,
                       const std::nothrow_t&) noexcept {
  ::operator delete(p, alignment);
}

namespace {
struct RefusingResource : std::pmr::memory_resource {
  std::size_t requested = 0;
  void* do_allocate(std::size_t bytes, std::size_t) override {
    requested = bytes;
    throw std::bad_alloc();
  }
  void do_deallocate(void*, std::size_t, std::size_t) override {}
  bool do_is_equal(const memory_resource& other) const noexcept override {
    return this == &other;
  }
};

void reservation_sizes_do_not_wrap() {
  RefusingResource memory;
  cursiv::CstRun run;
  run.bind(&memory);
  bool threw = false;
  try {
    run.reserveRecords(std::numeric_limits<std::size_t>::max());
  } catch (const std::bad_alloc&) {
    threw = true;
  }
  CHECK(threw && memory.requested > 64 * sizeof(cursiv::CstNode));
}

// Every allocation of a parse refused in turn: what it built is gone, and a
// sanitizer run says nothing died twice.
void a_refused_allocation_frees_what_the_parse_built() {
  const auto parser = ws::generated::Workspace::createParser();
  std::string text = "datatype D\n";
  for (int i = 0; i < 40; ++i) text += "entity E { many a : D b : D }\n";
  (void)parser->parse(text, cursiv::kNoCancel);
  int at = 0;
  for (;; ++at) {
    const int before = allocations.load(std::memory_order_relaxed);
    fail_allocation(at);
    bool refused = false;
    try {
      const cursiv::ParseResult parsed = parser->parse(text, cursiv::kNoCancel);
      CHECK(static_cast<bool>(parsed));
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    CHECK(allocations.load(std::memory_order_relaxed) == before);
    if (!refused) break;
  }
  CHECK(at > 0);
}

// A `%` spells the keyword and the blank after it, and is reported: the bind
// keeps the keyword's span, whose end lies inside the piece, and joins the
// report to the parse's diagnostics.
class SpelledKeywordTranslator final : public cursiv::SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 cursiv::SourceTranslation& out,
                 const cursiv::CancellationToken& /*stop*/) const override {
    for (auto at = source.find('%'); at != std::string_view::npos;
         at = source.find('%', at + 1)) {
      out.replace(at, at + 1, "chain ");
      out.error(at, at + 1, "a spelled keyword");
    }
  }
};

// The same refusals through a translation, the bind's included: the text the
// nodes borrow outlives them, so a node that reads its view when destroyed
// reads live text.
void a_refused_bind_keeps_the_translated_text_past_the_nodes() {
  cursiv::SharedCoreServices shared;
  cursiv::CoreServices language(shared);
  language.parser = tconv::generated::G::createParser();
  language.sourceTranslator = std::make_unique<SpelledKeywordTranslator>();
  const auto parse = [&](std::string_view text) {
    return cursiv::parseDocumentText(language, "file:///t", text,
                                     cursiv::kNoCancel);
  };
  const std::string text = R"(% "abcdefghijklmnopqrstuvwxyz" "b")";
  const std::size_t read = tconv::chain::Doc::read;
  (void)parse(text);
  CHECK(tconv::chain::Doc::read != read);
  int at = 0;
  for (;; ++at) {
    const int before = allocations.load(std::memory_order_relaxed);
    fail_allocation(at);
    bool refused = false;
    try {
      const cursiv::ParseResult parsed = parse(text);
      CHECK(parsed.cst().translation() != nullptr);
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    CHECK(allocations.load(std::memory_order_relaxed) == before);
    if (!refused) break;
  }
  CHECK(at > 0);
}

// A stop asked at many points of a large parse, the tree's build included.
void a_stopped_parse_frees_what_it_built() {
  const auto parser = ws::generated::Workspace::createParser();
  std::string text = "datatype D\n";
  for (int i = 0; i < 5000; ++i) text += "entity E { many a : D b : D }\n";
  const int idle = allocations.load(std::memory_order_relaxed);
  {
    const cursiv::ParseResult parsed = parser->parse(text, cursiv::kNoCancel);
    CHECK(static_cast<bool>(parsed) && !parsed.nodes().empty());
  }
  CHECK(allocations.load(std::memory_order_relaxed) == idle);
  int stopped = 0;
  for (int point = 0; point < 40; ++point) {
    std::stop_source source;
    stopper = &source;
    stopAfter.store(point * 125, std::memory_order_relaxed);
    const int before = allocations.load(std::memory_order_relaxed);
    try {
      const cursiv::ParseResult parsed =
          parser->parse(text, source.get_token());
    } catch (const cursiv::OperationCancelled&) {
      ++stopped;
    }
    stopAfter.store(-1, std::memory_order_relaxed);
    stopper = nullptr;
    CHECK(allocations.load(std::memory_order_relaxed) == before);
  }
  CHECK(stopped != 0);
}

void a_failed_replacement_keeps_the_published_value_alive() {
  cursiv::detail::Published<int, 1> published;
  auto first = std::make_shared<const int>(1);
  const std::weak_ptr<const int> life = first;
  published.publish(0, std::move(first));
  auto second = std::make_shared<const int>(2);
  bool threw = false;
  fail_allocation(0);
  try {
    published.publish(0, second);
  } catch (const std::bad_alloc&) {
    threw = true;
  }
  failAfter = -1;
  CHECK(threw);
  CHECK(!life.expired());
  if (!life.expired()) CHECK(*published.read(0) == 1);
  published.publish(0, second);
  CHECK(*published.read(0) == 2);
}

// Releasing and collecting a table ask for no memory: a table cleared or
// grown out while allocation is refused is freed with the rest. Only plain
// allocations are refused here, not a table's aligned ones.
struct Counted {
  static inline int alive = 0;
  Counted() { ++alive; }
  Counted(const Counted&) { ++alive; }
  Counted& operator=(const Counted&) = default;
  ~Counted() { --alive; }
};

void a_pending_free_asks_for_no_memory() {
  support::collect_pending_tables();
  bool threw = false;
  for (int round = 0; round < 64; ++round) {
    cursiv::detail::ConcurrentTable<int, Counted> cleared;
    Counted value;
    CHECK(cleared.insert(cleared.generation(), round, value).has_value());
    // A small pair is kept in its slot: filling this one allocates nothing
    // but what its growths take.
    cursiv::detail::ConcurrentTable<int, int> grown;
    fail_allocation(0);
    try {
      cleared.clear();
      for (int k = 0; k < 64; ++k) {
        int kept = k;
        (void)grown.insert(grown.generation(), k, kept);
      }
    } catch (const std::bad_alloc&) {
      threw = true;
    }
    failAfter = -1;
  }
  CHECK(!threw);
  support::collect_pending_tables();
  CHECK(Counted::alive == 0);
}

// A table a growth takes out goes once the insert that grew it has left: it
// waits for no later release.
void a_grown_out_table_waits_for_no_later_release() {
  support::collect_pending_tables();
  const int aligned = alignedAllocations.load();
  cursiv::detail::ConcurrentTable<int, int> grown;
  for (int k = 0; k < 64; ++k) {
    int kept = k;
    (void)grown.insert(grown.generation(), k, kept);
  }
  CHECK(alignedAllocations.load() == aligned + 1);
}

// Keep every other thread busy while one worker exhausts the pool's cells.
void nested_submissions_need_no_allocation() {
  const auto publisher = std::this_thread::get_id();
  cursiv::detail::WorkerPool pool(17);
  std::barrier entered(18);
  std::latch release(1);
  std::atomic<bool> elected{false};
  unsigned calls = 0;
  const auto nested = [&](auto&& self, unsigned depth) -> void {
    pool.run(18, [&](std::size_t i) noexcept {
      ++calls;
      if (i == 0 && depth > 1) self(self, depth - 1);
      return true;
    });
  };
  pool.run(18, [&](std::size_t) noexcept {
    entered.arrive_and_wait();
    if (std::this_thread::get_id() != publisher && !elected.exchange(true)) {
      fail_allocation(0);
      refuse_aligned_allocation();
      nested(nested, 70);
      CHECK(failAfter.exchange(-1) == 0);
      CHECK(refuseAligned.exchange(false));
      release.count_down();
    } else {
      release.wait();
    }
    return true;
  });
  CHECK(calls == 70 * 18);
}

struct Tracked final : cursiv::CoreServices {
  bool& destroyed;
  Tracked(cursiv::SharedCoreServices& shared, bool& flag)
      : CoreServices(shared), destroyed(flag) {}
  ~Tracked() noexcept override { destroyed = true; }
};

// Every allocation of one registration refused in turn, into a registry that
// already routes the extension. A route always names a live container, and a
// refused registration leaves no route.
void a_refused_allocation_leaves_no_route_to_a_freed_container(bool replace) {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  bool finished = false;
  for (int step = 0; step < 1000 && !finished; ++step) {
    // Outlives the registry, which destroys what writes it.
    bool destroyed = false;
    cursiv::DefaultServiceRegistry registry(shared);
    auto first = std::make_unique<cursiv::CoreServices>(shared);
    const cursiv::CoreServices* const firstAddress = first.get();
    first->languageMetaData = {"first", {".q", ".old"}, {"Makefile"}};
    first->parser = ws::generated::Workspace::createParser();
    first->astReflection = ws::generated::Workspace::createAstReflection();
    cursiv::installDefaultCoreServices(*first);
    registry.registerServices(std::move(first));

    auto tracked = std::make_unique<Tracked>(shared, destroyed);
    const std::string id = replace ? "first" : "tracked";
    tracked->languageMetaData = {
        id, {".x", ".q", "Q"}, {"NewFile", "Makefile"}};
    tracked->parser = ws::generated::Workspace::createParser();
    tracked->astReflection = ws::generated::Workspace::createAstReflection();
    cursiv::installDefaultCoreServices(*tracked);
    const cursiv::CoreServices* const address = tracked.get();

    bool refused = false;
    fail_allocation(step);
    try {
      registry.registerServices(std::move(tracked));
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    finished = !refused;
    // Refused whole: the registry routes as it did before the call.
    if (refused) {
      CHECK(destroyed);
      CHECK(registry.findServices("file:///a.q") == firstAddress);
      CHECK(registry.findServices("file:///a.old") == firstAddress);
      CHECK(registry.findServices("file:///Makefile") == firstAddress);
      CHECK(registry.findServices("file:///NewFile") == nullptr);
      CHECK(registry.findServices("file:///a.x") == nullptr);
      CHECK(registry.all().size() == 1);
    }
    if (destroyed) {
      CHECK(registry.findServices("file:///a.x", id) != address);
      CHECK(registry.findServices("file:///a.q") != address);
    } else {
      // Routed by its id exactly when listed: the walk over every language
      // and the lookup see the same set.
      CHECK(
          (registry.findServices("file:///a.x", id) == address) ==
          (std::ranges::find(registry.all(), address) != registry.all().end()));
      CHECK(registry.findServices("file:///a.old") ==
            (replace ? nullptr : firstAddress));
    }
  }
  CHECK(finished);
}

void a_refused_document_id_can_be_retried() {
  constexpr std::string_view uri = "file:///a/document-with-a-long-name.ws";
  constexpr cursiv::DocumentId first{0};
  for (int step = 0;; ++step) {
    cursiv::SharedCoreServices shared;
    cursiv::installDefaultSharedCoreServices(shared);
    auto& documents = *shared.documents;
    cursiv::DocumentId id = cursiv::kNoDocument;
    fail_allocation(step);
    try {
      id = documents.getOrCreateDocumentId(uri);
    } catch (const std::bad_alloc&) {
    }
    failAfter.store(-1, std::memory_order_release);
    if (id != cursiv::kNoDocument) {
      CHECK(id == first);
      break;
    }
    CHECK(documents.getDocumentId(uri) == cursiv::kNoDocument);
    CHECK(documents.getDocumentUri(first).empty());
    CHECK(documents.getOrCreateDocumentId(uri) == first);
  }
}

// The workspace grammar as a language of `shared`, with default services.
const cursiv::CoreServices& add_workspace(cursiv::SharedCoreServices& shared) {
  auto language = std::make_unique<cursiv::CoreServices>(shared);
  language->languageMetaData = {"workspace", {".ws"}, {}};
  language->parser = ws::generated::Workspace::createParser();
  language->astReflection = ws::generated::Workspace::createAstReflection();
  cursiv::installDefaultCoreServices(*language);
  const cursiv::CoreServices& added = *language;
  shared.serviceRegistry->registerServices(std::move(language));
  return added;
}

void a_refused_name_index_can_be_retried_and_reused() {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  (void)add_workspace(shared);
  const auto doc = shared.documents->createDocument(
      "file:///names.ws", "datatype D\nentity E { a : D b : D }",
      cursiv::kNoCancel);
  cursiv::Document* const docs[] = {doc.get()};
  shared.documentBuilder->build(docs, cursiv::kNoCancel);
  int visits = 0;
  const auto visit = [&] {
    doc->parseResult.references->visitIn(
        0, 100, cursiv::kNoCancel,
        [&](auto, auto, const auto&, bool) { ++visits; },
        [](auto, auto, auto, const auto&) { CHECK(false); });
  };
  fail_allocation(0);
  try {
    visit();
    CHECK(false);
  } catch (const std::bad_alloc&) {
    CHECK(visits == 0);
  }
  visit();
  CHECK(visits == 2);
  fail_allocation(0);
  visit();
  failAfter.store(-1);
  CHECK(visits == 4);
}

// A removal refused part-way leaves each view of the index as its table says:
// what the table dropped is gone from what readers see, and what the refusal
// kept goes at the next try.
void a_refused_removal_leaves_no_stale_view() {
  bool finished = false;
  for (int step = 0; step < 100 && !finished; ++step) {
    cursiv::SharedCoreServices shared;
    cursiv::installDefaultSharedCoreServices(shared);
    (void)add_workspace(shared);
    const auto declared = shared.documentFactory->fromString(
        "datatype D\n", "file:///d.ws", cursiv::kNoCancel);
    const auto user = shared.documentFactory->fromString(
        "entity E { a : D }\n", "file:///u.ws", cursiv::kNoCancel);
    shared.documents->addDocument(declared);
    shared.documents->addDocument(user);
    cursiv::Document* const set[] = {declared.get(), user.get()};
    shared.documentBuilder->build(set, cursiv::kNoCancel);
    cursiv::IndexManager& index = *shared.indexManager;
    const cursiv::AstNodeDescription* const d = index.findByName({"D", true});
    CHECK(d != nullptr);
    if (d == nullptr) return;
    const cursiv::NodeId symbol = d->symbolId;
    const auto pointing = [&] {
      int count = 0;
      (void)index.visitReferences({declared->id, symbol}, cursiv::kNoCancel,
                                  [&](const cursiv::ReferenceDescription&) {
                                    ++count;
                                    return true;
                                  });
      return count;
    };
    // Both views published before the removal.
    CHECK(index.findByName({"E", true}) != nullptr);
    CHECK(pointing() == 1);

    bool refused = false;
    fail_allocation(step);
    try {
      (void)index.remove(user->id);
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    finished = !refused;
    (void)index.remove(user->id);
    CHECK(index.findByName({"E", true}) == nullptr);
    CHECK(pointing() == 0);
  }
  CHECK(finished);
}

// A failed reference row must not subscribe to later exports.
void a_refused_reference_row_leaves_no_imports() {
  for (int step = 0; step < 100; ++step) {
    cursiv::SharedCoreServices shared;
    cursiv::installDefaultSharedCoreServices(shared);
    (void)add_workspace(shared);
    auto target = shared.documentFactory->fromString(
        "datatype D\n", "file:///d.ws", cursiv::kNoCancel);
    auto user = shared.documentFactory->fromString(
        "entity E { a : D }\n", "file:///u.ws", cursiv::kNoCancel);
    shared.documents->addDocument(target);
    shared.documents->addDocument(user);
    cursiv::Document* const set[] = {target.get(), user.get()};
    shared.documentBuilder->build(set, cursiv::kNoCancel);
    auto& index = *shared.indexManager;
    CHECK(index.removeReferences(user->id));
    fail_allocation(step);
    try {
      index.updateReferences(*user, cursiv::kNoCancel);
      failAfter.store(-1, std::memory_order_release);
      index.updateContent(*target, cursiv::kNoCancel);
      CHECK(index.affectedDocuments({}).contains(user->id));
      return;
    } catch (const std::bad_alloc&) {
      failAfter.store(-1, std::memory_order_release);
    }
    index.updateContent(*target, cursiv::kNoCancel);
    CHECK(!index.affectedDocuments({}).contains(user->id));
  }
  CHECK(false);
}

// What ran is recorded whole or not at all: a refused record never says that
// one category of a pass ran while the next did not.
void a_refused_record_keeps_no_part_of_it() {
  struct Recording final : cursiv::DefaultDocumentBuilder {
    using DefaultDocumentBuilder::DefaultDocumentBuilder;
    using DefaultDocumentBuilder::findMissingValidationCategories;
    using DefaultDocumentBuilder::markAsCompleted;
  };
  static constexpr cursiv::ValidationCategory a{"a"};
  static constexpr cursiv::ValidationCategory b{"b"};
  static constexpr cursiv::ValidationCategory c{"c"};
  const cursiv::ValidationCategory* const first[] = {&a};
  const cursiv::ValidationCategory* const pass[] = {&b, &c};
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  const cursiv::CoreServices& language = add_workspace(shared);
  const auto document = shared.documentFactory->fromString(
      "datatype D\n", "file:///d.ws", cursiv::kNoCancel);
  bool finished = false;
  for (int step = 0; step < 8 && !finished; ++step) {
    Recording builder(shared);
    builder.markAsCompleted(*document, first);
    bool refused = false;
    fail_allocation(step);
    try {
      builder.markAsCompleted(*document, pass);
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    finished = !refused;
    CHECK(builder.findMissingValidationCategories(*document, language, pass)
              .size() == (refused ? 2U : 0U));
  }
  CHECK(finished);
}

// A registration refused while the table looks for a better multiplier keeps
// every check filed before it where a node finds it, and the same
// registration tried again is found too.
void a_refused_rehash_keeps_the_checks_reachable() {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  const cursiv::CoreServices& language = add_workspace(shared);
  const auto document = shared.documentFactory->fromString(
      "datatype D\n", "file:///d.ws", cursiv::kNoCancel);
  const auto discard = [](cursiv::Diagnostic&&) {};
  cursiv::ValidationAcceptor accept(discard, *document, "test");
  const cursiv::AstTypeTag* const tags[] = {
      &cursiv::kAstTypeTag<ws::ast::AbstractElement>,
      &cursiv::kAstTypeTag<ws::ast::Type>,
      &cursiv::kAstTypeTag<ws::ast::DataType>,
      &cursiv::kAstTypeTag<ws::ast::Feature>,
      &cursiv::kAstTypeTag<ws::ast::Entity>,
      &cursiv::kAstTypeTag<ws::ast::PackageDeclaration>,
      &cursiv::kAstTypeTag<ws::ast::Workspace>};
  constexpr std::size_t kTags = std::size(tags);
  bool finished = false;
  for (int step = 0; step < 4000 && !finished; ++step) {
    cursiv::DefaultValidationRegistry registry(language);
    std::array<int, kTags> ran{};
    const auto file = [&](std::size_t at) {
      registry.registerCheck(
          {.target = tags[at],
           .exactTypeOnly = true,
           .check = [&ran, at](
                        const cursiv::AstNode&, cursiv::ValidationAcceptor&,
                        const cursiv::CancellationToken&) { ++ran[at]; }},
          &cursiv::kFast);
    };
    std::size_t filed = 0;
    bool refused = false;
    fail_allocation(step);
    try {
      for (; filed < kTags; ++filed) file(filed);
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    finished = !refused;
    if (refused) file(filed++);
    for (std::size_t i = 0; i < filed; ++i) {
      cursiv::AstNode node;
      node.type = tags[i];
      cursiv::AstNode* row[] = {&node};
      registry.runChecks(row, accept, {}, cursiv::kNoCancel);
      CHECK(ran[i] == 1);
    }
  }
  CHECK(finished);
}

// An anchor whose list cannot be kept is no better anchor: the caller keeps
// its range, and the check goes on.
void a_refused_anchor_list_is_no_anchor() {
  const auto parser = ws::generated::Workspace::createParser();
  cursiv::Document document(cursiv::TextDocument::create(
      "file:///a.ws", "workspace", 0, "entity E { a : E }\n"));
  document.parseResult =
      parser->parse(document.textDocument().getText(), cursiv::kNoCancel);
  const cursiv::AstNode* entity = nullptr;
  for (const cursiv::AstNode* const node : document.parseResult.nodes())
    if (node->type == &cursiv::kAstTypeTag<ws::ast::Entity>) entity = node;
  CHECK(entity != nullptr);
  if (entity == nullptr) return;
  const auto discard = [](cursiv::Diagnostic&&) {};
  bool finished = false;
  for (int step = 0; step < 16 && !finished; ++step) {
    const cursiv::ValidationAcceptor accept(discard, document, "test");
    fail_allocation(step);
    // The second `entity`, clamped to the only one.
    const std::optional<cursiv::TextRange> span =
        accept.keywordSpan(*entity, "entity", 1);
    finished = failAfter.load(std::memory_order_acquire) >= 0;
    failAfter.store(-1, std::memory_order_release);
    if (finished)
      CHECK(span.has_value() && span->begin == 0 && span->end == 6);
    else
      CHECK(!span.has_value());
  }
  CHECK(finished);
}

// The first anchor of a tree may index the tree's nodes: refused, the caller
// keeps its range, as for a list.
void a_refused_first_anchor_is_no_anchor() {
  const auto parser = ws::generated::Workspace::createParser();
  const auto discard = [](cursiv::Diagnostic&&) {};
  bool finished = false;
  for (int step = 0; step < 16 && !finished; ++step) {
    cursiv::Document document(cursiv::TextDocument::create(
        "file:///a.ws", "workspace", 0, "entity E { a : E }\n"));
    document.parseResult =
        parser->parse(document.textDocument().getText(), cursiv::kNoCancel);
    const cursiv::AstNode* entity = nullptr;
    for (const cursiv::AstNode* const node : document.parseResult.nodes())
      if (node->type == &cursiv::kAstTypeTag<ws::ast::Entity>) entity = node;
    CHECK(entity != nullptr);
    if (entity == nullptr) return;
    const cursiv::ValidationAcceptor accept(discard, document, "test");
    fail_allocation(step);
    const std::optional<cursiv::TextRange> span =
        accept.keywordSpan(*entity, "}", 0);
    finished = failAfter.load(std::memory_order_acquire) >= 0;
    failAfter.store(-1, std::memory_order_release);
    if (finished)
      CHECK(span.has_value() && span->begin == 17 && span->end == 18);
    else
      CHECK(!span.has_value());
  }
  CHECK(finished);
}

// A refused diagnostic is never a pass that ran: the pass fails, or the
// diagnostic is in its list.
void a_refused_emission_fails_the_pass() {
  static constexpr cursiv::ValidationCategory mine{"mine"};
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  const cursiv::CoreServices& language = add_workspace(shared);
  language.validationRegistry->registerCheck(
      {.target = &cursiv::kAstTypeTag<ws::ast::Entity>,
       .check =
           [](const cursiv::AstNode& node, cursiv::ValidationAcceptor& accept,
              const cursiv::CancellationToken&) {
             (void)accept.error(node, "seen");
           }},
      &mine);
  const auto document = shared.documentFactory->fromString(
      "entity E { }\n", "file:///e.ws", cursiv::kNoCancel);
  const cursiv::ValidationCategory* const only[] = {&mine};
  bool finished = false;
  for (int step = 0; step < 64 && !finished; ++step) {
    std::vector<cursiv::Diagnostic> diagnostics;
    bool refused = false;
    fail_allocation(step);
    try {
      language.documentValidator->validateDocument(
          *document, diagnostics, cursiv::kNoCancel, {.categories = only});
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    finished = failAfter.load(std::memory_order_acquire) >= 0;
    failAfter.store(-1, std::memory_order_release);
    CHECK(refused ||
          std::ranges::any_of(diagnostics, [](const cursiv::Diagnostic& d) {
            return d.message == "seen";
          }));
  }
  CHECK(finished);
}

// A check over a base is filed under its whole family or none of it: refused,
// nothing counts it; tried again, it runs once on every member.
void a_refused_registration_leaves_no_part_of_it() {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  const cursiv::CoreServices& language = add_workspace(shared);
  const auto document = shared.documentFactory->fromString(
      "datatype D\n", "file:///d.ws", cursiv::kNoCancel);
  const auto discard = [](cursiv::Diagnostic&&) {};
  cursiv::ValidationAcceptor accept(discard, *document, "test");
  const cursiv::AstTypeTag* const base =
      &cursiv::kAstTypeTag<ws::ast::AbstractElement>;
  const auto family = language.astReflection->getAllSubTypes(base);
  CHECK(family.size() > 2);
  bool finished = false;
  for (int step = 0; step < 4000 && !finished; ++step) {
    cursiv::DefaultValidationRegistry registry(language);
    int ran = 0;
    const auto file = [&] {
      registry.registerCheck(
          {.target = base,
           .check = [&ran](const cursiv::AstNode&, cursiv::ValidationAcceptor&,
                           const cursiv::CancellationToken&) { ++ran; }},
          &cursiv::kFast);
    };
    bool refused = false;
    fail_allocation(step);
    try {
      file();
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    finished = !refused;
    if (refused) {
      CHECK(registry.checkCount() == 0 && registry.categories().empty());
      file();
    }
    CHECK(registry.checkCount() == 1);
    for (const cursiv::AstTypeTag* const tag : family) {
      cursiv::AstNode node;
      node.type = tag;
      ran = 0;
      cursiv::AstNode* row[] = {&node};
      registry.runChecks(row, accept, {}, cursiv::kNoCancel);
      CHECK(ran == 1);
    }
  }
  CHECK(finished);
}

// A scan refused at any step still sets `ready`.
void a_refused_scan_still_sets_ready() {
  const cursiv::WorkspaceFolder folders[] = {
      {"file:///cursiv-test-no-such-folder", "none"}};
  bool finished = false;
  for (int step = 0; step < 400 && !finished; ++step) {
    cursiv::SharedCoreServices shared;
    cursiv::installDefaultSharedCoreServices(shared);
    add_workspace(shared);
    bool refused = false;
    fail_allocation(step);
    try {
      shared.workspaceManager->initializeWorkspace(folders, cursiv::kNoCancel);
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    finished = !refused;
    CHECK(shared.workspaceManager->isReady());
  }
  CHECK(finished);
}

// Eviction releases both stores. A failed refill answers only its caller.
void eviction_needs_no_table_and_a_refused_fill_can_retry() {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  add_workspace(shared);
  const auto declared = shared.documentFactory->fromString(
      "datatype D\n", "file:///d.ws", cursiv::kNoCancel);
  shared.documents->addDocument(declared);
  cursiv::Document* const set[] = {declared.get()};
  // Fill the caches just before their phase listeners empty them.
  struct Refuse final : cursiv::DocumentPhaseListener {
    bool armed = false;
    cursiv::DocumentCache<int>* single = nullptr;
    cursiv::DocumentCache<int, int>* keyed = nullptr;
    void onDocumentPhase(cursiv::Document& document,
                         cursiv::DocumentState reached,
                         const cursiv::CancellationToken&) override {
      if (!armed || reached != cursiv::DocumentState::IndexedReferences) return;
      armed = false;
      CHECK(single->get(document.id, [] { return 5; }) == 5);
      CHECK(keyed->get(document.id, 0, [] { return 5; }) == 5);
      refuse_aligned_allocation();
    }
  } refuse;
  shared.documentBuilder->addDocumentPhaseListener(refuse);
  {
    const auto eviction = cursiv::DocumentState::IndexedReferences;
    cursiv::DocumentCache<int> single(shared, eviction);
    cursiv::DocumentCache<int, int> keyed(shared, eviction);
    refuse.single = &single;
    refuse.keyed = &keyed;
    shared.documentBuilder->build(set, cursiv::kNoCancel);
    const cursiv::DocumentId id = declared->id;
    CHECK(single.get(id, [] { return 1; }) == 1);
    CHECK(keyed.get(id, 0, [] { return 1; }) == 1);

    shared.documentBuilder->resetToState(*declared,
                                         cursiv::DocumentState::ComputedScopes);
    refuse.armed = true;
    bool threw = false;
    try {
      shared.documentBuilder->build(set, cursiv::kNoCancel);
    } catch (const std::bad_alloc&) {
      threw = true;
    }
    refuseAligned.store(false, std::memory_order_release);
    CHECK(!threw);
    shared.documentBuilder->build(set, cursiv::kNoCancel);
    CHECK(!single.get(id).has_value());
    CHECK(!keyed.get(id, 0).has_value());
    // The keyless cache allocates on fill. A refused fill still answers.
    fail_allocation(0);
    CHECK(single.get(id, [] { return 2; }) == 2);
    failAfter.store(-1, std::memory_order_release);
    CHECK(!single.get(id).has_value());
    CHECK(single.get(id, [] { return 4; }) == 4);
    CHECK(single.get(id) == 4);
    fail_allocation(0);
    single.clear(id);
    CHECK(failAfter.exchange(-1) == 0);
    CHECK(!single.get(id));
    CHECK(keyed.get(id, 0, [] { return 2; }) == 2);

    refuse_aligned_allocation();
    keyed.clear(id);
    CHECK(refuseAligned.exchange(false));
    CHECK(!keyed.get(id, 0));
    refuse_aligned_allocation();
    CHECK(keyed.get(id, 0, [] { return 7; }) == 7);
    CHECK(!refuseAligned.exchange(false));
    CHECK(!keyed.get(id, 0));
    CHECK(keyed.get(id, 0, [] { return 8; }) == 8);
    CHECK(keyed.get(id, 0) == 8);

    shared.documentBuilder->resetToState(*declared,
                                         cursiv::DocumentState::ComputedScopes);
    shared.documentBuilder->build(set, cursiv::kNoCancel);
    CHECK(single.get(id, [] { return 3; }) == 3);
    CHECK(keyed.get(id, 0, [] { return 3; }) == 3);
    CHECK(single.get(id) == 3);
    CHECK(keyed.get(id, 0) == 3);
  }
  shared.documentBuilder->removeDocumentPhaseListener(refuse);
}

// A lookup alone makes no partition: a document only asked about keeps
// nothing in the cache.
void a_lookup_makes_no_partition() {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  cursiv::DocumentCache<int> single(shared);
  cursiv::DocumentCache<int, int> keyed(shared);
  const int plain = allocations.load();
  const int aligned = alignedAllocations.load();
  for (std::uint32_t d = 1; d <= 100; ++d) {
    CHECK(!single.get(cursiv::DocumentId{d}).has_value());
    CHECK(!keyed.get(cursiv::DocumentId{d}, 0).has_value());
  }
  CHECK(allocations.load() == plain);
  CHECK(alignedAllocations.load() == aligned);

  const cursiv::DocumentId id{1};
  refuse_aligned_allocation();
  CHECK(single.get(id, [] { return 17; }) == 17);
  CHECK(!refuseAligned.exchange(false));
  CHECK(!single.get(id));
  CHECK(single.get(id, [] { return 18; }) == 18);
  CHECK(single.get(id) == 18);
}

// A rebuild whose empty tree is refused leaves the document as it was, and
// the next update parses it.
void a_refused_reset_keeps_the_document() {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  add_workspace(shared);
  const auto document = shared.documentFactory->fromString(
      "datatype D\n", "file:///d.ws", cursiv::kNoCancel);
  bool finished = false;
  for (int step = 0; step < 400 && !finished; ++step) {
    bool refused = false;
    fail_allocation(step);
    try {
      (void)shared.documentFactory->update(*document, cursiv::kNoCancel);
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    finished = !refused;
  }
  CHECK(finished);
  (void)shared.documentFactory->update(*document, cursiv::kNoCancel);
  CHECK(document->parseResult.value != nullptr);

  // The builder's reset makes its empty tree first: a refusal leaves the
  // document on its state, with its index rows, beside a document that imports.
  const auto other = shared.documentFactory->fromString(
      "datatype O\n", "file:///o.ws", cursiv::kNoCancel);
  const auto user = shared.documentFactory->fromString(
      "entity W { a : O }\n", "file:///w.ws", cursiv::kNoCancel);
  shared.documents->addDocument(document);
  shared.documents->addDocument(other);
  shared.documents->addDocument(user);
  cursiv::Document* const set[] = {document.get(), other.get(), user.get()};
  shared.documentBuilder->build(set, cursiv::kNoCancel);
  CHECK(document->state.load() == cursiv::DocumentState::Validated);
  // Each step refuses one later allocation, until a reset runs with none
  // refused. The second round resets a rebuilt document, as an edit does.
  for (int round = 0; round < 2; ++round) {
    bool reset = false;
    for (int step = 0; step < 400 && !reset; ++step) {
      bool refused = false;
      fail_allocation(step);
      try {
        shared.documentBuilder->resetToState(*document,
                                             cursiv::DocumentState::Changed);
      } catch (const std::bad_alloc&) {
        refused = true;
      }
      reset = failAfter.exchange(-1, std::memory_order_acq_rel) >= 0;
      if (refused) {
        CHECK(document->state.load() == cursiv::DocumentState::Validated);
        CHECK(shared.indexManager->findByName({"D", true}) != nullptr);
      } else if (!reset) {
        shared.documentBuilder->build(set, cursiv::kNoCancel);
      }
    }
    CHECK(reset);
    CHECK(document->state.load() == cursiv::DocumentState::Changed);
    shared.documentBuilder->build(set, cursiv::kNoCancel);
  }
}

// A trace region refused while it starts is left out, never closed past the
// regions there are.
void a_refused_trace_region_is_left_out() {
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  add_workspace(shared);
  const auto document = shared.documentFactory->fromString(
      "datatype D\n", "file:///t.ws", cursiv::kNoCancel);
  const cursiv::AstNode& node = *document->parseResult.value;
  bool finished = false;
  for (int step = 0; step < 100 && !finished; ++step) {
    cursiv::TextTrace trace;
    cursiv::TextBuilder out(trace);
    bool refused = false;
    fail_allocation(step);
    try {
      out.traced(node, [&] { out.traced(node, [&] { out.write("x"); }); });
    } catch (const std::bad_alloc&) {
      refused = true;
    }
    failAfter.store(-1, std::memory_order_release);
    out.write("y");
    CHECK(out.take().ends_with('y'));
    finished = !refused;
  }
  CHECK(finished);
}

// A refused name table fails the record: no imported name goes missing.
void a_refused_name_table_fails_the_record() {
  cursiv::ImportedNames names;
  refuse_aligned_allocation();
  bool threw = false;
  try {
    names.record(42);
  } catch (const std::bad_alloc&) {
    threw = true;
  }
  CHECK(!refuseAligned.exchange(false));
  CHECK(threw);
  names.record(42);
  CHECK(names.snapshot(cursiv::kNoCancel) == std::vector<std::uint64_t>{42});
}

void a_refused_batch_reports_every_dropped_tree() {
  struct Listener final : cursiv::DocumentUpdateListener {
    std::array<unsigned, 2> resets{};
    void onUpdate(std::span<const std::string_view>,
                  std::span<const std::string_view>) override {}
    void onReset(const cursiv::Document& d,
                 cursiv::DocumentState state) override {
      if (state == cursiv::DocumentState::Changed)
        ++resets[d.uri == "file:///a.ws" ? 0 : 1];
    }
  };
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  add_workspace(shared);
  auto& builder = *shared.documentBuilder;
  const std::string_view changed[] = {"file:///a.ws", "file:///b.ws"};
  const auto a = shared.documents->createDocument(changed[0], "datatype A",
                                                  cursiv::kNoCancel);
  const auto b = shared.documents->createDocument(
      changed[1], "entity B { f : A }", cursiv::kNoCancel);
  cursiv::Document* const docs[] = {a.get(), b.get()};
  cursiv::CancellationTokenSource cut;
  cut.request_stop();
  bool finished = false;
  for (int step = 0; step < 400 && !finished; ++step) {
    builder.build(docs, cursiv::kNoCancel);
    Listener listener;
    builder.addDocumentUpdateListener(listener);
    fail_allocation(step);
    try {
      builder.update(changed, {}, cut.get_token());
    } catch (const std::bad_alloc&) {
    } catch (const cursiv::OperationCancelled&) {
      finished = true;
    }
    failAfter.store(-1, std::memory_order_release);
    builder.removeDocumentUpdateListener(listener);
    CHECK(listener.resets[0] == !a->hasAst());
    CHECK(listener.resets[1] == !b->hasAst());
    if (!a->hasAst() && b->hasAst())
      CHECK(b->state <= cursiv::DocumentState::ComputedScopes);
  }
  CHECK(finished);
}
}  // namespace

// Parts the source does not hold side by side are written once, where they
// stay: with room in the pool, a join asks for no memory of its own.
void a_join_writes_its_parts_where_they_stay() {
  const std::string left(2048, 'a');
  const std::string right(2048, 'b');
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResult result{cursiv::Cst("x")};
  cursiv::ParseResultBuilder builder(result, meta);
  builder.reserve(2048, 0);  // Leave room for the join beside the node list.
  const std::array<std::string_view, 2> run{left, right};
  std::string_view joined;
  bool allocated = false;
  fail_allocation(0);
  try {
    joined = builder.keepText(run);
  } catch (const std::bad_alloc&) {
    allocated = true;
  }
  failAfter.store(-1, std::memory_order_release);
  CHECK(!allocated);
  CHECK(joined == left + right);
}

void a_refused_action_entry_can_be_retried() {
  using namespace cursiv::engine::gen;
  for (int step = 0;; ++step) {
    Cfg cfg;
    fail_allocation(step);
    try {
      (void)cfg.extended(kNone, 1);
    } catch (const std::bad_alloc&) {
      failAfter.store(-1);
      CHECK(cfg.entries.empty());
      const auto other = cfg.extended(kNone, 2);
      const auto retried = cfg.extended(kNone, 1);
      CHECK(other != retried && cfg.entries.size() == 2);
      CHECK(cfg.extended(kNone, 1) == retried);
      continue;
    }
    failAfter.store(-1);
    break;
  }
}

void a_refused_lexical_tie_can_be_retried() {
  using namespace cursiv::engine;
  for (bool wide : {false, true}) {
    for (int step = 0;; ++step) {
      Tables tables{};
      cursiv::CstRun tape;
      Machine m(tables, "ab", tape, cursiv::kNoCancel);
      const auto tok = token(1, m.end, 1);
      if (wide)
        for (std::uint16_t t = 0; t < Token::kGroupMask; ++t)
          (void)m.grouped(tok, {t});
      std::vector<std::uint16_t> peers{4096, 4097};
      fail_allocation(step);
      try {
        (void)m.grouped(tok, std::move(peers));
      } catch (const std::bad_alloc&) {
        failAfter.store(-1);
        const auto other = m.grouped(tok, {4098});
        const auto retried = m.grouped(tok, {4097, 4096});
        CHECK(other.head != retried.head && retried.begin(m) == 1);
        CHECK(m.reads_tied(retried, 4096) && !m.reads_tied(retried, 4098));
        continue;
      }
      failAfter.store(-1);
      break;
    }
  }
}

void a_refused_forest_derivation_can_be_retried() {
  using namespace cursiv::engine;
  for (const unsigned width : {0u, 1u, 2u, 3u, 4u, 255u}) {
    const bool sibling = width == 0;
    const unsigned ways = std::max(width, 1u);
    for (int step = 0;; ++step) {
      Cactus graph;
      const std::array<Frame, 2> frames{};
      graph.clear(frames);
      const auto push = [&](unsigned parent, unsigned production) {
        return graph.push(7, parent, {4}, 0, Cactus::kNoHeldEnd,
                          {.production = production}, 0);
      };
      const auto first = push(0, 1).node;
      for (unsigned i = 1; i < ways; ++i) push(0, i + 1);
      const auto original = graph.ways(first);
      Routes routes;
      (void)graph.down(first, 1, &routes);
      fail_allocation(step);
      try {
        (void)push(sibling, ways + 1);
      } catch (const std::bad_alloc&) {
        failAfter.store(-1);
        CHECK(graph.size() == 1 && graph.revision() == ways - 1 &&
              graph.take_late() == kNoStack);
        CHECK(graph.ways(first) == original);
        const auto retried = push(sibling, ways + 1);
        CHECK((retried.node == first) != sibling && retried.met);
        CHECK(graph.way(retried.node, graph.ways(retried.node)).production ==
              ways + 1);
        CHECK(push(sibling, ways + 1).node == retried.node);
        CHECK(graph.size() == (sibling ? 2u : 1u) &&
              graph.revision() == (sibling ? 0u : ways));
        if (sibling) {
          CHECK(graph.take_late() == retried.node &&
                graph.first_of(retried.node) == first);
          CHECK(graph.next(retried.node) == kNoStack &&
                graph.take_late() == kNoStack);
        }
        continue;
      }
      failAfter.store(-1);
      break;
    }
  }
}

void a_refused_election_can_be_retried() {
  using namespace cursiv::engine;
  constexpr std::uint32_t sizes[]{1, 0, 0, 0}, order[]{0, 8, 16, 24};
  Tables tables{};
  tables.productionSize = sizes;
  tables.productionOrder = order;
  tables.explore = [](Explorer& x) {
    // Both arms reduce an ambiguous child. The first arm has the preferred
    // child.
    x.stacks.push(x.resume, x.node, {}, 0, 0, {.production = x.resume - 1}, 0);
    x.node =
        x.stacks.push(x.resume, x.node, {}, 0, 0, {.production = 3}, 0).node;
    x.push(1, x.pop(1, 0), x.tok);
    return Exit::accepted;
  };
  for (int step = 0;; ++step) {
    cursiv::CstRun tape;
    Machine m(tables, "a", tape, cursiv::kNoCancel);
    split_on(m, token(0, m.end, 1), 2, 2);
    fail_allocation(step);
    try {
      CHECK(arm(m) == 2);
    } catch (const std::bad_alloc&) {
      failAfter.store(-1);
      CHECK(arm(m) == 2);
      continue;
    }
    failAfter.store(-1);
    break;
  }
}

void a_refused_walk_registration_keeps_its_previous_paths() {
  using namespace cursiv::engine;
  const std::array<Frame, 1> frames{};
  Cactus graph;
  Routes routes;
  for (int step = -1;; ++step) {
    graph.clear(frames);
    const auto middle =
        graph.push(1, 0, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
    const auto a =
        graph.push(2, middle, {2}, 0, Cactus::kNoHeldEnd, {}, 0).node;
    const auto b =
        graph.push(3, middle, {2}, 0, Cactus::kNoHeldEnd, {}, 0).node;
    (void)graph.down(a, 2, &routes);
    const auto before = allocations.load();
    fail_allocation(step);
    try {
      (void)graph.down(b, 2, &routes);
    } catch (const std::bad_alloc&) {
      failAfter.store(-1);
      CHECK(allocations.load() == before);
      unsigned visits = 0;
      graph.walks(middle, [&](auto top, auto) {
        ++visits;
        CHECK(top == a);
      });
      CHECK(visits == 1);
      continue;
    }
    failAfter.store(-1);
    if (step >= 0) break;
  }
}

void a_full_cactus_only_grows_for_a_new_node() {
  using namespace cursiv::engine;
  for (int fail : {0, 1}) {
    Cactus graph;
    const std::array<Frame, 2> frames{};
    graph.clear(frames);
    constexpr unsigned count = 32;
    const auto probe = [&](unsigned state) {
      return graph.probe(state, 0) - graph.base();
    };
    for (unsigned i = 0; i < count; ++i) CHECK(probe(2 * i) == i);
    fail_allocation(fail);
    try {
      for (unsigned i = 0; i < count; ++i) CHECK(probe(2 * i) == i);
    } catch (const std::bad_alloc&) {
      CHECK(false);
    }
    fail_allocation(fail);
    try {
      CHECK(probe(1) == count);
    } catch (const std::bad_alloc&) {
      CHECK(graph.size() == count);
    }
    failAfter.store(-1, std::memory_order_release);
    for (unsigned i = 0; i < count; ++i) CHECK(probe(2 * i) == i);
    CHECK(probe(1) == count);
  }

  Cactus graph;
  // The first two parents share one slot, so 33 parents fill 32 slots.
  const std::array<Frame, 33> frames{};
  graph.clear(frames);
  for (unsigned parent = 0; parent < frames.size(); ++parent)
    graph.push(7, parent, {4}, 0, Cactus::kNoHeldEnd, {}, 0);
  const auto push = [&] {
    return graph.push(8, 0, {4}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  };
  fail_allocation(0);
  try {
    push();
    CHECK(false);
  } catch (const std::bad_alloc&) {
  }
  failAfter.store(-1);
  CHECK(graph.size() == frames.size());

  graph.round();
  const auto fresh = push();
  graph.wait(graph.base() + frames.size() / 2);
  fail_allocation(0);
  try {
    graph.wait(graph.base());
    CHECK(false);
  } catch (const std::bad_alloc&) {
  }
  failAfter.store(-1);
  graph.wait(graph.base());
  fail_allocation(0);
  try {
    CHECK(push() == fresh);
    for (unsigned i = 0; i < frames.size(); ++i) graph.wait(graph.base() + i);
    for (unsigned parent = 0; parent < frames.size(); ++parent)
      CHECK(graph.push(7, parent, {4}, 0, Cactus::kNoHeldEnd, {}, 0).node ==
            graph.base() + parent);
  } catch (const std::bad_alloc&) {
    CHECK(false);
  }
  failAfter.store(-1, std::memory_order_release);
}

void indentation_openings_survive_a_refused_allocation() {
  using namespace cursiv::engine;
  for (bool ordered : {false, true}) {
    for (int fail : {0, 1}) {
      Tables tables{};
      cursiv::CstRun tape;
      Machine m(tables, "    ", tape, cursiv::kNoCancel);
      Indented first, next, again;
      m.indent(first, token(1, m.src + 2, 1));
      const auto at = ordered ? 2u : 0u;
      const auto blanks = token(at, m.src + at + 1, 1);
      fail_allocation(fail);
      try {
        m.indent(next, blanks);
      } catch (const std::bad_alloc&) {
        CHECK(next.level == 0 && m.levels.ordered == 1 &&
              m.levels.opened.size() == 1);
      }
      failAfter.store(-1, std::memory_order_release);
      m.indent(again, blanks);
      CHECK(again.level == 2 && m.levels.opened.size() == 2 &&
            m.levels[again.level].begin == at);
    }
  }
  for (bool inherited : {false, true}) {
    for (int fail : {0, 1}) {
      Machine::Levels base, trial;
      const auto parent = base.inner(0, false);
      trial.base = &base;
      auto& levels = inherited ? trial : base;
      fail_allocation(fail);
      try {
        (void)levels.inner(parent, true);
      } catch (const std::bad_alloc&) {
      }
      failAfter.store(-1, std::memory_order_release);
      const auto child = levels.inner(parent, true);
      CHECK(child == 5 && levels.brackets.size() == (inherited ? 1u : 3u) &&
            levels.outer(child) == parent);
    }
  }
}

int main() {
  a_refused_action_entry_can_be_retried();
  a_refused_lexical_tie_can_be_retried();
  a_refused_forest_derivation_can_be_retried();
  a_refused_election_can_be_retried();
  indentation_openings_survive_a_refused_allocation();
  a_refused_walk_registration_keeps_its_previous_paths();
  a_full_cactus_only_grows_for_a_new_node();
  reservation_sizes_do_not_wrap();
  a_join_writes_its_parts_where_they_stay();
  a_refused_allocation_frees_what_the_parse_built();
  a_refused_bind_keeps_the_translated_text_past_the_nodes();
  a_stopped_parse_frees_what_it_built();
  a_failed_replacement_keeps_the_published_value_alive();
  a_pending_free_asks_for_no_memory();
  a_grown_out_table_waits_for_no_later_release();
  nested_submissions_need_no_allocation();
  a_refused_allocation_leaves_no_route_to_a_freed_container(false);
  a_refused_allocation_leaves_no_route_to_a_freed_container(true);
  a_refused_document_id_can_be_retried();
  a_refused_name_index_can_be_retried_and_reused();
  a_refused_removal_leaves_no_stale_view();
  a_refused_reference_row_leaves_no_imports();
  a_refused_record_keeps_no_part_of_it();
  a_refused_rehash_keeps_the_checks_reachable();
  a_refused_anchor_list_is_no_anchor();
  a_refused_first_anchor_is_no_anchor();
  a_refused_emission_fails_the_pass();
  a_refused_registration_leaves_no_part_of_it();
  a_refused_scan_still_sets_ready();
  a_refused_reset_keeps_the_document();
  a_refused_trace_region_is_left_out();
  a_refused_name_table_fails_the_record();
  a_refused_batch_reports_every_dropped_tree();
  eviction_needs_no_table_and_a_refused_fill_can_retry();
  a_lookup_makes_no_partition();
  return cursiv::test::report("AllocationFailure_test");
}
