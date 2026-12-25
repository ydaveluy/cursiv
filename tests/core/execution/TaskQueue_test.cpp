#include "cursiv/execution/TaskQueue.hpp"

#include <atomic>
#include <chrono>
#include <latch>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "cursiv/Check.hpp"

namespace {

using cursiv::detail::TaskQueue;

void one_thread_runs_the_tasks_in_order(std::size_t maxThreads) {
  std::vector<int> ran;
  {
    TaskQueue queue(maxThreads);
    for (int i = 0; i < 100; ++i) queue.add([&ran, i] { ran.push_back(i); });
  }
  CHECK(ran.size() == 100);
  for (int i = 0; i < 100; ++i) CHECK(ran[static_cast<std::size_t>(i)] == i);
}

// Each of them waits for the others: they need a thread each.
void tasks_that_wait_run_together() {
  std::latch together(4);
  TaskQueue queue(4);
  for (int i = 0; i < 4; ++i)
    queue.add([&together] { together.arrive_and_wait(); });
  together.wait();
}

void no_more_threads_than_asked_are_used() {
  std::mutex mutex;
  std::set<std::thread::id> threads;
  std::atomic<int> running = 0;
  std::atomic<int> most = 0;
  {
    TaskQueue queue(3);
    for (int i = 0; i < 50; ++i)
      queue.add([&] {
        const int now = ++running;
        for (int seen = most;
             seen < now && !most.compare_exchange_weak(seen, now);) {
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
        {
          const std::scoped_lock lock(mutex);
          threads.insert(std::this_thread::get_id());
        }
        --running;
      });
  }
  CHECK(most <= 3 && threads.size() <= 3);
  CHECK(!threads.contains(std::this_thread::get_id()));
}

void the_end_runs_what_is_left() {
  std::atomic<int> ran = 0;
  std::latch release(1);
  {
    TaskQueue queue(1);
    queue.add([&] { release.wait(); });
    for (int i = 0; i < 10; ++i) queue.add([&ran] { ++ran; });
    release.count_down();
  }
  CHECK(ran == 10);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  one_thread_runs_the_tasks_in_order(1);
  one_thread_runs_the_tasks_in_order(0);
  tasks_that_wait_run_together();
  no_more_threads_than_asked_are_used();
  the_end_runs_what_is_left();
  return cursiv::test::report("TaskQueue_test");
}
