#pragma once

#include <cmath>

#include "arithmetics/ast.hpp"

namespace arith {

// Replaces `left` by the value of one operation. False for a division or a
// modulo by zero, which has none.
[[nodiscard]] inline bool apply_operator(ast::Operator op, double& left,
                                         double right) {
  switch (op) {
    case ast::Operator::add:
      left += right;
      return true;
    case ast::Operator::subtract:
      left -= right;
      return true;
    case ast::Operator::multiply:
      left *= right;
      return true;
    case ast::Operator::exponent:
      left = std::pow(left, right);
      return true;
    case ast::Operator::modulo:
      if (right == 0.0) return false;
      left = std::fmod(left, right);
      return true;
    case ast::Operator::divide:
      break;
  }
  if (right == 0.0) return false;
  left /= right;
  return true;
}

}  // namespace arith
