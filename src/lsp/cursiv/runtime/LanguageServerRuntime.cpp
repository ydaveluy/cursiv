#include "cursiv/runtime/LanguageServerRuntime.hpp"

#include "cursiv/runtime/Session.hpp"
#include "cursiv/services/SharedLspServices.hpp"

namespace cursiv {

int startLanguageServer(SharedLspServices& shared, ByteStream& stream) {
  bool shutdown = false;
  {
    detail::Session session(shared, stream);
    shared.languageClient = &session;
    shutdown = session.run();
  }
  // Only now: the session's threads send through it until they are joined.
  shared.languageClient = nullptr;
  return shutdown ? 0 : 1;
}

}  // namespace cursiv
