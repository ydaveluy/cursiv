#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "cursiv/utils/FunctionRef.hpp"

namespace cursiv::detail {

// A publisher shares its job with available workers. Only workers may
// take another job while waiting for their own to finish.
class WorkerPool {
 public:
  // The first shared run starts the threads.
  explicit WorkerPool(std::size_t workers) : _workers(workers) {}
  ~WorkerPool() noexcept;
  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;

  [[nodiscard]] std::size_t workerCount() const noexcept {
    return _workers.size();
  }

  // A false result stops new claims. The body must not throw.
  void run(std::size_t count,
           cursiv::FunctionRef<bool(std::size_t)> body) noexcept;

 private:
  struct Job {
    cursiv::FunctionRef<bool(std::size_t)> body;
    std::size_t count;
    alignas(128) std::atomic<std::size_t> next{0};

    void drain() noexcept;
  };

  // Pending counts the publisher and all helpers, including unclaimed
  // parts. The publisher releases the cell by setting it to zero.
  struct alignas(128) Cell {
    Job* job;
    std::atomic<std::size_t> available{0};
    std::atomic<std::uint32_t> pending{0};
    std::atomic<bool> asleep{false};
  };

  bool help() noexcept;
  void workerLoop() noexcept;
  void start() noexcept;
  [[nodiscard]] Cell* claimCell(std::size_t parts) noexcept;
  void corun(Cell& cell) noexcept;

  // One ready bit per cell. Idle workers sleep on this word: at 32 bits, a run
  // can wake only those it needs.
  std::array<Cell, 32> _cells;
  std::atomic<std::uint32_t> _ready{0};
  std::atomic<bool> _stopping{false};
  std::once_flag _started;
  std::vector<std::thread> _workers;
  alignas(128) std::atomic<std::size_t> _asleep{0};
};

}  // namespace cursiv::detail
