#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "arithmetics/ast.hpp"

namespace arith {

// Results follow the statements in source order. A failed evaluation has no
// value and leaves the remaining statements to run.
using EvaluationResult =
    std::vector<std::pair<const ast::Evaluation*, std::optional<double>>>;

class Interpreter {
 public:
  virtual ~Interpreter() = default;

  // A zero limit is unbounded. Each call has its own budget and bindings.
  [[nodiscard]] virtual std::optional<double> evaluate(
      const ast::Expression& expression, std::size_t stepLimit = 0) const = 0;
  [[nodiscard]] virtual EvaluationResult evaluateModule(
      const ast::Module& module) const = 0;
};

class DefaultInterpreter final : public Interpreter {
 public:
  [[nodiscard]] std::optional<double> evaluate(
      const ast::Expression& expression,
      std::size_t stepLimit = 0) const override;
  [[nodiscard]] EvaluationResult evaluateModule(
      const ast::Module& module) const override;
};

// A value written as JavaScript writes a number: the shortest digits that
// read back as the same value, in plain decimal from 1e-6 up to 1e21 and with
// an exponent beyond, `Infinity` and `NaN` by name.
[[nodiscard]] std::string number_text(double value);

}  // namespace arith
