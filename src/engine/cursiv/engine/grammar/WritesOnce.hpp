// A member that holds one value is written once: no path of a rule writes it
// twice into one node.
#pragma once

#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/LowerDesc.hpp"

namespace cursiv::engine::gen {

// Refuses a second write to a single-valued property of the same node.
void check_writes_once(GrammarImage& image, const LowerDesc& desc);

}  // namespace cursiv::engine::gen
