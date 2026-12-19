#pragma once

#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>

#include "cursiv/workspace/ReferenceDescription.hpp"

namespace cursiv {

// The rows of one document, in the order they were appended. Each appended
// part is kept as it is: nothing joins them.
class ReferenceDescriptions {
 public:
  class Iterator {
   public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = ReferenceDescription;
    using difference_type = std::ptrdiff_t;
    using pointer = const ReferenceDescription*;
    using reference = const ReferenceDescription&;

    // The end, or the first row of `rows`.
    Iterator() = default;
    explicit Iterator(const ReferenceDescriptions& rows) noexcept
        : _part(rows._parts.data()),
          _end(rows._parts.data() + rows._parts.size()) {
      enter();
    }

    reference operator*() const noexcept { return *_row; }
    pointer operator->() const noexcept { return _row; }
    Iterator& operator++() noexcept {
      if (++_row == _stop) {
        ++_part;
        enter();
      }
      return *this;
    }
    Iterator operator++(int) noexcept {
      Iterator copy = *this;
      ++*this;
      return copy;
    }
    // Rows have distinct addresses, and the end has none.
    bool operator==(const Iterator& other) const noexcept {
      return _row == other._row;
    }

   private:
    void enter() noexcept {
      _row = _part != _end ? _part->data() : nullptr;
      _stop = _part != _end ? _row + _part->size() : nullptr;
    }

    const std::vector<ReferenceDescription>* _part = nullptr;
    const std::vector<ReferenceDescription>* _end = nullptr;
    const ReferenceDescription* _row = nullptr;
    const ReferenceDescription* _stop = nullptr;
  };

  // Rows that follow every row already held.
  void append(std::vector<ReferenceDescription> rows) {
    if (rows.empty()) return;
    _size += rows.size();
    _parts.push_back(std::move(rows));
  }

  [[nodiscard]] std::size_t size() const noexcept { return _size; }
  [[nodiscard]] bool empty() const noexcept { return _size == 0; }
  [[nodiscard]] Iterator begin() const noexcept { return Iterator(*this); }
  [[nodiscard]] Iterator end() const noexcept { return {}; }

 private:
  // Never an empty part: the iterator steps from one part to the next.
  std::vector<std::vector<ReferenceDescription>> _parts;
  std::size_t _size = 0;
};

}  // namespace cursiv
