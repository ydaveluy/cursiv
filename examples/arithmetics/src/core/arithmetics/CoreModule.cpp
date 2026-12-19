// What this language installs over the generated module: what its author
// writes. Everything the grammar derives is in the generated one.

#include <memory>

#include "arithmetics/CoreServices.hpp"
#include "arithmetics/generated/Arith/Module.hpp"
#include "arithmetics/validation/ArithmeticsValidator.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"

namespace arith {

void install_core_module(ArithmeticsCoreServices& services) {
  arith::generated::Arith::installGeneratedModule(services);

  using V = ArithmeticsValidator;
  services.interpreter = std::make_unique<const DefaultInterpreter>();
  services.validator = std::make_unique<const V>(services);
  services.validationRegistry
      ->registerChecks<&V::checkDivByZero, &V::checkUniqueParameters,
                       &V::checkUniqueDefinitions, &V::checkMatchingParameters,
                       &V::checkFunctionRecursion, &V::checkNormalizable>(
          *services.validator);
}

}  // namespace arith
