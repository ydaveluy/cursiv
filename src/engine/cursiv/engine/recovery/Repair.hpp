// What a parse does with a token its state refuses: the cheapest edits of
// the text that let it read on are searched, then written as the states are
// driven again.
#pragma once

namespace cursiv {
class CstBuilder;
}

namespace cursiv::engine {

struct Machine;

// Reads on from the token `machine` was refused to the end of its text, noting
// each fault repaired on `builder`; false where no repair reads through. With
// `whole`, the text ends at a caret and goes on to `whole`: no edit past it.
bool repair(Machine& machine, CstBuilder& builder, const char* whole = nullptr);

}  // namespace cursiv::engine
