// The generator's shared helpers: marks and worklists for iterative
// traversals, lists interned end to end, and sorted lists.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <numeric>
#include <utility>
#include <vector>

namespace cursiv::engine::gen {

struct WordsHash {
  std::size_t operator()(const auto& words) const noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (const auto w : words) h = (h ^ w) * 1099511628211ull;
    return static_cast<std::size_t>(h);
  }
};

// Dense indices visited once per traversal.
class VisitMarks {
 public:
  void next() {
    if (++_round == 0) {
      _marks.clear();
      ++_round;
    }
  }
  bool first(std::size_t i) {
    if (i >= _marks.size()) _marks.resize(i + 1);
    return std::exchange(_marks[i], _round) != _round;
  }

 private:
  std::vector<std::uint32_t> _marks;
  std::uint32_t _round = 1;
};

// A dense index can be scheduled again once taken.
class Worklist {
 public:
  explicit Worklist(std::size_t count) : _queued(count) {}

  void all() {
    _work.resize(_queued.size());
    std::iota(_work.begin(), _work.end(), 0u);
    std::fill(_queued.begin(), _queued.end(), true);
  }

  void add(std::uint32_t item) {
    if (_queued[item]) return;
    _work.push_back(item);
    _queued[item] = true;
  }

  [[nodiscard]] bool empty() const { return _work.empty(); }

  std::uint32_t take() {
    const auto item = _work.back();
    _work.pop_back();
    _queued[item] = false;
    return item;
  }

 private:
  std::vector<std::uint32_t> _work;
  std::vector<bool> _queued;
};

// Evaluate a DAG from its leaves, reusing the result of each shared child.
template <class Key, class Results, class Children, class Make>
auto postorder(Key root, Results& results, Children children, Make make) {
  if (const auto it = results.find(root); it != results.end())
    return it->second;
  std::vector<std::pair<Key, std::size_t>> stack{{root, 0}};
  for (;;) {
    auto& [id, next] = stack.back();
    const auto parts = children(id);
    if (next != parts.size()) {
      const auto child = parts[next++];
      if (!results.contains(child)) stack.emplace_back(child, 0);
      continue;
    }
    const auto result = make(id, parts);
    results.emplace(id, result);
    stack.pop_back();
    if (stack.empty()) return result;
  }
}

// Lists laid end to end in `words`, each once: a list has the number from one
// of its first sight, and begins where it was first laid.
template <class Row>
class Interned {
 public:
  explicit Interned(Row& words) : _words(words) {}
  Interned(const Interned&) = delete;
  Interned& operator=(const Interned&) = delete;

  std::uint32_t number(const Row& list) {
    const auto [it, fresh] = _numbers.try_emplace(
        list, static_cast<std::uint32_t>(_numbers.size() + 1));
    if (fresh) {
      _begins.push_back(static_cast<std::uint32_t>(_words.size()));
      _words.insert(_words.end(), list.begin(), list.end());
    }
    return it->second;
  }
  std::uint32_t at(const Row& list) { return _begins[number(list) - 1]; }
  [[nodiscard]] std::size_t size() const { return _begins.size(); }
  // Where each list begins, and the end of the last.
  std::vector<std::uint32_t> offsets() const {
    std::vector<std::uint32_t> offsets = _begins;
    offsets.push_back(static_cast<std::uint32_t>(_words.size()));
    return offsets;
  }

 private:
  Row& _words;
  std::map<Row, std::uint32_t> _numbers;
  std::vector<std::uint32_t> _begins;
};

// Sorts `v` and drops its repeats.
void sort_unique(auto& v) {
  std::ranges::sort(v);
  v.erase(std::unique(v.begin(), v.end()), v.end());
}

// In a list of pairs sorted by their first, the second of `key`, or null.
template <class List, class Key>
auto* find_key(List& list, const Key& key) {
  const auto at = std::ranges::lower_bound(
      list, key, {}, [](const auto& e) { return e.first; });
  return at != list.end() && at->first == key ? &at->second : nullptr;
}

}  // namespace cursiv::engine::gen
