// Which language a document belongs to. One routing table and one answer:
// a URI that routed one way for the parse and another for the services would
// be two languages for one document.

#include "cursiv/services/DefaultServiceRegistry.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/CoreServicesFor.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "support/Throws.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Module.hpp"
namespace {

// A container complete enough to be registered: the registry refuses anything
// less.
std::unique_ptr<cursiv::CoreServices> language(
    cursiv::SharedCoreServices& shared, std::string id,
    std::vector<std::string> extensions, std::vector<std::string> names = {}) {
  auto services = std::make_unique<cursiv::CoreServices>(shared);
  services->languageMetaData = {std::move(id), std::move(extensions),
                                std::move(names)};
  services->parser = ws::generated::Workspace::createParser();
  services->astReflection = ws::generated::Workspace::createAstReflection();
  cursiv::installDefaultCoreServices(*services);
  return services;
}

cursiv::SharedCoreServices shared;

// Registers a language and returns it: the registry owns it from then on.
const cursiv::CoreServices* enroll(cursiv::DefaultServiceRegistry& registry,
                                   std::string id,
                                   std::vector<std::string> extensions,
                                   std::vector<std::string> names = {}) {
  auto services =
      language(shared, std::move(id), std::move(extensions), std::move(names));
  const cursiv::CoreServices* const address = services.get();
  registry.registerServices(std::move(services));
  return address;
}

// A shared container missing a required slot is refused before any language
// registers, so a required slot needs no check where it is used.
void an_incomplete_shared_container_is_refused() {
  cursiv::SharedCoreServices bare;
  cursiv::DefaultServiceRegistry registry(bare);
  std::string refusal;
  try {
    registry.registerServices(std::make_unique<cursiv::CoreServices>(bare));
  } catch (const cursiv::ServiceRegistrationError& error) {
    refusal = error.what();
  }
  // The shared check refuses, not the language one.
  CHECK(refusal.find("shared services") != std::string::npos);
}

void an_incomplete_language_is_refused() {
  cursiv::DefaultServiceRegistry registry(shared);
  CHECK(support::throws<cursiv::ServiceRegistrationError>([&] {
    registry.registerServices(std::make_unique<cursiv::CoreServices>(shared));
  }));

  // Named, but without a parser: still refused.
  auto parserless = std::make_unique<cursiv::CoreServices>(shared);
  parserless->languageMetaData = {"ws", {".ws"}, {}};
  CHECK(support::throws<cursiv::ServiceRegistrationError>(
      [&] { registry.registerServices(std::move(parserless)); }));
  CHECK(registry.all().empty());
}

// A language registers in the workspace it was built over: its services
// already read that workspace's documents and index.
void a_language_of_another_workspace_is_refused() {
  support::World<> other;
  auto foreign = language(other.shared, "ws", {".ws"});
  cursiv::DefaultServiceRegistry registry(shared);
  CHECK(support::throws<cursiv::ServiceRegistrationError>(
      [&] { registry.registerServices(std::move(foreign)); }));
  CHECK(registry.all().empty());
  CHECK(!registry.hasServices("file:///a.ws"));
}

void a_uri_routes_by_extension() {
  cursiv::DefaultServiceRegistry registry(shared);
  const cursiv::CoreServices* const ws = enroll(registry, "ws", {".ws"});

  CHECK(&registry.getServices("file:///a/b.ws") == ws);
  CHECK(registry.hasServices("file:///a/b.ws"));
  // A workspace routinely holds files no language owns. `findServices` says so
  // with a null; `getServices` throws, because its caller asked for a language.
  CHECK(registry.findServices("file:///a/b.txt") == nullptr);
  CHECK(!registry.hasServices("file:///a/b.txt"));
  CHECK(support::throws<cursiv::ServiceRegistryError>(
      [&] { (void)registry.getServices("file:///a/b.txt"); }));
}

// The registration spelling and the URI spelling must map to the same row.
void extensions_match_however_they_are_spelled() {
  cursiv::DefaultServiceRegistry registry(shared);
  const cursiv::CoreServices* const one =
      enroll(registry, "one", {"Model"});  // no dot, upper case
  CHECK(registry.findServices("file:///a/b.model") == one);
  CHECK(registry.findServices("file:///a/b.MODEL") == one);
}

// An explicit id outranks everything, then the exact file name, then the
// extension.
void precedence_is_id_then_name_then_extension() {
  cursiv::DefaultServiceRegistry registry(shared);
  const cursiv::CoreServices* const byExt = enroll(registry, "ext", {".cfg"});
  const cursiv::CoreServices* const byName =
      enroll(registry, "name", {}, {"special.cfg"});
  const cursiv::CoreServices* const byId = enroll(registry, "id", {});

  CHECK(registry.findServices("file:///a/other.cfg") == byExt);
  CHECK(registry.findServices("file:///a/special.cfg") == byName);
  CHECK(registry.findServices("file:///a/special.cfg", "id") == byId);
  // An id nobody registered falls through to the URI, it does not veto.
  CHECK(registry.findServices("file:///a/special.cfg", "nope") == byName);
}

// A query or a fragment is not part of the file name, and a dotted directory
// gives no extension.
void routing_reads_the_file_name_only() {
  cursiv::DefaultServiceRegistry registry(shared);
  const cursiv::CoreServices* const ws = enroll(registry, "ws", {".ws"});
  CHECK(registry.findServices("file:///a/b.ws?v=2") == ws);
  CHECK(registry.findServices("file:///a/b.ws#top") == ws);
  CHECK(registry.findServices("file:///a.ws/b") == nullptr);
  CHECK(registry.findServices("file:///a/b/") == nullptr);
}

void routing_uses_the_decoded_uri_path() {
  cursiv::DefaultServiceRegistry registry(shared);
  const cursiv::CoreServices* const byExtension =
      enroll(registry, "extension", {".ws", ".host", ".env", "."});
  const cursiv::CoreServices* const byName =
      enroll(registry, "name", {}, {"Makefile", ".env"});

  CHECK(registry.findServices("untitled:Makefile") == byName);
  CHECK(registry.findServices("untitled:%4Dakefile?other.ws#top") == byName);
  CHECK(registry.findServices("mem://Makefile") == nullptr);
  CHECK(registry.findServices("mem://my.host?other.ws#top") == nullptr);
  CHECK(registry.findServices("mem://my.host/Makefile///") == byName);
  CHECK(registry.findServices("mem:///a.ws///") == byExtension);
  CHECK(registry.findServices("untitled:.ws") == nullptr);
  CHECK(registry.findServices("untitled:.env") == byName);
  CHECK(registry.findServices("mem:///..") == nullptr);
  CHECK(registry.findServices("mem:///...") == byExtension);
  CHECK(registry.findServices("mem:///a%2Fb%2Ews%2F") == byExtension);
}

void a_later_registration_replaces_the_mapping() {
  cursiv::DefaultServiceRegistry registry(shared);
  const cursiv::CoreServices* const first = enroll(registry, "first", {".cfg"});
  const cursiv::CoreServices* const second =
      enroll(registry, "second", {".cfg"});

  CHECK(registry.findServices("file:///a/b.cfg") == second);
  // Both are still registered languages; only the claim moved.
  CHECK(registry.all().size() == 2);
  CHECK(registry.all()[0] == first);
}

// Re-registering the same id replaces the old container and keeps the rank:
// registration order is the order a consumer walks.
void re_registering_an_id_keeps_its_rank() {
  cursiv::DefaultServiceRegistry registry(shared);
  const cursiv::CoreServices* const a = enroll(registry, "a", {".aa", ".ab"});
  const cursiv::CoreServices* const b = enroll(registry, "b", {".bb"});
  // `a` again, narrowed to one extension.
  const cursiv::CoreServices* const a2 = enroll(registry, "a", {".aa"});

  CHECK(registry.all().size() == 2);
  CHECK(registry.all()[0] == a2);
  CHECK(registry.all()[1] == b);
  CHECK(a != a2);
  CHECK(registry.findServices("file:///x.aa") == a2);
  // The extension it dropped routes to nothing, not to the old container.
  CHECK(registry.findServices("file:///x.ab") == nullptr);
  CHECK(registry.findServices("file:///x.bb") == b);
}

void a_replaced_container_outlives_its_documents() {
  bool destroyed = false;
  struct TrackedServices final : cursiv::CoreServices {
    bool& destroyed;
    explicit TrackedServices(bool& flag)
        : CoreServices(::shared), destroyed(flag) {}
    ~TrackedServices() noexcept override { destroyed = true; }
  };
  {
    cursiv::DefaultServiceRegistry registry(shared);
    auto first = std::make_unique<TrackedServices>(destroyed);
    first->languageMetaData = {"tracked", {".ws"}, {}};
    first->parser = ws::generated::Workspace::createParser();
    first->astReflection = ws::generated::Workspace::createAstReflection();
    cursiv::installDefaultCoreServices(*first);
    registry.registerServices(std::move(first));
    registry.registerServices(language(shared, "tracked", {".ws"}));
    CHECK(!destroyed);
    CHECK(registry.all().size() == 1);
  }
  CHECK(destroyed);
}

// Nothing at all was ever registered: its own sentence, and the null answers.
void an_empty_registry_says_so() {
  cursiv::DefaultServiceRegistry registry(shared);
  CHECK(registry.all().empty());
  CHECK(registry.findServices("file:///a/b.ws") == nullptr);
  CHECK(!registry.hasServices("file:///a/b.ws"));
  std::string refusal;
  try {
    (void)registry.getServices("file:///a/b.ws");
  } catch (const cursiv::ServiceRegistryError& error) {
    refusal = error.what();
  }
  CHECK(refusal.find("empty") != std::string::npos);
}

// No container is not a registration.
void a_null_registration_is_refused() {
  cursiv::DefaultServiceRegistry registry(shared);
  CHECK(support::throws<cursiv::ServiceRegistrationError>(
      [&] { registry.registerServices(nullptr); }));
}

// The later registration owns the extension, and the collision is reported.
void a_colliding_extension_is_said() {
  support::World<> world;
  auto& shared = world.shared;
  const auto& log = support::capture_observations(shared);

  shared.serviceRegistry->registerServices(language(shared, "one", {".x"}));
  CHECK(log.seen.empty());
  shared.serviceRegistry->registerServices(language(shared, "two", {".x"}));
  CHECK(log.seen.size() == 1);
  CHECK(log.seen[0].code == cursiv::ObservationCode::LanguageMappingCollision);
  CHECK(log.seen[0].languageId == "two");
  // The message names the normalised key, which is what routes.
  CHECK(log.seen[0].message.find("'.x'") != std::string::npos);
  // Re-registering a language is a replacement, never a collision with itself.
  shared.serviceRegistry->registerServices(language(shared, "two", {".x"}));
  CHECK(log.seen.size() == 1);
}

// A colliding file name is reported too.
void a_colliding_file_name_is_said() {
  support::World<> world;
  auto& shared = world.shared;
  const auto& log = support::capture_observations(shared);

  shared.serviceRegistry->registerServices(
      language(shared, "one", {".a"}, {"BUILD"}));
  shared.serviceRegistry->registerServices(
      language(shared, "two", {".b"}, {"BUILD"}));
  CHECK(log.seen.size() == 1);
  CHECK(log.seen[0].message.find("file name 'BUILD'") != std::string::npos);
}

}  // namespace

int main() {
  cursiv::installDefaultSharedCoreServices(shared);
  an_incomplete_shared_container_is_refused();
  an_incomplete_language_is_refused();
  a_language_of_another_workspace_is_refused();
  a_uri_routes_by_extension();
  extensions_match_however_they_are_spelled();
  precedence_is_id_then_name_then_extension();
  routing_reads_the_file_name_only();
  routing_uses_the_decoded_uri_path();
  a_later_registration_replaces_the_mapping();
  re_registering_an_id_keeps_its_rank();
  a_replaced_container_outlives_its_documents();
  an_empty_registry_says_so();
  a_null_registration_is_refused();
  a_colliding_extension_is_said();
  a_colliding_file_name_is_said();
  return cursiv::test::report("DefaultServiceRegistry_test");
}
