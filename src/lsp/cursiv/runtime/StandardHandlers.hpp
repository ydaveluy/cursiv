#pragma once

#include "cursiv/runtime/ClientSupport.hpp"
#include "cursiv/runtime/MessageHandlers.hpp"

namespace cursiv {
struct SharedLspServices;
}  // namespace cursiv

namespace cursiv::detail {

// The messages of the protocol a session answers with its services, and the
// tunnel to the MCP server when there is one. `client` is read as they come.
[[nodiscard]] MessageHandlers standard_handlers(SharedLspServices& shared,
                                                const ClientSupport& client);

}  // namespace cursiv::detail
