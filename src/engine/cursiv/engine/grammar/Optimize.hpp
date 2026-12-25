// A lowered grammar rewritten to reduce less: it reads the same texts and
// builds the same trees.
#pragma once

#include <cstddef>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"

namespace cursiv::engine::gen {

// Rewrites the productions of `cfg` and numbers them again; its nonterminals
// stay.
void optimize(Cfg& cfg);

// Numbers the terminals from the most used to the least, those used alike in
// their order: the rows of the tables then pack close together.
void order_terminals(Cfg& cfg, const std::vector<std::size_t>& uses);

}  // namespace cursiv::engine::gen
