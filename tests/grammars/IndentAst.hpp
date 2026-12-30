#pragma once

#include "cursiv/syntax-tree/AstNode.hpp"

namespace tindent::ast {
struct Node : cursiv::Extends<cursiv::AstNode> {
  string_view name;
  vector<Node*> body;
};
struct Counted : cursiv::Extends<Node> {
  int64 dedents = 0;
};
struct Binary : cursiv::Extends<Node> {
  Node* left = nullptr;
  string_view op;
  Node* right = nullptr;
};
// Which of two readings the text decided on.
struct Readings : cursiv::Extends<cursiv::AstNode> {
  boolean first = false;
  boolean second = false;
};
}  // namespace tindent::ast
