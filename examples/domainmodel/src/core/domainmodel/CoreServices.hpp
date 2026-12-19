#pragma once

#include <memory>

#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/CoreServicesFor.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "domainmodel/DomainModelIndex.hpp"
#include "domainmodel/references/QualifiedNameProvider.hpp"
#include "domainmodel/validation/DomainModelValidator.hpp"

// What this language owns beyond what every language owns, and the module
// that fills its container.

namespace dm {

struct DomainModelSharedCoreServices : virtual cursiv::SharedCoreServices {
  DomainModelSharedCoreServices() {
    if (!indexManager) indexManager = std::make_unique<DomainModelIndex>(*this);
  }
};

struct DomainModelCoreServices
    : cursiv::CoreServicesFor<DomainModelSharedCoreServices> {
  // The qualifier a declaration answers to from outside its package.
  std::unique_ptr<const QualifiedNameProvider> qualifiedNameProvider;
  // The class whose methods are this language's checks. Defined once here;
  // the registry keeps pointers into it, never copies.
  std::unique_ptr<const DomainModelValidator> validator;

  using CoreServicesFor::CoreServicesFor;

  void visitServices(cursiv::FunctionRef<void(const cursiv::ServiceSlot&)>
                         yield) const override {
    cursiv::CoreServices::visitServices(yield);
    yield({"qualifiedNameProvider", true, qualifiedNameProvider != nullptr});
    yield({"validator", true, validator != nullptr});
  }
};

void install_core_module(DomainModelCoreServices& services);

}  // namespace dm
