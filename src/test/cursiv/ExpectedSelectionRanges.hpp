#pragma once

#include <source_location>

#include "cursiv/ExpectedBase.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace cursiv {
struct LspServices;
}

namespace cursiv::test {

// One caret and one marked range per step, including the outermost selection.
void expectSelectionRanges(
    const LspServices& services, const ExpectedBase& input,
    const CancellationToken& cancel,
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
