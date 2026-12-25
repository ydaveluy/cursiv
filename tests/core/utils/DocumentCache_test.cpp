// A cache with one partition a document, dropped at its update, state or
// deletion.

#include "cursiv/utils/DocumentCache.hpp"

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/ConcurrentTable.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/SimpleCache.hpp"
#include "cursiv/utils/WorkspaceCache.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/PendingTables.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace {

using support::while_another_thread_reads;

using World = support::CoreWorkspace;

// A first read of a document may grow the cache's table and collect; a
// value freed then may read the same cache.
void a_cleared_value_can_read_a_growing_document_cache() {
  World world;
  cursiv::DocumentCache<int, int> cache(world.shared);
  int observed = 0;
  cursiv::SimpleCache<std::shared_ptr<int>> holder;
  (void)holder.get([&] {
    return std::shared_ptr<int>(new int(0), [&](int* value) {
      delete value;
      observed = cache.get(cursiv::DocumentId{100000}, 0, [] { return 9; });
    });
  });
  cursiv::detail::ConcurrentTable<int, int> reader;
  int one = 1;
  CHECK(reader.insert(reader.generation(), 1, one).has_value());
  while_another_thread_reads(reader, [&] { holder.clear(); });
  CHECK(observed == 0);
  for (std::uint32_t d = 1; d <= 64 && observed == 0; ++d)
    (void)cache.get(cursiv::DocumentId{d}, 0, [] { return 1; });
  CHECK(observed == 9);
}

// A cache built before the builder exists would never be emptied: refused.
void a_cache_needs_the_builder_that_empties_it() {
  cursiv::SharedCoreServices bare;
  CHECK(support::throws<std::logic_error>(
      [&] { const cursiv::WorkspaceCache<int> cache(bare); }));
  CHECK(support::throws<std::logic_error>(
      [&] { const cursiv::DocumentCache<int, int> cache(bare); }));
}

// Value-only caches do not ask their answer to be hashable. In particular,
// constructing the default std::hash for this ordinary aggregate is disabled.
struct UnhashedValue {
  int number;
};

static_assert(!std::is_default_constructible_v<std::hash<UnhashedValue>>);

// Each document owns one answer. Looking without a provider never computes,
// and kNoDocument always computes an uncached local answer, including borrows.
void a_document_value_is_partitioned_and_can_be_read_without_computing() {
  World world;
  cursiv::DocumentCache<UnhashedValue> cache(world.shared);
  const cursiv::DocumentId a{1}, b{2};
  int computed = 0;
  const auto provider = [&] { return UnhashedValue{++computed}; };
  CHECK(!cache.get(a).has_value());
  CHECK(!cache.get(cursiv::kNoDocument).has_value());
  CHECK(cache.get(a, provider).number == 1);
  cache.withValue(a, provider,
                  [](const UnhashedValue& value) { CHECK(value.number == 1); });
  CHECK(cache.get(b, provider).number == 2);
  CHECK(cache.get(a)->number == 1);
  CHECK(computed == 2);
  cache.clear(a);
  CHECK(!cache.get(a).has_value());
  CHECK(cache.get(b)->number == 2);
  cache.withValue(a, provider,
                  [](const UnhashedValue& value) { CHECK(value.number == 3); });
  cache.clear();
  CHECK(!cache.get(a).has_value());
  CHECK(!cache.get(b).has_value());
  CHECK(cache.get(a, provider).number == 4);
  CHECK(cache.get(cursiv::kNoDocument, provider).number == 5);
  CHECK(cache.get(cursiv::kNoDocument, provider).number == 6);
  cache.withValue(cursiv::kNoDocument, provider,
                  [&](const UnhashedValue& value) {
                    CHECK(value.number == 7);
                    CHECK(!cache.get(cursiv::kNoDocument).has_value());
                  });
  cache.clear(cursiv::kNoDocument);
  CHECK(cache.get(a)->number == 4);
  CHECK(computed == 7);

  cursiv::DocumentCache<const int*> nullable(world.shared);
  CHECK(nullable.get(a, []() -> const int* { return nullptr; }) == nullptr);
  const auto found = nullable.get(a);
  CHECK(found.has_value());
  CHECK(*found == nullptr);

  cursiv::DocumentCache<std::shared_ptr<int>> owned(world.shared);
  (void)owned.get(a, [] { return std::make_shared<int>(42); });
  owned.withValue(
      a, [] { return std::make_shared<int>(0); },
      [](const std::shared_ptr<int>& value) {
        CHECK(*value == 42);
        CHECK(value.use_count() == 1);
      });
}

