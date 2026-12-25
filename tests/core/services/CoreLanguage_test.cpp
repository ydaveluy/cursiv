// The container every generated language is built through: the
// defaults, the module, and the registration that either owns them or fails.

#include "cursiv/services/CoreLanguage.hpp"

#include <memory>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "support/Throws.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Module.hpp"
namespace {

void install_workspace(cursiv::CoreServices& services) {
  services.languageMetaData = {"workspace", {".ws"}, {}};
  services.parser = ws::generated::Workspace::createParser();
  services.astReflection = ws::generated::Workspace::createAstReflection();
}

void create_language_builds_a_workspace_of_its_own() {
  const cursiv::CoreLanguage<cursiv::CoreServices, cursiv::SharedCoreServices>
      built = cursiv::createLanguage<cursiv::CoreServices,
                                     cursiv::SharedCoreServices,
                                     install_workspace>();
  CHECK(built.language.languageMetaData.languageId == "workspace");
  CHECK(&built.language ==
        &built.shared->serviceRegistry->getServices("file:///a.ws", {}));
}

void install_nothing(cursiv::CoreServices&) {}

// `registerLanguage` throws on an incomplete container rather than return
// `false`.
void register_language_throws_instead_of_answering_false() {
  support::World<> world;
  CHECK(support::throws<cursiv::ServiceRegistrationError>([&] {
    (void)cursiv::registerLanguage<cursiv::CoreServices,
                                   cursiv::SharedCoreServices, install_nothing>(
        world.shared);
  }));
}

}  // namespace

int main() {
  create_language_builds_a_workspace_of_its_own();
  register_language_throws_instead_of_answering_false();
  return cursiv::test::report("CoreLanguage_test");
}
