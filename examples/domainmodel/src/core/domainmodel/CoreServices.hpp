#pragma once

#include <memory>

#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/CoreServicesFor.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "domainmodel/DomainModelIndex.hpp"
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
  // The class whose methods are this language's checks. Defined once here;
  // the registry keeps pointers into it, never copies.
  std::unique_ptr<const DomainModelValidator> validator;

  using CoreServicesFor::CoreServicesFor;
};

void install_core_module(DomainModelCoreServices& services);

}  // namespace dm