// A change clears an unstaged answer when the update is reported, and a staged
// one as its document goes back, then again when it reaches the cache's state.
// A deletion clears either at once; the other document keeps its answer.
void document_values_follow_updates_states_and_deletions() {
  for (const cursiv::DocumentState eviction :
       {cursiv::DocumentState::Linked,
        cursiv::DocumentState::IndexedReferences}) {
    World world;
    const cursiv::DocumentId own =
        world.built("file:///a.ws", "datatype A\n")->id;
    const cursiv::DocumentId other =
        world.built("file:///b.ws", "datatype B\n")->id;
    cursiv::DocumentCache<int> plain(world.shared);
    cursiv::DocumentCache<int> staged(world.shared, eviction);
    CHECK(plain.get(own, [] { return 11; }) == 11);
    CHECK(plain.get(other, [] { return 12; }) == 12);
    CHECK(staged.get(own, [] { return 21; }) == 21);
    CHECK(staged.get(other, [] { return 22; }) == 22);

    int before = 0, reached = 0;
    const auto observe = [&](const cursiv::Document& document,
                             cursiv::DocumentState state) {
      if (document.id != own) return;
      if (state == static_cast<cursiv::DocumentState>(
                       static_cast<unsigned>(eviction) - 1)) {
        CHECK(!plain.get(own).has_value());
        CHECK(!staged.get(own).has_value());
        CHECK(staged.get(own, [] { return 24; }) == 24);
        ++before;
      }
      if (state == eviction) {
        CHECK(!staged.get(own).has_value());
        ++reached;
      }
    };
    const support::Listening listening(*world.shared.documentBuilder,
                                       {.documentPhase = observe});
    const std::string_view changed[] = {"file:///a.ws"};
    world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
    CHECK(before == 1);
    CHECK(reached == 1);
    CHECK(!plain.get(own).has_value());
    CHECK(!staged.get(own).has_value());
    CHECK(plain.get(other) == 12);
    CHECK(staged.get(other) == 22);
    CHECK(plain.get(own, [] { return 13; }) == 13);
    CHECK(staged.get(own, [] { return 23; }) == 23);
    world.shared.documentBuilder->update({}, changed, cursiv::kNoCancel);
    CHECK(!plain.get(own).has_value());
    CHECK(!staged.get(own).has_value());
    CHECK(plain.get(other) == 12);
    CHECK(staged.get(other) == 22);
    CHECK(reached == 1);  // a deleted document reaches no state
  }
}

// `b` reads `a`: the change of `a` sends `b` back to `ComputedScopes`, its tree
// kept. What a staged cache held for `b` may point into the old `a`, so it is
// gone before the rebuild lets a reader in, whatever state `b` stood at.
void a_staged_value_goes_when_its_document_goes_back() {
  for (const cursiv::DocumentState eviction :
       {cursiv::DocumentState::Linked,
        cursiv::DocumentState::IndexedReferences}) {
    World world;
    const cursiv::DocumentId a =
        world.built("file:///a.ws", "datatype A\n")->id;
    cursiv::Document* const b =
        world.built("file:///b.ws", "entity B { x: A }\n");
    cursiv::DocumentCache<int> perDocument(world.shared, eviction);
    cursiv::WorkspaceCache<int> whole(world.shared, eviction);

    // Told as `a` is parsed again, while `b` waits below the state.
    int told = 0;
    const auto observe = [&](const cursiv::Document& document,
                             cursiv::DocumentState state) {
      if (document.id != a || state != cursiv::DocumentState::Parsed) return;
      CHECK(!perDocument.get(b->id).has_value());
      CHECK(whole.get([] { return 2; }) == 2);
      ++told;
    };
    const support::Listening listening(*world.shared.documentBuilder,
                                       {.documentPhase = observe});
    const std::string_view changed[] = {"file:///a.ws"};

    // From the state the build left `b` at.
    CHECK(perDocument.get(b->id, [] { return 1; }) == 1);
    CHECK(whole.get([] { return 1; }) == 1);
    world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
    CHECK(told == 1);

    // From `ComputedScopes`, where `b` stays: its value may still read `a`.
    world.shared.documentBuilder->resetToState(
        *b, cursiv::DocumentState::ComputedScopes);
    CHECK(perDocument.get(b->id, [] { return 1; }) == 1);
    CHECK(whole.get([] { return 1; }) == 1);
    world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
    CHECK(told == 2);
  }
}

