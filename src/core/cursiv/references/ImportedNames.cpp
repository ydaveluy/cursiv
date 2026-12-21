#include "cursiv/references/ImportedNames.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <new>
#include <variant>
#include <vector>

#include "cursiv/utils/ConcurrentTable.hpp"

namespace cursiv {

// Documents that only resolve local names never allocate this table.
struct ImportedNames::State {
  detail::ConcurrentTable<std::uint64_t, std::monostate> names;
  std::array<std::atomic<std::uint64_t>, 64> recent{};
};

ImportedNames::~ImportedNames() { clear(); }

void ImportedNames::clear() noexcept { delete _state.exchange(nullptr); }

void ImportedNames::record(std::uint64_t hash) {
  State* state = _state.load(std::memory_order_acquire);
  if (!state) {
    auto* fresh = new State;
    if (_state.compare_exchange_strong(state, fresh))
      state = fresh;
    else
      delete fresh;
  }

  auto& recent = state->recent[hash & (state->recent.size() - 1)];
  if (hash && recent.load(std::memory_order_relaxed) == hash) return;
  std::monostate empty;
  if (!state->names.insert(state->names.generation(), hash, empty))
    throw std::bad_alloc();
  // Only a successful insertion can satisfy a later lookup.
  recent.store(hash, std::memory_order_relaxed);
}

std::vector<std::uint64_t> ImportedNames::snapshot(
    const CancellationToken& token) const {
  throwIfCancelled(token);
  const auto* state = _state.load(std::memory_order_acquire);
  if (!state) return {};
  std::vector<std::uint64_t> names;
  unsigned steps = 0;
  state->names.forEach([&](std::uint64_t name, std::monostate) {
    if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
    names.push_back(name);
  });
  std::ranges::sort(names, [&](std::uint64_t a, std::uint64_t b) {
    if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
    return a < b;
  });
  return names;
}

}  // namespace cursiv
