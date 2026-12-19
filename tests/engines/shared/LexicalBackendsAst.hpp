#pragma once

#include "cursiv/syntax-tree/AstNode.hpp"

namespace tlexbackends {
struct Document : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> items;
};
}  // namespace tlexbackends

namespace tcaptures {
struct Node : cursiv::Extends<cursiv::AstNode> {
  string_view text;
};
}  // namespace tcaptures

namespace tthrough {
struct Node : cursiv::Extends<cursiv::AstNode> {
  string_view text;
};
}  // namespace tthrough

namespace trulethrough {
struct Node : cursiv::Extends<cursiv::AstNode> {
  string_view text;
  vector<string_view> parts;
};
}  // namespace trulethrough