// A listener of the update of `a` sends `b` back to `Changed`: `b` is parsed
// again though the update never names it, and what a cache without a state
// held for it read the tree that went.
void a_value_goes_with_the_tree_it_read() {
  World world;
  world.built("file:///a.ws", "datatype A\n");
  cursiv::Document* const b = world.built("file:///b.ws", "datatype B\n");
  cursiv::DocumentCache<int> cache(world.shared);
  CHECK(cache.get(b->id, [] { return 1; }) == 1);
  const support::Listening listening(
      *world.shared.documentBuilder, {.update = [&](auto, auto) {
        world.shared.documentBuilder->resetToState(
            *b, cursiv::DocumentState::Changed);
      }});
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(!cache.get(b->id).has_value());
}

// One partition's clear must not reject another's pending provider. Clearing
// the provider's own partition does reject its publication, while still
// returning its computed value to that caller.
void document_value_providers_are_invalidated_only_by_their_partition() {
  World world;
  cursiv::DocumentCache<int> cache(world.shared);
  const cursiv::DocumentId a{1}, b{2};
  CHECK(cache.get(b, [] { return 20; }) == 20);
  std::barrier computing(2), resume(2);
  for (int round = 1; round <= 2; ++round) {
    cache.clear(a);
    int previous = 0;
    std::thread provider([&] {
      previous = cache.get(a, [&] {
        computing.arrive_and_wait();
        resume.arrive_and_wait();
        return round;
      });
    });
    computing.arrive_and_wait();
    cache.clear(round == 1 ? b : a);
    resume.arrive_and_wait();
    provider.join();
    CHECK(previous == round);
    if (round == 1) {
      CHECK(cache.get(a) == 1);
      CHECK(!cache.get(b).has_value());
      CHECK(cache.get(b, [] { return 21; }) == 21);
    } else {
      CHECK(!cache.get(a).has_value());
      CHECK(cache.get(b) == 21);
    }
  }
}

void a_failed_subscription_leaves_no_listener() {
  struct ThrowingBuilder : cursiv::DefaultDocumentBuilder {
    using cursiv::DefaultDocumentBuilder::DefaultDocumentBuilder;
    mutable int live = 0;

    cursiv::Subscription onBuildPhase(cursiv::DocumentState,
                                      cursiv::BuildPhaseListener) override {
      return counted();
    }
    cursiv::Subscription onReset(cursiv::DocumentResetListener) override {
      return counted();
    }
    cursiv::Subscription onDocumentPhase(
        cursiv::DocumentState, cursiv::DocumentPhaseListener) override {
      throw std::runtime_error("subscription");
    }
    cursiv::Subscription onUpdate(cursiv::DocumentUpdateListener) override {
      throw std::runtime_error("subscription");
    }

   private:
    cursiv::Subscription counted() const {
      ++live;
      return {this, [this](const void*) { --live; }};
    }
  };

  cursiv::SharedCoreServices shared;
  auto builder = std::make_unique<ThrowingBuilder>(shared);
  const auto* const tracked = builder.get();
  shared.documentBuilder = std::move(builder);
  CHECK(support::throws<std::runtime_error>(
      [&] { cursiv::WorkspaceCache<int, int> cache(shared); }));
  CHECK(tracked->live == 0);
  CHECK(support::throws<std::runtime_error>(
      [&] { cursiv::WorkspaceCache<int> cache(shared); }));
  CHECK(tracked->live == 0);

  CHECK(support::throws<std::runtime_error>([&] {
    cursiv::DocumentCache<int, int> cache(shared,
                                          cursiv::DocumentState::Linked);
  }));
  CHECK(tracked->live == 0);
  CHECK(support::throws<std::runtime_error>([&] {
    cursiv::DocumentCache<int> cache(shared, cursiv::DocumentState::Linked);
  }));
  CHECK(tracked->live == 0);
}

// Partitioned by document: one document's rebuild empties its own entries and
// nobody else's; `Validated` is refused as an eviction state.
void a_document_cache_evicts_per_document() {
  World world;
  cursiv::Document* const a = world.built("file:///a.ws", "datatype A\n");
  cursiv::Document* const b = world.built("file:///b.ws", "datatype B\n");
  cursiv::DocumentCache<int, int> cache(world.shared);
  int computed = 0;
  const auto provider = [&] { return ++computed; };
  CHECK(cache.get(a->id, 1, provider) == 1);
  CHECK(cache.get(b->id, 1, provider) == 2);
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(cache.get(a->id, 1, provider) == 3);  // a's entry died with a
  CHECK(cache.get(b->id, 1, provider) == 2);  // b's survived

  CHECK(support::throws<std::invalid_argument>([&] {
    cursiv::DocumentCache<int, int> bad(world.shared,
                                        cursiv::DocumentState::Validated);
  }));
}

