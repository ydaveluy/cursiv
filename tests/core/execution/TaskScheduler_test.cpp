// The parallel-for contract: every index runs once, the call returns after
// the last body, the first exception is rethrown, cancellation stops the rest,
// and a body may nest another run.

#include "cursiv/execution/TaskScheduler.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <iterator>
#include <limits>
#include <list>
#include <numeric>
#include <ranges>
#include <span>
#include <sstream>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/execution/WorkerPool.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/Throws.hpp"

namespace {

// Four workers whatever the machine, so the tests below run the same on a
// laptop and on a build farm.
constexpr std::size_t kWorkers = 4;

std::vector<std::size_t> indices(std::size_t count) {
  std::vector<std::size_t> range(count);
  std::iota(range.begin(), range.end(), std::size_t{0});
  return range;
}

struct AdlRange {
  int* first;
  int* last;

  friend int* begin(const AdlRange& range) { return range.first; }
  friend int* end(const AdlRange& range) { return range.last; }
};

void an_adl_range_runs_inline_and_in_parallel() {
  static_assert(std::ranges::random_access_range<AdlRange>);
  static_assert(std::ranges::sized_range<AdlRange>);
  for (const std::size_t workers : {std::size_t{0}, kWorkers}) {
    cursiv::TaskScheduler tasks{workers};
    int values[] = {1, 2, 3};
    tasks.parallelFor(cursiv::kNoCancel, AdlRange{values, values + 3},
                      [](int& value) { ++value; });
    CHECK(values[0] == 2 && values[1] == 3 && values[2] == 4);
  }
}

// A range read once, through an iterator that only moves, runs inline.
void a_range_read_once_runs_inline() {
  cursiv::TaskScheduler tasks{kWorkers};
  std::istringstream text("1 2 3");
  int sum = 0;
  tasks.parallelFor(cursiv::kNoCancel, std::views::istream<int>(text),
                    [&](int value) { sum += value; });
  CHECK(sum == 6);
}

// The threads of this process, zero where the system does not list them.
std::size_t threads_now() {
  std::error_code unlisted;
  const std::filesystem::directory_iterator threads("/proc/self/task",
                                                    unlisted);
  return static_cast<std::size_t>(std::distance(begin(threads), end(threads)));
}

// A run that is not shared starts no thread. The first test of the file, as a
// joined thread stays listed a moment.
void threads_start_with_the_first_shared_run() {
  const std::size_t before = threads_now();
  if (before == 0) return;
  cursiv::TaskScheduler tasks{kWorkers};
  tasks.parallelFor(cursiv::kNoCancel, indices(1), [](std::size_t) {});
  CHECK(threads_now() == before);
  tasks.parallelFor(cursiv::kNoCancel, indices(2), [](std::size_t) {});
  CHECK(threads_now() >= before + kWorkers);
}

// The core claim: once each, none missed, none twice. A count far above the
// worker count is what makes the slicing do something.
void every_element_runs_exactly_once() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto range = indices(10'000);
  std::vector<std::atomic<int>> seen(range.size());

  tasks.parallelFor(cursiv::kNoCancel, range,
                    [&](std::size_t i) { seen[i].fetch_add(1); });

  bool once = true;
  for (const auto& count : seen) once = once && count.load() == 1;
  CHECK(once);
}

// An empty range is not a degenerate slice, it is no work at all.
void an_empty_range_runs_nothing() {
  cursiv::TaskScheduler tasks{kWorkers};
  const std::vector<std::size_t> range;
  std::atomic<int> calls{0};

  tasks.parallelFor(cursiv::kNoCancel, range, [&](std::size_t) { ++calls; });

  CHECK(calls.load() == 0);
}

// Zero workers is a legitimate answer -- WASI gives it -- and it must still run
// every element, inline.
void a_pool_without_workers_still_runs_everything() {
  cursiv::TaskScheduler tasks{0};
  const auto range = indices(1'000);
  std::atomic<int> calls{0};

  tasks.parallelFor(cursiv::kNoCancel, range, [&](std::size_t) { ++calls; });

  CHECK(tasks.workerCount() == 0);
  CHECK(calls.load() == 1'000);
}

// A worker finishes last, including on the next use of the same pool.
void the_call_returns_after_the_last_body() {
  cursiv::TaskScheduler tasks{1};
  const auto publisher = std::this_thread::get_id();
  std::barrier both(2);
  for (int pass = 0; pass < 4; ++pass) {
    std::atomic<bool> finished{false};
    tasks.parallelFor(cursiv::kNoCancel, indices(2), [&](std::size_t) {
      both.arrive_and_wait();
      if (std::this_thread::get_id() == publisher) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      finished = true;
    });
    CHECK(finished);
  }
}

// The first item blocks until the second starts, which only another thread
// can do: a part holds no item beyond the one it runs. The deadline keeps a
// pool that cannot deliver from hanging.
void the_work_spreads_across_threads() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto range = indices(1'000);
  std::atomic<bool> second{false};
  std::atomic<bool> together{false};

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  tasks.parallelFor(cursiv::kNoCancel, range, [&](std::size_t index) {
    if (index == 1) second.store(true);
    if (index != 0) return;
    while (!second.load() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    together.store(second.load());
  });

  CHECK(together.load());
}

void the_first_exception_is_rethrown() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto range = indices(1'000);

  CHECK(support::throws<std::runtime_error>([&] {
    tasks.parallelFor(cursiv::kNoCancel, range, [](std::size_t i) {
      if (i == 500) throw std::runtime_error("boom");
    });
  }));
}

// Cancellation is cooperative: the remaining items short-circuit rather than
// being torn down, and the call reports it.
void cancellation_short_circuits_the_rest() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto range = indices(20'000);
  std::stop_source source;
  std::atomic<int> calls{0};

  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    tasks.parallelFor(source.get_token(), range, [&](std::size_t) {
      if (calls.fetch_add(1) == 100) source.request_stop();
    });
  }));
}

// What a cancelled or failed run relies on: a body that says stop ends the
// run. No item is handed out after it, and each part makes at most one more
// call before it sees the stop, however many items are left.
void a_stopped_run_hands_out_no_more_items() {
  cursiv::detail::WorkerPool pool{kWorkers};
  constexpr std::size_t kCount = 1'000'000;
  std::atomic<std::size_t> calls{0};
  std::atomic<bool> stopped{false};
  pool.run(kCount, [&](std::size_t) noexcept {
    ++calls;
    if (stopped.load(std::memory_order_relaxed)) return false;
    if (calls.load() > 100) stopped = true;
    return !stopped.load(std::memory_order_relaxed);
  });
  CHECK(calls.load() < 200);

  // At the top of the index range too: claims past the last item never wrap
  // round to the first.
  std::atomic<std::size_t> firsts{0};
  pool.run(std::numeric_limits<std::size_t>::max(),
           [&](std::size_t index) noexcept {
             if (index != 0) return true;
             ++firsts;
             return false;
           });
  CHECK(firsts.load() == 1);
}

void inline_runs_report_cancellation_from_the_last_body() {
  const auto check = [](std::size_t workers, const auto& range) {
    cursiv::TaskScheduler tasks{workers};
    cursiv::CancellationTokenSource source;
    std::size_t calls = 0;
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      tasks.parallelFor(source.get_token(), range, [&](std::size_t) {
        if (++calls == range.size()) source.request_stop();
      });
    }));
    CHECK(calls == range.size());
  };

  check(0, indices(2));
  check(kWorkers, indices(1));
  check(kWorkers, std::list<std::size_t>{0, 1});
}

