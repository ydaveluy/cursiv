#pragma once

#include <type_traits>

#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"

// A language's own container, typed: retypes `shared` and does nothing else,
// so a language whose workspace carries custom shared services reaches them
// without a cast.

namespace cursiv {

// Derives virtually, so a language that is both core and LSP holds one
// `CoreServices`. A language derives it, adds its slots and inherits the
// constructor (`using CoreServicesFor::CoreServicesFor;`).
template <class TShared>
struct CoreServicesFor : virtual CoreServices {
  static_assert(std::is_base_of_v<SharedCoreServices, TShared>,
                "TShared derives from cursiv::SharedCoreServices");

  // The same object as the base's `shared()`, as the type the language gave it.
  TShared& shared;

  explicit CoreServicesFor(TShared& sharedServices) : shared(sharedServices) {
    bindShared(sharedServices);
  }
};

}  // namespace cursiv
