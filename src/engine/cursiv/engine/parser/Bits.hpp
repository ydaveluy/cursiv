// A set of small numbers sized at run time: terminals, mostly.
#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "cursiv/utils/macros.hpp"

namespace cursiv::engine::gen {

// Nonempty words of a terminal's rival set, in ascending order.
using RivalRow = std::vector<std::pair<std::uint16_t, std::uint64_t>>;

// Its first word is held inline: a set of up to 64 numbers allocates nothing.
class Bits {
 public:
  Bits() = default;
  explicit Bits(std::size_t size) { clear((size + 63) / 64); }
  Bits(const Bits& o) { *this = o; }
  Bits(Bits&& o) noexcept { *this = std::move(o); }
  Bits& operator=(const Bits& o) {
    if (this != &o) copy(o);
    return *this;
  }
  Bits& operator=(Bits&& o) noexcept {
    if (this == &o) return *this;
    if (o._words == &o._first) {
      *_words = o._first;
    } else {
      release();
      _words = std::exchange(o._words, &o._first);
      _capacity = std::exchange(o._capacity, 1);
    }
    _size = std::exchange(o._size, 0);
    return *this;
  }
  ~Bits() { release(); }

  void set(std::size_t i) { _words[i >> 6] |= std::uint64_t{1} << (i & 63); }
  void reset(std::size_t i) {
    _words[i >> 6] &= ~(std::uint64_t{1} << (i & 63));
  }
  [[nodiscard]] bool test(std::size_t i) const {
    return ((_words[i >> 6] >> (i & 63)) & 1) != 0;
  }
  [[nodiscard]] bool any() const {
    for (const std::uint64_t w : words())
      if (w != 0) return true;
    return false;
  }
  [[nodiscard]] std::size_t count() const {
    std::size_t count = 0;
    for (const std::uint64_t w : words())
      count += static_cast<std::size_t>(std::popcount(w));
    return count;
  }
  // Whether it holds a number other than `i`.
  [[nodiscard]] bool any_but(std::size_t i) const {
    for (std::size_t w = 0; w < _size; ++w)
      if ((_words[w] & ~(w == i >> 6 ? std::uint64_t{1} << (i & 63) : 0)) != 0)
        return true;
    return false;
  }
  [[nodiscard]] bool intersects(const Bits& o) const {
    for (std::size_t i = 0; i < _size; ++i)
      if ((_words[i] & o._words[i]) != 0) return true;
    return false;
  }
  CURSIV_ALWAYS_INLINE void clear() {
    if (_size == 1)
      *_words = 0;
    else
      std::fill_n(_words, _size, 0);
  }
  CURSIV_ALWAYS_INLINE void clear(std::size_t words) {
    hold(words);
    clear();
  }
  // Whether `a` and `b` hold the same numbers among those of `mask`.
  [[nodiscard]] static bool same_within(const Bits& a, const Bits& b,
                                        const Bits& mask) {
    for (std::size_t i = 0; i < mask._size; ++i)
      if (((a._words[i] ^ b._words[i]) & mask._words[i]) != 0) return false;
    return true;
  }
  // True where the union added something. `o` may hold fewer numbers.
  CURSIV_ALWAYS_INLINE bool merge(const Bits& o) {
    if (o._size == 1) {
      const std::uint64_t grew = *o._words & ~*_words;
      *_words |= *o._words;
      return grew != 0;
    }
    std::uint64_t grew = 0;
    for (std::size_t i = 0; i < o._size; ++i) {
      grew |= o._words[i] & ~_words[i];
      _words[i] |= o._words[i];
    }
    return grew != 0;
  }
  void merge(const RivalRow& row) {
    for (const auto& [i, word] : row) _words[i] |= word;
  }
  [[nodiscard]] bool intersects(const RivalRow& row) const {
    return std::ranges::any_of(row, [&](const auto& entry) {
      return (_words[entry.first] & entry.second) != 0;
    });
  }
  // Keeps the numbers `o` holds too. `o` may hold fewer numbers.
  CURSIV_ALWAYS_INLINE Bits& operator&=(const Bits& o) {
    const auto count = std::min(_size, o._size);
    for (std::size_t i = 0; i < count; ++i) _words[i] &= o._words[i];
    std::fill(_words + count, _words + _size, 0);
    return *this;
  }
  CURSIV_ALWAYS_INLINE Bits& remove(const Bits& o) {
    const auto count = std::min(_size, o._size);
    for (std::size_t i = 0; i < count; ++i) _words[i] &= ~o._words[i];
    return *this;
  }
  template <class Each>
  void each(Each&& each) const {
    for (std::size_t i = 0; i < _size; ++i)
      for (std::uint64_t w = _words[i]; w != 0; w &= w - 1)
        each(i * 64 + static_cast<std::size_t>(std::countr_zero(w)));
  }
  [[nodiscard]] std::span<const std::uint64_t> words() const {
    return {_words, _size};
  }
  friend bool operator==(const Bits& a, const Bits& b) {
    return std::ranges::equal(a.words(), b.words());
  }
  friend auto operator<=>(const Bits& a, const Bits& b) {
    return std::lexicographical_compare_three_way(a._words, a._words + a._size,
                                                  b._words, b._words + b._size);
  }

 private:
  // Resizes it to `words` words, in its storage where they fit; the caller sets
  // them.
  CURSIV_ALWAYS_INLINE std::uint64_t* hold(std::size_t words) {
    if (words > _capacity) {
      auto* const fresh = std::allocator<std::uint64_t>().allocate(words);
      release();
      _words = fresh;
      _capacity = static_cast<std::uint32_t>(words);
    }
    _size = static_cast<std::uint32_t>(words);
    return _words;
  }
  CURSIV_ALWAYS_INLINE void copy(const Bits& o) {
    std::uint64_t* const words = hold(o._size);
    if (o._size == 1)
      *words = *o._words;
    else
      std::copy_n(o._words, o._size, words);
  }
  void release() {
    if (_words != &_first)
      std::allocator<std::uint64_t>().deallocate(_words, _capacity);
    _words = &_first;
    _capacity = 1;
  }

  std::uint64_t* _words = &_first;
  std::uint32_t _size = 0, _capacity = 1;
  std::uint64_t _first = 0;
};

}  // namespace cursiv::engine::gen
