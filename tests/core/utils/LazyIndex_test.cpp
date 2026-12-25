#include "cursiv/utils/LazyIndex.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <stop_token>

#include "cursiv/Check.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/Throws.hpp"

namespace {

// Only an interrupted build needs a retry. A late cancellation stops its
// caller.
void a_stopped_build_is_retried() {
  std::atomic<bool> ready = false;
  std::timed_mutex mutex;
  std::stop_source reader;
  std::promise<void> entered;
  std::unique_lock lock(mutex);
  auto waiting = std::async(std::launch::async, [&] {
    entered.set_value();
    return support::throws<cursiv::OperationCancelled>([&] {
      cursiv::detail::ensure_index(ready, mutex, reader.get_token(), [] {});
    });
  });
  entered.get_future().wait();
  reader.request_stop();
  CHECK(waiting.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
  lock.unlock();
  CHECK(waiting.get() && !ready);

  for (bool finish : {false, true}) {
    std::stop_source builder;
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      cursiv::detail::ensure_index(ready, mutex, builder.get_token(), [&] {
        builder.request_stop();
        if (!finish) cursiv::throwIfCancelled(builder.get_token());
      });
    }));
    CHECK(ready == finish);
  }
  cursiv::detail::ensure_index(ready, mutex, cursiv::kNoCancel,
                               [] { CHECK(false); });
}

}  // namespace

int main() {
  a_stopped_build_is_retried();
  return cursiv::test::report("LazyIndex_test");
}