// Nesting must not deadlock, and the outer count is deliberately above the
// worker count so every worker is inside a body when the inner runs start.
void a_body_may_run_another_parallel_for() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto outer = indices(64);
  const auto inner = indices(64);
  std::atomic<int> calls{0};

  tasks.parallelFor(cursiv::kNoCancel, outer, [&](std::size_t) {
    tasks.parallelFor(cursiv::kNoCancel, inner, [&](std::size_t) { ++calls; });
  });

  CHECK(calls.load() == 64 * 64);
}

// The last cell must still admit a helper. Deeper runs execute inline.
void a_full_pool_of_cells_still_runs_every_body() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto pair = indices(2);
  std::barrier both(2);
  std::atomic<int> calls{0};
  const auto nested = [&](auto&& self, unsigned level) -> void {
    tasks.parallelFor(cursiv::kNoCancel, pair, [&](std::size_t index) {
      ++calls;
      if (level == 32) both.arrive_and_wait();
      if (index == 0 && level < 38) self(self, level + 1);
    });
  };
  nested(nested, 1);
  CHECK(calls == 38 * 2);
}

// Two publishers can share workers without running each other's tasks.
void two_threads_share_one_scheduler() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto range = indices(2'000);
  std::barrier start(2);
  std::array<std::thread::id, 2> publishers;
  std::atomic<bool> crossed{false};
  const auto run = [&](int slot) {
    publishers[slot] = std::this_thread::get_id();
    std::vector<std::atomic<int>> calls(range.size());
    for (int pass = 0; pass < 5; ++pass) {
      start.arrive_and_wait();
      tasks.parallelFor(cursiv::kNoCancel, range, [&](std::size_t i) {
        if (std::this_thread::get_id() == publishers[1 - slot]) crossed = true;
        ++calls[i];
      });
      for (const auto& count : calls) CHECK(count == pass + 1);
    }
  };
  std::thread other(run, 1);
  run(0);
  other.join();
  CHECK(!crossed.load());
}

