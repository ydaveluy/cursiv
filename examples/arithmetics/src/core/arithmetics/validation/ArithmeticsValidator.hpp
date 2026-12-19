#pragma once

#include <string_view>

#include "arithmetics/ast.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"

// The six checks of this language. The last one folds constants and carries the
// folded value as diagnostic data, which is what the code action reads to offer
// the rewrite.

namespace arith {

// The code a quick fix looks for. A string, because that is what crosses the
// wire in a diagnostic.
inline constexpr std::string_view kExpressionNormalizable =
    "expression-normalizable";

struct ArithmeticsCoreServices;

class ArithmeticsValidator final {
 public:
  explicit ArithmeticsValidator(const ArithmeticsCoreServices& services)
      : _services(services) {}

  void checkDivByZero(const ast::BinaryExpression& binary,
                      cursiv::ValidationAcceptor& accept) const;
  void checkUniqueParameters(const ast::Definition& definition,
                             cursiv::ValidationAcceptor& accept) const;
  void checkUniqueDefinitions(const ast::Module& module,
                              cursiv::ValidationAcceptor& accept) const;
  void checkMatchingParameters(const ast::FunctionCall& call,
                               cursiv::ValidationAcceptor& accept) const;
  void checkFunctionRecursion(const ast::Module& module,
                              cursiv::ValidationAcceptor& accept) const;
  void checkNormalizable(const ast::Definition& definition,
                         cursiv::ValidationAcceptor& accept) const;

 private:
  const ArithmeticsCoreServices& _services;
};

}  // namespace arith
