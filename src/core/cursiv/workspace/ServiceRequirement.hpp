#pragma once

#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

// What a read of one document waits for: that document at a state, written as
// the bare state, or `wholeWorkspace(state)` for an answer that counts or
// searches the other documents.
struct ServiceRequirement {
  constexpr ServiceRequirement(DocumentState s) noexcept  // NOLINT
      : state(s) {}

  DocumentState state;
  bool workspace = false;
};

[[nodiscard]] constexpr ServiceRequirement wholeWorkspace(
    DocumentState state) noexcept {
  ServiceRequirement requirement = state;
  requirement.workspace = true;
  return requirement;
}

}  // namespace cursiv
