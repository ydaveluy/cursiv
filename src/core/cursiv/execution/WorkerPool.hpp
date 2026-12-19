#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include "cursiv/execution/AtomicNotifier.hpp"
#include "cursiv/utils/FunctionRef.hpp"

namespace cursiv::detail {

// The publisher and any available workers share one job. A publisher can
// help other jobs while waiting, including inside a nested run.
class WorkerPool {
 public:
  explicit WorkerPool(std::size_t workers);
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
    std::atomic<std::size_t> pending{0};
    std::atomic<bool> asleep{false};
  };

  bool help() noexcept;
  void workerLoop() noexcept;
  void stopAndJoin() noexcept;
  [[nodiscard]] Cell* claimCell(std::size_t parts) noexcept;
  void corun(Cell& cell) noexcept;

  std::array<Cell, 64> _cells;  // One ready bit per cell.
  std::atomic<std::uint64_t> _ready{0};
  std::atomic<bool> _stopping{false};
  std::vector<std::thread> _workers;
  alignas(128) AtomicNotifier _idle;
};

}  // namespace cursiv::detail
