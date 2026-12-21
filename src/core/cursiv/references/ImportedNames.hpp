#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"

namespace cursiv {

// The names a document looked for past itself, recorded by any worker.
// A hash collision only relinks more.
class ImportedNames {
 public:
  ~ImportedNames();

  void record(std::uint64_t hash);

  [[nodiscard]] std::vector<std::uint64_t> snapshot(
      const CancellationToken& token) const;

  // Unlinking excludes readers and writers.
  void clear() noexcept;

 private:
  struct State;
  std::atomic<State*> _state{nullptr};
};

}  // namespace cursiv
