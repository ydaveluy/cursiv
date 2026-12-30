// A grammar's image read into productions.
#pragma once

#include "cursiv/engine/grammar/Cfg.hpp"

namespace cursiv::engine::gen {

// The productions of the grammar `image` shows, each record carrying the
// actions it publishes, by their number there. Throws `Refused` for what the
// engine does not read.
Cfg lower(GrammarImage& image);

}  // namespace cursiv::engine::gen
