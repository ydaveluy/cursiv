// What a parse does with a token its state refuses: the cheapest edits of
// the text that let it read on are searched, then written as the states are
// driven again.
#pragma once

namespace cursiv {
class CstBuilder;
}

namespace cursiv::engine {

struct Language;
struct Repairer;

// Reads on from the token `machine` was refused to the end of its text, noting
// each fault repaired and where it went on from on `builder`; false where no
// repair reads through.
bool repair(Repairer& machine, CstBuilder& builder, const Language& language);

}  // namespace cursiv::engine
