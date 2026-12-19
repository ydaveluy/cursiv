#pragma once

#include <functional>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include "cursiv/utils/ConcurrentTable.hpp"

namespace cursiv::detail {

// A keyless memo publishes a single immutable value. An empty cache holds
// no slot, even after a clear.
template <class V>
class ConcurrentValue {
  struct Entry {
    TableEpochs::PendingFree pendingFree;
    V value;
  };

 public:
  // Copy the answer under its guard.
  template <class Provider>
  [[nodiscard]] V get(Provider&& provider) const {
    return useOrCompute(std::forward<Provider>(provider),
                        [](const V& value) { return value; });
  }

  // A stored null pointer counts as a hit.
  [[nodiscard]] std::optional<V> find() const {
    const TableEpochs::Guard guard;
    if (const Entry* entry = _slot.current.load()) return entry->value;
    return std::nullopt;
  }

  // The value is valid only during this call. The consumer returns void, so no
  // reference into the slot can escape the guard.
  template <class Provider, class Consumer>
  void withValue(Provider&& provider, Consumer&& consumer) const {
    static_assert(std::is_void_v<std::invoke_result_t<Consumer, const V&>>,
                  "a cache value consumer returns void");
    useOrCompute(std::forward<Provider>(provider),
                 std::forward<Consumer>(consumer));
  }

  void clear() noexcept {
    _slot.clear([](Entry*) {});
  }

 private:
  template <class Provider, class Consumer>
  std::invoke_result_t<Consumer, const V&> useOrCompute(
      Provider&& provider, Consumer&& consumer) const {
    {
      const TableEpochs::Guard guard;
      if (const Entry* entry = _slot.current.load())
        return std::invoke(std::forward<Consumer>(consumer), entry->value);
    }
    const auto before = _slot.generation.load();
    V computed = std::invoke(std::forward<Provider>(provider));
    {
      const TableEpochs::Guard guard;
      const Entry* entry = _slot.getOrCreate(before, [&] {
        return new (std::nothrow) Entry{{}, std::move(computed)};
      });
      if (entry)
        return std::invoke(std::forward<Consumer>(consumer), entry->value);
    }
    // A clear or allocation failure leaves the caller its own answer.
    return std::invoke(std::forward<Consumer>(consumer),
                       std::as_const(computed));
  }

  static void destroy(void* object) { delete static_cast<Entry*>(object); }
  mutable TableEpochs::Storage<Entry, destroy> _slot;
};

}  // namespace cursiv::detail
