#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <new>
#include <vector>

#include "cursiv/utils/ConcurrentTable.hpp"

namespace cursiv {

// The names a document looked for past itself, as folded hashes: a collision
// only relinks more. Recorded from any worker that resolves the document.
class ImportedNames {
 public:
  void record(std::uint64_t hash) {
    auto& recent = _recent[hash & (_recent.size() - 1)];
    if (hash != 0 && recent.load(std::memory_order_relaxed) == hash) return;
    auto name = hash;
    // Nothing back means a refused table: the lookup fails, no name is lost.
    if (!_names.insert(_names.generation(), hash, name).has_value())
      throw std::bad_alloc();
    // A cached hit must name an entry already in the table.
    recent.store(hash, std::memory_order_relaxed);
  }

  // Each name once, sorted.
  [[nodiscard]] std::vector<std::uint64_t> snapshot() const;

  // Invalidation excludes readers; cached hits must not cross this reset.
  void clear() noexcept {
    _names.clear(true);
    for (auto& recent : _recent) recent.store(0, std::memory_order_relaxed);
  }

 private:
  // Each hash is its own value: a table hands out values only.
  detail::ConcurrentTable<std::uint64_t, std::uint64_t> _names;
  std::array<std::atomic<std::uint64_t>, 64> _recent{};
};

}  // namespace cursiv
