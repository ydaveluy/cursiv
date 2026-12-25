#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <latch>
#include <mutex>
#include <random>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include "core/syntax-tree/ConvertGrammars.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "support/Throws.hpp"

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
  DocumentReferences references(kForceMeta, cst);
  references.handles.push_back({&owner, 0, 0, 0});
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
    cancelled = support::throws<OperationCancelled>([&] { force(a, token); });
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
    cancelled =
        support::throws<OperationCancelled>([&] { (void)ref.resolve(); });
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
  CHECK(support::throws<OperationCancelled>(
      [&] { force(outer, stop.get_token()); }));
  CHECK(raw(outer) == RefState::Unresolved);
  release.count_down();
  producer.join();
}

// The answer is stored as by a publisher that missed the observed bit.
void a_reader_that_missed_its_wake_up_sees_the_answer() {
  Resolver resolver;
  Node target;
  Ref ref, outer;
  resolver.one = [&](unsigned) { return ref.get(); };
  auto& access = cursiv::detail::RefAccess::of(ref);
  access.resolver = cursiv::detail::RefAccess::of(outer).resolver = &resolver;
  const std::atomic_ref state(access.state);
  state.store(RefState::Resolving);
  Node* found = nullptr;
  std::jthread reader([&] { found = outer.get(); });
  observed(ref);
  access.node() = &target;
  state.store(RefState::Resolved);
  reader.join();
  CHECK(found == &target);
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

int main() {
  cursiv::test::countExpectations();
  a_cycle_on_one_thread_is_detected();
  rebinding_a_multi_reference_discards_its_previous_targets();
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
  then(an_already_cancelled_wait_never_registers_a_callback_under_lock);
  then(a_reader_that_missed_its_wake_up_sees_the_answer);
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
  return cursiv::test::report("ReferenceResolution_test");
}