// A hit never recomputes, a document's entries are its own, and no document
// at all is never cached.
void a_document_cache_hits_per_document() {
  World world;
  cursiv::DocumentCache<int, int> cache(world.shared);
  const cursiv::DocumentId a{1};
  const cursiv::DocumentId b{2};
  int computed = 0;
  const auto provider = [&] { return ++computed; };
  CHECK(cache.get(a, 1, provider) == 1);
  CHECK(cache.get(a, 1, provider) == 1);
  CHECK(cache.get(a, 2, provider) == 2);
  CHECK(cache.get(b, 1, provider) == 3);
  cache.clear(a);
  CHECK(cache.get(a, 1, provider) == 4);
  CHECK(cache.get(b, 1, provider) == 3);
  cache.clear();
  CHECK(cache.get(b, 1, provider) == 5);
  CHECK(cache.get(cursiv::kNoDocument, 1, provider) == 6);
  CHECK(cache.get(cursiv::kNoDocument, 1, provider) == 7);
}

// What the standard maps accept as a hash and an equality is enough: one that
// can be copied but not swapped, or one whose assignment throws, still lets a
// document be cleared and cached again.
struct SaltedHash {
  const std::size_t salt = 7;
  std::size_t operator()(int key) const noexcept {
    return std::hash<int>{}(key) ^ salt;
  }
};

struct ThrowingAssignEqual {
  ThrowingAssignEqual() = default;
  ThrowingAssignEqual(const ThrowingAssignEqual&) = default;
  ThrowingAssignEqual& operator=(const ThrowingAssignEqual&) {
    throw std::runtime_error("assigned");
  }
  bool operator()(int a, int b) const noexcept { return a == b; }
};

void a_document_cache_clears_with_any_hash() {
  World world;
  cursiv::DocumentCache<int, int, SaltedHash> salted(world.shared);
  cursiv::DocumentCache<int, int, std::hash<int>, ThrowingAssignEqual> throwing(
      world.shared);
  const cursiv::DocumentId a{1};
  int computed = 0;
  const auto provider = [&] { return ++computed; };
  CHECK(salted.get(a, 1, provider) == 1);
  salted.clear(a);
  CHECK(salted.get(a, 1, provider) == 2);
  CHECK(throwing.get(a, 1, provider) == 3);
  CHECK(!support::throws<std::runtime_error>([&] { throwing.clear(a); }));
  CHECK(throwing.get(a, 1, provider) == 4);
  CHECK(throwing.get(a, 1, provider) == 4);
}

// A value computed across a removal of its document answers its caller but
// stays out of the cache. Each provider removes while it runs, so the race is
// played the same way every time.
void a_document_cache_keeps_out_what_a_clear_overtakes() {
  World world;
  cursiv::DocumentCache<int, int> cache(world.shared);
  const cursiv::DocumentId a{1};
  // Its own document cleared, before it has any entry.
  CHECK(cache.get(a, 1, [&] {
    cache.clear(a);
    return 1;
  }) == 1);
  CHECK(cache.get(a, 1, [] { return 2; }) == 2);
  // Everything cleared, then the document cached again: the value still
  // describes what was cleared. A document never cleared on its own, so a
  // count of its clears alone would not tell.
  const cursiv::DocumentId b{2};
  CHECK(cache.get(b, 3, [&] {
    cache.clear();
    CHECK(cache.get(b, 4, [] { return 40; }) == 40);
    return 3;
  }) == 3);
  CHECK(cache.get(b, 3, [] { return 30; }) == 30);
  CHECK(cache.get(b, 4, [] { return 0; }) == 40);
}

