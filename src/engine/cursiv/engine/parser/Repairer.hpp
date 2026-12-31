// The machine a token at a time: the language's steps write on it a token
// the text does not hold as written, and come back once it is shifted.
#pragma once

#include <cstdint>

#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

struct Repairer : Machine {
  using Machine::Machine;

  static constexpr bool kSteps = true;
  // A token a repair wrote makes a repaired leaf; one of the text keeps its
  // spelling. Reading resumes at the token's end.
  CURSIV_NOINLINE void shift(std::uint32_t state, std::uint32_t entry,
                             Token token) {
    const TextOffset begin = token.begin();
    const auto end = static_cast<TextOffset>(token.end - src);
    settle(begin);
    const NodeCount open = tape.records();
    if ((token.head & kReplaced) != 0) {
      tape.repairedLeaf(begin, end, entry);
      if (begin != end && reads_as(token, token.terminal()) != kUnread)
        tape.at(open).confirmSpelling();
    } else {
      tape.leaf(begin, end, entry);
    }
    push(state, open);
    at = src + end;
  }
  CURSIV_ALWAYS_INLINE Exit shifted() {
    resume = 2 * under();
    return Exit::shifted;
  }
};

}  // namespace cursiv::engine
