#pragma once

#include <memory>

#include "arithmetics/Interpreter.hpp"
#include "arithmetics/validation/ArithmeticsValidator.hpp"
#include "cursiv/services/CoreServicesFor.hpp"
#include "cursiv/services/SharedCoreServices.hpp"

// What this language owns beyond what every language owns, and the module that
// fills its container.

namespace arith {

struct ArithmeticsSharedCoreServices : virtual cursiv::SharedCoreServices {};

struct ArithmeticsCoreServices
    : cursiv::CoreServicesFor<ArithmeticsSharedCoreServices> {
  std::unique_ptr<const Interpreter> interpreter;
  std::unique_ptr<const ArithmeticsValidator> validator;

  using CoreServicesFor::CoreServicesFor;

  void visitServices(cursiv::FunctionRef<void(const cursiv::ServiceSlot&)>
                         yield) const override {
    cursiv::CoreServices::visitServices(yield);
    yield({"interpreter", true, interpreter != nullptr});
    yield({"validator", true, validator != nullptr});
  }
};

void install_core_module(ArithmeticsCoreServices& services);

}  // namespace arith
