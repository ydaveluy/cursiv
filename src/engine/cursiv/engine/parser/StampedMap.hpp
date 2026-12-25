#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace cursiv::engine {

// Scratch entries for one search. A new stamp clears the table in place.
template <class Key, class Value, class Hash = std::hash<Key>>
class StampedMap {
 public:
  void clear() {
    _size = 0;
    if (++_stamp != 0) return;
    for (Slot& slot : _slots) slot.stamp = 0;
    _stamp = 1;
  }

  [[nodiscard]] Value* find(const Key& key) {
    if (_size == 0) return nullptr;
    Slot& slot = place(key);
    return slot.stamp == _stamp ? &slot.value : nullptr;
  }

  std::pair<Value&, bool> try_emplace(const Key& key, Value value) {
    if (_slots.empty()) _slots.resize(16);
    Slot* slot = &place(key);
    if (slot->stamp == _stamp) return {slot->value, false};
    if (2 * _size == _slots.size()) {
      const auto old =
          std::exchange(_slots, std::vector<Slot>(2 * _slots.size()));
      for (const auto& entry : old)
        if (entry.stamp == _stamp) place(entry.key) = entry;
      slot = &place(key);
    }
    *slot = {key, value, _stamp};
    ++_size;
    return {slot->value, true};
  }

 private:
  struct Slot {
    Key key{};
    [[no_unique_address]] Value value{};
    std::uint32_t stamp = 0;
  };
  Slot& place(const Key& key) {
    const auto hash = Hash{}(key) * 0xC4CEB9FE1A85EC53ull;
    for (std::size_t i = hash >> 32;; ++i) {
      Slot& slot = _slots[i & (_slots.size() - 1)];
      if (slot.stamp != _stamp || slot.key == key) return slot;
    }
  }
  std::vector<Slot> _slots;
  std::uint32_t _stamp = 1;
  std::size_t _size = 0;
};

}  // namespace cursiv::engine
