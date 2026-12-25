// A language's fuzz lane: documents written from the declared grammar, and
// the parser's tree compared with the one the grammar states, whatever the
// engine.
#pragma once

#include <cstdint>

#include "cursiv/FuzzRun.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"

namespace cursiv::fuzzer {

// How many documents the lane did not judge and member values it could not
// model: 0 for a complete lane. A member no comparison reads is only printed.
template <class G>
std::uint64_t lane(const char* lang, const cursiv::Parser& parser,
                   const cursiv::AstReflection& reflection, unsigned docs,
                   std::uint64_t seed) {
  return detail::run<G>(lang, parser, reflection, docs, seed);
}

}  // namespace cursiv::fuzzer