// The same for a deletion, with and without an eviction state, and with the
// document cached again before the value is done.
void a_document_cache_keeps_out_what_a_deletion_overtakes() {
  World world;
  const cursiv::DocumentId id = world.built("file:///a.ws", "datatype A\n")->id;
  cursiv::DocumentCache<int, int> plain(world.shared);
  cursiv::DocumentCache<int, int> staged(world.shared,
                                         cursiv::DocumentState::Linked);
  const std::string_view gone[] = {"file:///a.ws"};
  const int seen = plain.get(id, 1, [&] {
    return staged.get(id, 1, [&] {
      world.shared.documentBuilder->update({}, gone, cursiv::kNoCancel);
      CHECK(plain.get(id, 2, [] { return 20; }) == 20);
      CHECK(staged.get(id, 2, [] { return 20; }) == 20);
      return 1;
    });
  });
  CHECK(seen == 1);
  CHECK(plain.get(id, 1, [] { return 2; }) == 2);
  CHECK(staged.get(id, 1, [] { return 2; }) == 2);
}

// Documents may share a lock, but a clear of one costs no other document its
// computation, whatever the distance between their ids.
void a_document_cache_keeps_what_a_neighbours_clear_does_not_touch() {
  World world;
  cursiv::DocumentCache<int, int> cache(world.shared);
  constexpr std::uint32_t kOwn = 1;
  for (std::uint32_t other = 0; other < 1024; ++other) {
    if (other == kOwn) continue;
    const auto key = static_cast<int>(other);
    CHECK(cache.get(cursiv::DocumentId{kOwn}, key, [&] {
      cache.clear(cursiv::DocumentId{other});
      return key;
    }) == key);
    CHECK(cache.get(cursiv::DocumentId{kOwn}, key, [] { return -1; }) == key);
  }
}

// Readers and clearers at once, on far and neighbouring documents: a read
// never answers from before a clear that ended before it began.
void a_document_cache_never_answers_from_before_a_finished_clear() {
  World world;
  cursiv::DocumentCache<int, std::uint64_t> cache(world.shared);
  constexpr std::uint32_t kDocuments = 6;
  const auto id = [](std::uint32_t d) {
    return cursiv::DocumentId{d % 2 == 0 ? d * 64 : d};
  };
  std::array<std::atomic<std::uint64_t>, kDocuments> clears{};
  std::array<std::atomic<std::uint64_t>, kDocuments> finished{};
  const auto raise = [](std::atomic<std::uint64_t>& to, std::uint64_t value) {
    auto at = to.load();
    while (at < value && !to.compare_exchange_weak(at, value)) {
    }
  };
  std::atomic<bool> stop{false};
  std::atomic<int> stale{0};
  std::vector<std::thread> threads;
  for (std::uint32_t t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      std::uint32_t d = t;
      int key = 0;
      while (!stop.load()) {
        d = (d + 1) % kDocuments;
        key = (key + 1) % 8;
        const std::uint64_t floor = finished[d].load();
        const std::uint64_t value =
            cache.get(id(d), key, [&] { return clears[d].load(); });
        if (value < floor) ++stale;
      }
    });
  for (std::uint32_t t = 0; t < 2; ++t)
    threads.emplace_back([&, t] {
      std::uint32_t d = t;
      for (std::uint64_t round = 1; !stop.load(); ++round) {
        d = (d + 1) % kDocuments;
        if (round % 16 == 0) {
          std::array<std::uint64_t, kDocuments> due{};
          for (std::uint32_t i = 0; i < kDocuments; ++i) due[i] = ++clears[i];
          cache.clear();
          for (std::uint32_t i = 0; i < kDocuments; ++i)
            raise(finished[i], due[i]);
        } else {
          const std::uint64_t due = ++clears[d];
          cache.clear(id(d));
          raise(finished[d], due);
        }
      }
    });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  stop = true;
  for (auto& thread : threads) thread.join();
  CHECK(stale.load() == 0);
}

}  // namespace

int main() {
  a_cleared_value_can_read_a_growing_document_cache();
  a_cache_needs_the_builder_that_empties_it();
  a_document_value_is_partitioned_and_can_be_read_without_computing();
  document_values_follow_updates_states_and_deletions();
  a_staged_value_goes_when_its_document_goes_back();
  a_value_goes_with_the_tree_it_read();
  document_value_providers_are_invalidated_only_by_their_partition();
  a_failed_subscription_leaves_no_listener();
  a_document_cache_evicts_per_document();
  a_document_cache_hits_per_document();
  a_document_cache_clears_with_any_hash();
  a_document_cache_keeps_out_what_a_clear_overtakes();
  a_document_cache_keeps_out_what_a_deletion_overtakes();
  a_document_cache_keeps_what_a_neighbours_clear_does_not_touch();
  a_document_cache_never_answers_from_before_a_finished_clear();
  return cursiv::test::report("DocumentCache_test");
}
