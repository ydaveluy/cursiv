#pragma once

#include "cursiv/references/DefaultScopeComputation.hpp"

namespace cursiv {

// Collects no local symbol, for a language without references. The exports stay
// those of the default one: the workspace symbol search reads them.
class EmptyScopeComputation final : public DefaultScopeComputation {
 public:
  using DefaultScopeComputation::DefaultScopeComputation;

  [[nodiscard]] LocalSymbols collectLocalSymbols(
      const Document&, const CancellationToken&) const override {
    return {};
  }
};

}  // namespace cursiv
