// What this language installs over the generated module: what its author
// writes. Everything the grammar derives is in the generated one.

#include <memory>

#include "cursiv/validation/ValidationRegistry.hpp"
#include "statemachine/CoreServices.hpp"
#include "statemachine/generated/SM/Module.hpp"
#include "statemachine/validation/StateMachineValidator.hpp"

namespace sm {

void install_core_module(StateMachineCoreServices& services) {
  sm::generated::SM::installGeneratedModule(services);

  using V = StateMachineValidator;
  services.validator = std::make_unique<const V>(services);
  services.validationRegistry->registerChecks<
      &V::checkStateNameStartsWithCapital, &V::checkUniqueStatesAndEvents>(
      *services.validator);
}

}  // namespace sm
