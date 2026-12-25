#pragma once

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace cursiv::detail {

// Keeps the nearest values it is given, up to `limit` (at least 1): 0 is the
// nearest there is, and the first given wins among equals.
template <class T>
class Nearest {
 public:
  explicit Nearest(std::size_t limit) noexcept : _limit(limit) {}

  // Whether a value this far would be kept. Once 0 is not, nothing is.
  [[nodiscard]] bool wants(std::uint64_t distance) const noexcept {
    return _ranks.size() < _limit || distance < _ranks.front().distance;
  }

  // Keeps a wanted value. Once full, gives back the farthest, which it
  // replaces.
  std::optional<T> add(std::uint64_t distance, T value) {
    std::optional<T> replaced;
    std::size_t slot = _values.size();
    if (slot < _limit) {
      _values.push_back(std::move(value));
    } else {
      std::ranges::pop_heap(_ranks);
      slot = _ranks.back().slot;
      _ranks.pop_back();
      replaced = std::exchange(_values[slot], std::move(value));
    }
    _ranks.push_back({distance, _added++, slot});
    std::ranges::push_heap(_ranks);
    return replaced;
  }

  // Gives the kept values away, nearest first.
  [[nodiscard]] std::vector<T> take() {
    std::ranges::sort_heap(_ranks);
    std::vector<T> sorted;
    sorted.reserve(_ranks.size());
    for (const Rank& rank : _ranks)
      sorted.push_back(std::move(_values[rank.slot]));
    return sorted;
  }

 private:
  struct Rank {
    std::uint64_t distance;
    std::size_t order;
    std::size_t slot;
    auto operator<=>(const Rank&) const = default;
  };

  std::size_t _limit;
  std::size_t _added = 0;
  // A value keeps its slot; only its rank moves in the heap, farthest on top.
  std::vector<T> _values;
  std::vector<Rank> _ranks;
};

}  // namespace cursiv::detail
