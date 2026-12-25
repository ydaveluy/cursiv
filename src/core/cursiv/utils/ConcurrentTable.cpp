#include "cursiv/utils/ConcurrentTable.hpp"

#include <algorithm>
#include <cassert>
#include <mutex>
#include <new>

#if defined(__linux__)
#include <linux/membarrier.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace cursiv::detail {

namespace {

// Every running thread of the process passes a full fence: what a reader
// published with a plain store is then visible, and what it loads next sees
// what was taken out of reach before.
bool register_fence() noexcept {
#if defined(__linux__) && defined(SYS_membarrier)
  return syscall(SYS_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED, 0,
                 0) == 0;
#else
  return false;
#endif
}

// False when the system refused: nothing may then be freed on its strength.
bool fence_every_thread() noexcept {
#if defined(__linux__) && defined(SYS_membarrier)
  return syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0, 0) == 0;
#else
  return false;
#endif
}

const bool fenced = register_fence();

}  // namespace

struct TableEpochs::State {
  std::mutex mutex;
  // Under the lock: a reader that joins after a scan sees what was out of
  // reach before it.
  Reader* readers = nullptr;
  // Oldest first: each is released under the lock with a later epoch, so
  // what may be freed is always a prefix, and a reader that stays long
  // costs a collection a look at the front, not a pass over the whole list.
  PendingFree* oldest = nullptr;
  PendingFree* newest = nullptr;
  // What was released below this epoch came before a finished fence: any
  // later scan judges it without another.
  std::uint64_t fencedBelow = 0;

  // The oldest epoch a reader publishes.
  [[nodiscard]] std::uint64_t floor() const noexcept {
    std::uint64_t floor = kIdle;
    for (const Reader* r = readers; r != nullptr; r = r->next)
      floor = std::min(floor, r->epoch.load(std::memory_order_seq_cst));
    return floor;
  }

  // Under the lock: takes off the list what was released before the oldest
  // epoch a reader still publishes, and returns it, oldest first. The
  // caller frees it once the lock is gone. It fences only when a release no
  // fence has covered may be free.
  PendingFree* collectLocked() noexcept {
    if (oldest == nullptr) return nullptr;
    std::uint64_t below = floor();
    if (fenced) {
      if (below > fencedBelow && newest->epoch >= fencedBelow) {
        const std::uint64_t now = current.load(std::memory_order_relaxed);
        if (fence_every_thread()) {
          fencedBelow = now;
          below = floor();
        }
      }
      below = std::min(below, fencedBelow);
    }
    if (oldest->epoch >= below) return nullptr;
    PendingFree* const due = oldest;
    PendingFree* last = due;
    while (last->next != nullptr && last->next->epoch < below)
      last = last->next;
    oldest = last->next;
    if (oldest == nullptr) newest = nullptr;
    last->next = nullptr;
    return due;
  }

  // Each record lives in what it frees: the next one is read first.
  static void freeAll(PendingFree* due) noexcept {
    while (due != nullptr) {
      PendingFree* const next = due->next;
      due->free(due->object);
      due = next;
    }
  }
};

// Built in place and never destroyed: the first reader asks for no memory,
// and a thread that ends after static destruction still finds the list.
TableEpochs::State& TableEpochs::state() noexcept {
  alignas(State) static unsigned char storage[sizeof(State)];
  static auto* const s = new (storage) State;
  return *s;
}

const bool TableEpochs::asymmetric = fenced;
constinit thread_local TableEpochs::Reader TableEpochs::reader{};

// Takes the thread's reader off the list as the thread ends, and marks it as
// ending: a guard taken later, from another thread-local destructor, joins the
// list for its stay alone.
struct TableEpochs::Release {
  bool armed = false;
  ~Release() {
    Reader& s = reader;
    // A guard lasts one call of a table, and thread-local destructors do not
    // nest: none is alive here.
    assert(s.depth == 0);
    s.onLeave |= kUnlist;
    if (s.listed) unlist(s);
  }
};
thread_local TableEpochs::Release TableEpochs::release;

void TableEpochs::list(Reader& s) noexcept {
  // Past its thread-local destructors `release` is gone: the guard takes the
  // reader off the list, as it leaves.
  if ((s.onLeave & kUnlist) == 0) release.armed = true;
  State& all = state();
  const std::scoped_lock lock(all.mutex);
  s.previous = nullptr;
  s.next = all.readers;
  if (s.next != nullptr) s.next->previous = &s;
  all.readers = &s;
  s.listed = true;
}

void TableEpochs::unlist(Reader& s) noexcept {
  State& all = state();
  const std::scoped_lock lock(all.mutex);
  (s.previous != nullptr ? s.previous->next : all.readers) = s.next;
  if (s.next != nullptr) s.next->previous = s.previous;
  s.listed = false;
}

// The collection is taken off first: a value it frees may read and release
// in turn.
void TableEpochs::leave(Reader& s) noexcept {
  if ((s.onLeave & kUnlist) != 0) unlist(s);
  if ((s.onLeave & kCollect) != 0) {
    s.onLeave &= static_cast<std::uint8_t>(~kCollect);
    collect();
  }
}

void TableEpochs::freeLater(PendingFree& record, void* object,
                            void (*free)(void*)) noexcept {
  State& s = state();
  // This thread's own guard may hold `object`: its outermost one collects.
  Reader& r = reader;
  assert(r.depth != 0);
  r.onLeave |= kCollect;
  const std::scoped_lock lock(s.mutex);
  // The epoch moves on: a reader that reads the new one entered after
  // `object` left its reach, and its acquire makes that visible.
  const std::uint64_t now = current.fetch_add(1, std::memory_order_seq_cst);
  record = PendingFree{nullptr, object, free, now};
  if (s.newest != nullptr)
    s.newest->next = &record;
  else
    s.oldest = &record;
  s.newest = &record;
}

void TableEpochs::collect() noexcept {
  State& s = state();
  PendingFree* due = nullptr;
  {
    const std::scoped_lock lock(s.mutex);
    due = s.collectLocked();
  }
  // Freed outside the lock: a value's destructor may release in turn.
  State::freeAll(due);
}

}  // namespace cursiv::detail
