#pragma once

#include <span>

namespace cursiv {

struct AstNode;

// The nodes of a parse, `ParseResult::nodes`, sorted by their `cstNodeId`.
using OwnedNodes = std::span<AstNode* const>;

}  // namespace cursiv
