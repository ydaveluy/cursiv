#include "cursiv/references/ImportedNames.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "cursiv/syntax-tree/DocumentReferences.hpp"

namespace cursiv {

// Documents that only resolve local names never allocate this.
struct ImportedNames::State {
  explicit State(std::size_t sites)
      : first(sites), others(sites / detail::kReferenceRun + 1) {}

  // By rank, zero where nothing was looked for.
  std::vector<std::atomic<std::uint64_t>> first;
  // The names with no place in `first`, one set per run of references.
  struct Others {
    std::mutex mutex;
    std::unordered_set<std::uint64_t> names;
  };
  std::vector<Others> others;
};

ImportedNames::~ImportedNames() { clear(); }

void ImportedNames::clear() noexcept { delete _state.exchange(nullptr); }

void ImportedNames::record(std::uint64_t hash, std::size_t rank,
                           std::size_t sites) {
  State* state = _state.load(std::memory_order_acquire);
  if (!state) {
    const std::scoped_lock lock(_making);
    state = _state.load(std::memory_order_relaxed);
    if (!state) {
      state = new State(sites);
      _state.store(state, std::memory_order_release);
    }
  }
  if (hash && rank < state->first.size()) {
    std::uint64_t kept = 0;
    if (state->first[rank].compare_exchange_strong(kept, hash,
                                                   std::memory_order_relaxed) ||
        kept == hash)
      return;
  }
  auto& others =
      state->others[rank / detail::kReferenceRun % state->others.size()];
  const std::scoped_lock lock(others.mutex);
  others.names.insert(hash);
}

std::vector<std::uint64_t> ImportedNames::snapshot(
    const CancellationToken& token) const {
  throwIfCancelled(token);
  auto* state = _state.load(std::memory_order_acquire);
  if (!state) return {};
  std::vector<std::uint64_t> names;
  unsigned steps = 0;
  for (const auto& first : state->first) {
    if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
    if (const auto hash = first.load(std::memory_order_relaxed))
      names.push_back(hash);
  }
  for (auto& others : state->others) {
    throwIfCancelled(token);
    const std::scoped_lock lock(others.mutex);
    names.insert(names.end(), others.names.begin(), others.names.end());
  }
  return names;
}

}  // namespace cursiv
