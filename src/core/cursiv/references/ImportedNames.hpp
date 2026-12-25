#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"

namespace cursiv {

// The names a document looked for past itself, recorded by any worker.
// A hash collision only relinks more.
class ImportedNames {
 public:
  ~ImportedNames();

  // Each of the document's `sites` references has a place, by its rank, for
  // the first name it looks for. A higher rank has none.
  void record(std::uint64_t hash, std::size_t rank, std::size_t sites);

  // Each name at least once, in no order.
  [[nodiscard]] std::vector<std::uint64_t> snapshot(
      const CancellationToken& token) const;

  // Unlinking excludes readers and writers.
  void clear() noexcept;

 private:
  struct State;
  std::mutex _making;
  std::atomic<State*> _state{nullptr};
};

}  // namespace cursiv
