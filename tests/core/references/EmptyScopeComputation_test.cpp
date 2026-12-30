// The scope computation a language without references installs: the exports of
// the default one, and no local symbol.

#include "cursiv/references/EmptyScopeComputation.hpp"

#include <memory>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Module.hpp"

namespace {

using cursiv::CoreServices;
using cursiv::SharedCoreServices;
constexpr std::string_view kText = "entity A { x : A }\nentity B { }\n";

void install(CoreServices& services) {
  ws::generated::Workspace::installGeneratedModule(services);
  services.scopeComputation =
      std::make_unique<cursiv::EmptyScopeComputation>(services);
}

void only_the_exports_stay() {
  const auto usual = cursiv::createLanguage<
      CoreServices, SharedCoreServices,
      ws::generated::Workspace::installGeneratedModule>();
  const auto empty =
      cursiv::createLanguage<CoreServices, SharedCoreServices, install>();
  const auto exports = [](const auto& language) {
    const auto* const document =
        support::built(*language.shared, "file:///a.ws", std::string(kText));
    return language.language.scopeComputation
        ->collectExportedSymbols(*document, cursiv::kNoCancel)
        .size();
  };
  CHECK(exports(usual) == 2);
  CHECK(exports(empty) == 2);
}

void no_local_symbol_is_collected() {
  const auto language =
      cursiv::createLanguage<CoreServices, SharedCoreServices, install>();
  const auto* const document =
      support::built(*language.shared, "file:///a.ws", std::string(kText));
  CHECK(document->localSymbols.empty());
  CHECK(!cursiv::DefaultScopeComputation(language.language)
             .collectLocalSymbols(*document, cursiv::kNoCancel)
             .empty());
  // The entity is still found, through the exports.
  CHECK(document->diagnostics.empty());
}

}  // namespace

int main() {
  only_the_exports_stay();
  no_local_symbol_is_collected();
  return cursiv::test::report("EmptyScopeComputation_test");
}
