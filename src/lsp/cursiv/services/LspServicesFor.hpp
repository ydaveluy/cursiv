// A language's LSP container: its core services and the editor services, over
// one `CoreServices`.
#pragma once

#include <type_traits>

#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"

namespace cursiv {

// A language derives this and inherits its constructor
// (`using LspServicesFor::LspServicesFor;`).
template <class TCore, class TShared>
struct LspServicesFor : TCore, LspServices {
  static_assert(std::is_base_of_v<CoreServices, TCore>,
                "TCore derives from cursiv::CoreServices");
  static_assert(std::is_base_of_v<SharedLspServices, TShared>,
                "TShared derives from cursiv::SharedLspServices");

  explicit LspServicesFor(TShared& sharedServices)
      : TCore(sharedServices), LspServices(sharedServices) {}
};

}  // namespace cursiv
