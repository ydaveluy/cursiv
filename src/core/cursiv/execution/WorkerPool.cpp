#include "cursiv/execution/WorkerPool.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <thread>

#include "cursiv/utils/AtomicWait.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/Pause.hpp"

namespace cursiv::detail {

namespace {
constexpr std::size_t kSpins = 256;
}  // namespace

void WorkerPool::start() noexcept {
  try {
    for (auto& worker : _workers)
      worker = std::thread([this] { workerLoop(); });
  } catch (...) {
    // The publisher and the threads that did start share the work.
  }
}

WorkerPool::~WorkerPool() noexcept {
  _stopping.store(true, std::memory_order_relaxed);
  _ready.store(1);
  detail::wake_all(_ready);
  for (auto& worker : _workers)
    if (worker.joinable()) worker.join();
}

void WorkerPool::Job::drain() noexcept {
  for (;;) {
    const auto index = next.fetch_add(1, std::memory_order_relaxed);
    if (index >= count) return;
    if (!body(index)) {
      next.store(count, std::memory_order_relaxed);
      return;
    }
  }
}

// A ready bit is a hint. Only a claim on the cell grants access to its job.
bool WorkerPool::help() noexcept {
  for (auto bits = _ready.load(std::memory_order_relaxed); bits;
       bits &= bits - 1) {
    const auto index = std::countr_zero(bits);
    Cell& cell = _cells[index];
    auto left = cell.available.load(std::memory_order_relaxed);
    while (left) {
      if (!cell.available.compare_exchange_weak(left, left - 1,
                                                std::memory_order_acquire))
        continue;
      if (left == 1)
        _ready.fetch_and(~(std::uint32_t{1} << index),
                         std::memory_order_relaxed);
      cell.job->drain();
      // The last helper may still signal after the job has gone.
      if (cell.pending.fetch_sub(1) == 2 && cell.asleep.load())
        detail::wake_one(cell.pending);
      return true;
    }
  }
  return false;
}

void WorkerPool::workerLoop() noexcept {
  std::size_t misses = 0;
  while (!_stopping.load(std::memory_order_relaxed)) {
    if (help()) {
      misses = 0;
    } else if (++misses <= kSpins) {
      detail::pause_once();
    } else {
      misses = 0;
      // Counted before the word is read, as a run sets its bit before it reads
      // the count: one of the two sees the other.
      _asleep.fetch_add(1);
      detail::wait_while_equal(_ready, std::uint32_t{0},
                               std::memory_order_seq_cst);
      _asleep.fetch_sub(1, std::memory_order_relaxed);
    }
  }
}

// Only pool workers help other jobs while waiting for nested runs.
void WorkerPool::corun(Cell& cell) noexcept {
  const bool isWorker =
      std::ranges::find(_workers, std::this_thread::get_id(),
                        &std::thread::get_id) != _workers.end();
  std::size_t misses = 0;
  while (cell.pending.load(std::memory_order_acquire) != 1) {
    if (isWorker && help()) {
      misses = 0;
    } else if (++misses <= kSpins) {
      detail::pause_once();
    } else if (isWorker) {
      std::this_thread::yield();
    } else {
      cell.asleep.store(true);
      for (auto pending = cell.pending.load(); pending != 1;
           pending = cell.pending.load())
        detail::wait_while_equal(cell.pending, pending,
                                 std::memory_order_acquire);
      cell.asleep.store(false, std::memory_order_relaxed);
      return;
    }
  }
}

void WorkerPool::run(std::size_t count,
                     cursiv::FunctionRef<bool(std::size_t)> body) noexcept {
  // Leave room for each part to claim once past the last item.
  const std::size_t parts = std::min(count, _workers.size() + 1);
  Cell* const cell =
      parts > 1 && count <= std::numeric_limits<std::size_t>::max() - parts
          ? claimCell(parts)
          : nullptr;
  if (!cell) {
    for (std::size_t i = 0; i < count; ++i)
      if (!body(i)) break;
    return;
  }
  std::call_once(_started, [this] { start(); });

  Job job{body, count};
  const auto bit = std::uint32_t{1} << (cell - _cells.data());
  cell->job = &job;
  // Set the bit before publishing the job. The last claim clears it.
  _ready.fetch_or(bit);
  cell->available.store(parts - 1, std::memory_order_release);
  if (const auto asleep = _asleep.load(); asleep >= parts)
    for (auto n = parts; --n;) detail::wake_one(_ready);
  else if (asleep)
    detail::wake_all(_ready);
  job.drain();

  // Withdraw unclaimed parts. Each helper keeps one part until it returns.
  const auto unused = cell->available.exchange(0, std::memory_order_relaxed);
  if (unused) {
    _ready.fetch_and(~bit, std::memory_order_relaxed);
    cell->pending.fetch_sub(static_cast<std::uint32_t>(unused),
                            std::memory_order_relaxed);
  }
  if (cell->pending.load(std::memory_order_acquire) != 1) corun(*cell);
  cell->pending.store(0, std::memory_order_release);
}

WorkerPool::Cell* WorkerPool::claimCell(std::size_t parts) noexcept {
  for (Cell& cell : _cells) {
    std::uint32_t free = 0;
    if (cell.pending.compare_exchange_strong(
            free, static_cast<std::uint32_t>(parts), std::memory_order_acquire,
            std::memory_order_relaxed))
      return &cell;
  }
  return nullptr;
}

}  // namespace cursiv::detail
