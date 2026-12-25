// The machine a token at a time: the language's steps write on it a token
// the text does not hold as written, and come back once it is shifted.
#pragma once

#include <algorithm>
#include <cstdint>

#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

struct Repairer : Machine {
  using Machine::Machine;

  static constexpr bool kSteps = true;
  // What waits is written when the token is shifted, past the reductions it
  // makes: `shift` says.
  CURSIV_ALWAYS_INLINE void settle() const {}
  static constexpr bool flushed() { return true; }
  // Reading resumes at the token's end. An empty token stands past the trivia
  // written before it; the CST places empty leaves when the tree closes.
  CURSIV_NOINLINE void shift(std::uint32_t state, std::uint32_t entry,
                             Token token) {
    TextOffset begin = token.begin();
    auto end = static_cast<TextOffset>(token.end - src);
    const NodeCount open = Machine::settle();
    if (begin == end) begin = end = std::max(end, triviaEnd);
    before_leaf(begin);
    if (repairs) {
      tape.repairedLeaf(begin, end, entry);
      if (begin != end && spells(token)) tape.at(open).confirmSpelling();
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

  // The tokens written are a repair's: a source token keeps its spelling.
  bool repairs = false;
};

}  // namespace cursiv::engine
