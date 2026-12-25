#pragma once

#include <atomic>
#include <chrono>
#include <mutex>

#include "cursiv/utils/Cancellation.hpp"

namespace cursiv::detail {

// Readers can abandon the wait independently. Only a complete build is
// published, so another reader can retry after an exception.
template <class Build>
void ensure_index(std::atomic<bool>& ready, std::timed_mutex& mutex,
                  const CancellationToken& token, Build build) {
  if (ready.load(std::memory_order_acquire)) return;
  throwIfCancelled(token);
  std::unique_lock lock(mutex, std::defer_lock);
  while (!lock.try_lock_for(std::chrono::milliseconds(1)))
    throwIfCancelled(token);
  throwIfCancelled(token);
  if (ready.load(std::memory_order_relaxed)) return;
  build();
  ready.store(true, std::memory_order_release);
  throwIfCancelled(token);
}

}  // namespace cursiv::detail
