#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace cursiv::detail {

// Independently replaced values share reader stripes. A read may span an
// entire visit, so reclamation stays separate from ConcurrentTable's epochs.
template <class T, std::size_t N>
class Published {
 private:
  // Each stripe counts all active reads, including nested and shared reads.
  struct alignas(128) Stripe {
    std::atomic<std::uint32_t> active{0};
  };
  static constexpr std::size_t kStripes = 64;

 public:
  Published() = default;
  Published(const Published&) = delete;
  Published& operator=(const Published&) = delete;

  // A reader's handle: the value lives exactly as long as it does. A pointer
  // or span kept past its destruction outlives its guarantee.
  class Read {
   public:
    Read(const Published& owner, std::size_t at) noexcept
        : _stripe(&owner.stripeForThisThread()) {
      // Raised before the load below, sequentially consistent so it cannot
      // sink past it. A publisher that reads this stripe as idle has already
      // stored the pointer this load will see.
      _stripe->active.fetch_add(1, std::memory_order_seq_cst);
      // This load joins the same total order as the publisher's store and
      // stripe scan. Acquire alone does not constrain which value it reads
      // relative to sequentially consistent operations on another atomic.
      _value = owner._published[at].load(std::memory_order_seq_cst);
    }
    ~Read() noexcept {
      if (_stripe != nullptr)
        _stripe->active.fetch_sub(1, std::memory_order_release);
    }

    Read(Read&& other) noexcept
        : _stripe(std::exchange(other._stripe, nullptr)),
          _value(std::exchange(other._value, nullptr)) {}
    Read& operator=(Read&&) = delete;
    Read(const Read&) = delete;
    Read& operator=(const Read&) = delete;

    [[nodiscard]] const T* get() const noexcept { return _value; }
    [[nodiscard]] const T* operator->() const noexcept { return _value; }
    [[nodiscard]] const T& operator*() const noexcept { return *_value; }
    explicit operator bool() const noexcept { return _value != nullptr; }

   private:
    Stripe* _stripe;
    const T* _value = nullptr;
  };

  [[nodiscard]] Read read(std::size_t at) const noexcept {
    return Read(*this, at);
  }

  // Replaces what readers see. The previous value is freed here or at a later
  // publication, once no reader can hold it.
  void publish(std::size_t at, std::shared_ptr<const T> value) {
    // Released after the lock: a value's destructor may use this slot.
    Values freed;
    const std::lock_guard lock(_writers);
    // A failed growth leaves the published owner in place.
    auto& live = _live[at];
    if (live != nullptr) {
      _replaced.push_back(std::move(live));
      ++_replacements;
    }
    live = std::move(value);
    // Stored before the stripes are read: the other half of the handshake, and
    // what makes an idle stripe below mean "holds the new value or none".
    _published[at].store(live.get(), std::memory_order_seq_cst);
    collectLocked(freed);
  }

  // Leaves readers with nothing, so the next one rebuilds.
  void clear(std::size_t at) { publish(at, nullptr); }

 private:
  using Values = std::vector<std::shared_ptr<const T>>;

  // Assign stripes round-robin on each thread's first read.
  [[nodiscard]] Stripe& stripeForThisThread() const noexcept {
    static std::atomic<std::size_t> next{0};
    static thread_local const auto index =
        next.fetch_add(1, std::memory_order_relaxed) % kStripes;
    return _stripes[index];
  }

  // Every replacement adds one entry. Only the suffix after the last
  // replacement seen idle by every stripe can still be in use.
  void collectLocked(Values& freed) noexcept {
    if (_replaced.empty()) return;
    std::uint64_t covered = _replacements;
    for (std::size_t at = 0; at < kStripes; ++at) {
      if (_stripes[at].active.load(std::memory_order_seq_cst) == 0)
        _idleAfter[at] = _replacements;
      covered = std::min(covered, _idleAfter[at]);
    }
    const auto held = static_cast<std::size_t>(_replacements - covered);
    const auto end = _replaced.size() - held;
    if (end == _oldest) return;
    if (held == 0) {
      freed.swap(_replaced);
      _oldest = 0;
      return;
    }
    try {
      freed.reserve(end - _oldest);
    } catch (const std::bad_alloc&) {
      return;
    }
    for (; _oldest < end; ++_oldest)
      freed.push_back(std::move(_replaced[_oldest]));
    if (_oldest >= held) {
      _replaced.erase(_replaced.begin(),
                      _replaced.begin() + static_cast<std::ptrdiff_t>(_oldest));
      _oldest = 0;
    }
  }

  mutable std::array<Stripe, kStripes> _stripes;
  std::array<std::atomic<const T*>, N> _published{};
  // Writers are rare -- one per invalidation -- so they may take a lock.
  std::mutex _writers;
  std::array<std::shared_ptr<const T>, N> _live;
  // Oldest first; those before `_oldest` are freed.
  Values _replaced;
  std::size_t _oldest = 0;
  std::uint64_t _replacements = 0;
  // Per stripe, the last release it has been seen idle after; none is 0.
  std::array<std::uint64_t, kStripes> _idleAfter{};
};

}  // namespace cursiv::detail
