#pragma once

#include "cursiv/syntax-tree/AstNode.hpp"

namespace tasi::ast {
struct Stmt : cursiv::Extends<cursiv::AstNode> {
  string_view head;
  vector<Stmt*> args;
  vector<Stmt*> body;
  boolean ret = false;
  boolean empty = false;
  boolean inc = false;
  boolean go = false;
  vector<Stmt*> divs;
  boolean obj = false;
};
struct Doc : cursiv::Extends<cursiv::AstNode> {
  vector<Stmt*> body;
};
}  // namespace tasi::ast
