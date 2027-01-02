// One random grammar's test: its documents read by the generated parser and
// by the oracle, compared verdict by verdict and, where the longest tokens have
// one tree, tree by tree. A parse that does not finish is stopped by a watchdog
// that names its document.
#pragma once

#include <span>
#include <string_view>

#include "oracle/RgramGrammar.hpp"

namespace cursiv {

class Parser;
struct AstReflection;

// What the test returns when it agrees on every document but judged none in the
// language, or no tree where its grammar builds them. The long run's tests
// skip on this code.
inline constexpr int kRgramUnjudged = 77;

// Zero where the parser and the oracle agree on every document and judged some
// in the language, one where they disagree, `kRgramUnjudged` where they agree
// on too little to tell. It judges `texts` as it does the documents it draws.
int rgram_lane(const RgramGrammar& g, const Parser& parser,
               const AstReflection& reflection, unsigned documents,
               std::span<const std::string_view> texts,
               const Parser* election = nullptr);

}  // namespace cursiv