// A range that is not sized and random-access still runs -- inline.
void a_list_runs_inline() {
  cursiv::TaskScheduler tasks{kWorkers};
  std::list<int> range;
  for (int i = 0; i < 100; ++i) range.push_back(i);
  std::atomic<int> calls{0};
  const auto caller = std::this_thread::get_id();
  std::atomic<bool> offThread{false};
  tasks.parallelFor(cursiv::kNoCancel, range, [&](int) {
    ++calls;
    if (std::this_thread::get_id() != caller) offThread = true;
  });
  CHECK(calls.load() == 100);
  CHECK(!offThread.load());
}

// An exception outranks a pending cancellation: the throw is what comes back.
void an_exception_outranks_cancellation() {
  const auto range = indices(1'000);
  for (const std::size_t workers : {std::size_t{0}, kWorkers}) {
    cursiv::TaskScheduler tasks{workers};
    cursiv::CancellationTokenSource source;
    CHECK(support::throws<std::logic_error>([&] {
      tasks.parallelFor(source.get_token(), range, [&](std::size_t i) {
        if (i != 0) return;
        source.request_stop();
        throw std::logic_error("boom");
      });
    }));
  }
}

// A pool is reused across phases; the second run must not inherit the first's
// exhausted range.
void a_pool_serves_run_after_run() {
  cursiv::TaskScheduler tasks{kWorkers};
  const auto range = indices(500);
  std::atomic<int> calls{0};

  for (int pass = 0; pass < 20; ++pass)
    tasks.parallelFor(cursiv::kNoCancel, range, [&](std::size_t) { ++calls; });

  CHECK(calls.load() == 20 * 500);
}

// A span goes out in runs of at least the minimum, each starting at a multiple
// of it, the last taking the rest. Shorter than two runs, it goes whole to the
// calling thread.
void a_span_goes_out_in_runs_of_at_least_the_minimum() {
  constexpr std::size_t kMin = 4;
  for (const std::size_t workers : {std::size_t{0}, kWorkers}) {
    cursiv::TaskScheduler tasks{workers};
    for (const std::size_t size : {0, 1, 4, 7, 8, 11, 12, 1'000, 1'003}) {
      const auto items = indices(size);
      std::vector<std::atomic<int>> seen(size);
      const auto count = cursiv::TaskScheduler::runCount(size, kMin);
      std::vector<std::pair<std::size_t, std::size_t>> runs(count);
      std::vector<std::thread::id> threads(count);
      tasks.parallelFor(
          cursiv::kNoCancel, std::span(items), kMin,
          [&](std::span<const std::size_t> run, std::size_t index) {
            for (const std::size_t i : run) seen[i].fetch_add(1);
            runs.at(index) = {run.front(), run.size()};
            threads.at(index) = std::this_thread::get_id();
          });
      bool once = true;
      for (const auto& hits : seen) once = once && hits.load() == 1;
      CHECK(once);
      CHECK(count == (size == 0 ? 0 : std::max(size / kMin, std::size_t{1})));
      for (std::size_t i = 0; i < count; ++i) {
        const auto [first, length] = runs[i];
        CHECK(first == i * kMin);
        CHECK(length >= std::min(size, kMin));
        CHECK(length < 2 * kMin);
      }
      if (size < 2 * kMin)
        for (const std::thread::id thread : threads)
          CHECK(thread == std::this_thread::get_id());
    }
  }
}

}  // namespace

int main() {
  threads_start_with_the_first_shared_run();
  an_adl_range_runs_inline_and_in_parallel();
  a_range_read_once_runs_inline();
  every_element_runs_exactly_once();
  an_empty_range_runs_nothing();
  a_pool_without_workers_still_runs_everything();
  the_call_returns_after_the_last_body();
  the_work_spreads_across_threads();
  the_first_exception_is_rethrown();
  cancellation_short_circuits_the_rest();
  a_stopped_run_hands_out_no_more_items();
  inline_runs_report_cancellation_from_the_last_body();
  a_body_may_run_another_parallel_for();
  a_full_pool_of_cells_still_runs_every_body();
  two_threads_share_one_scheduler();
  a_list_runs_inline();
  an_exception_outranks_cancellation();
  a_pool_serves_run_after_run();
  a_span_goes_out_in_runs_of_at_least_the_minimum();
  return cursiv::test::report("TaskScheduler_test");
}
