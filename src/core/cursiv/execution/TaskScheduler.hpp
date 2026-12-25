#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <memory>
#include <ranges>
#include <span>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"

// A parallel-for over a pool of workers. The pool is only forward-declared, so
// users do not compile thread headers.

namespace cursiv {

namespace detail {
class WorkerPool;
}  // namespace detail

class TaskScheduler {
 public:
  explicit TaskScheduler(std::size_t workerCount = defaultWorkerCount());
  ~TaskScheduler() noexcept;
  TaskScheduler(const TaskScheduler&) = delete;
  TaskScheduler& operator=(const TaskScheduler&) = delete;

  // One fewer than the hardware, so the submitting thread is not
  // oversubscribed. Zero on a single core, where everything below runs inline.
  [[nodiscard]] static std::size_t defaultWorkerCount() noexcept;

  // Runs inline for a single item or a range without a size or random access.
  // Calls may nest, but not start while a reference resolves: a task that reads
  // the same reference would never end. The first exception takes priority over
  // cancellation and is rethrown after every part has finished.
  template <class Range, class F>
  void parallelFor(const CancellationToken& token, Range&& range, F&& task);

  // Runs start at multiples of minRun. The last run takes the remainder.
  [[nodiscard]] static constexpr std::size_t runCount(std::size_t size,
                                                      std::size_t minRun) {
    assert(minRun > 0 && "a run holds at least one item");
    return size == 0 ? 0 : std::max<std::size_t>(1, size / minRun);
  }

  // The task takes a span and its zero-based run index.
  // A single run stays on the calling thread.
  template <class T, class F>
  void parallelFor(const CancellationToken& token, std::span<T> items,
                   std::size_t minRun, F&& task);

  [[nodiscard]] std::size_t workerCount() const noexcept;

 private:
  // Precondition: `count > 1` and a live pool.
  void parallelForIndexed(const CancellationToken& token, std::size_t count,
                          cursiv::FunctionRef<void(std::size_t)> body);

  std::unique_ptr<detail::WorkerPool> _pool;  // null when there are no workers
};

template <class Range, class F>
void TaskScheduler::parallelFor(const CancellationToken& token, Range&& range,
                                F&& task) {
  throwIfCancelled(token);
  // One iterator, never copied: an input range's may only move.
  auto current = std::ranges::begin(range);
  const auto end = std::ranges::end(range);

  if constexpr (std::ranges::random_access_range<Range> &&
                std::ranges::sized_range<Range>) {
    const auto count = static_cast<std::size_t>(std::ranges::size(range));
    if (count == 0) return;
    if (_pool != nullptr && count > 1) {
      parallelForIndexed(token, count, [&](std::size_t index) {
        task(*(current + static_cast<std::ptrdiff_t>(index)));
      });
      return;
    }
  }

  // The inline path polls rather than testing per item: the token is an atomic
  // load, which a tight range of cheap bodies would feel.
  std::size_t polls = 0;
  for (; current != end; ++current) {
    if ((polls++ & 0x3f) == 0) throwIfCancelled(token);
    task(*current);
  }
  throwIfCancelled(token);
}

template <class T, class F>
void TaskScheduler::parallelFor(const CancellationToken& token,
                                std::span<T> items, std::size_t minRun,
                                F&& task) {
  const auto runs = runCount(items.size(), minRun);
  parallelFor(token, std::views::iota(std::size_t{0}, runs),
              [&](std::size_t run) {
                const std::span<T> rest = items.subspan(run * minRun);
                task(run + 1 == runs ? rest : rest.first(minRun), run);
              });
}

}  // namespace cursiv
