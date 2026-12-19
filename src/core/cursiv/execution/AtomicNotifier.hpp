#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "cursiv/utils/AtomicWait.hpp"

// From Taskflow (taskflow/core/atomic_notifier.hpp), MIT licence:
//   Copyright (c) 2018-2024 Dr. Tsung-Wei Huang, University of Wisconsin.

namespace cursiv::detail {

// The high 32 bits count notifications and the low 32 count registered waiters.
class AtomicNotifier {
 public:
  void notifyN(std::size_t count) noexcept {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    auto state = _state.load(std::memory_order_acquire);
    while (count != 0 && (state & kWaiterMask) != 0) {
      if (!_state.compare_exchange_weak(state, state + kEpochInc,
                                        std::memory_order_acquire))
        continue;
      if (count >= (state & kWaiterMask)) {
        detail::wake_all(_state);
        return;
      }
      detail::wake_one(_state);
      --count;
      state += kEpochInc;
    }
  }

  // Register before rechecking the queues. A notification between the
  // recheck and the sleep changes the epoch and prevents the sleep.
  template <class Ready>
  void wait(Ready ready) noexcept {
    const auto epoch = _state.fetch_add(1, std::memory_order_relaxed) >> 32;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (!ready()) {
      auto state = _state.load(std::memory_order_acquire);
      while ((state >> 32) == epoch) {
        detail::wait_while_equal(_state, state, std::memory_order_acquire);
        state = _state.load(std::memory_order_acquire);
      }
    }
    _state.fetch_sub(1, std::memory_order_seq_cst);
  }

 private:
  static constexpr std::uint64_t kEpochInc = std::uint64_t{1} << 32;
  static constexpr std::uint64_t kWaiterMask = kEpochInc - 1;
  std::atomic<std::uint64_t> _state{0};
};

}  // namespace cursiv::detail
