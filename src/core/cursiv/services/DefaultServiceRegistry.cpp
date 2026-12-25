#include "cursiv/services/DefaultServiceRegistry.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LanguageMetaData.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/UriUtils.hpp"

namespace cursiv {

void DefaultServiceRegistry::registerServices(
    std::unique_ptr<CoreServices> services) {
  if (services == nullptr)
    throw ServiceRegistrationError("cursiv: no services to register");

  // A container missing a required slot is refused here, the shared container
  // included.
  if (const std::string_view missing = shared.firstMissingService();
      !missing.empty())
    throw ServiceRegistrationError("cursiv: the shared services are missing '" +
                                   std::string(missing) + "'");

  const LanguageMetaData& meta = services->languageMetaData;
  if (meta.languageId.empty())
    throw ServiceRegistrationError(
        "cursiv: a language is registered by its id, which is empty");
  if (const std::string_view missing = services->firstMissingService();
      !missing.empty())
    throw ServiceRegistrationError("cursiv: language '" + meta.languageId +
                                   "' is missing service '" +
                                   std::string(missing) + "'");
  // Its services were built over another workspace, and would index and
  // resolve there.
  if (&services->shared() != &shared)
    throw ServiceRegistrationError("cursiv: language '" + meta.languageId +
                                   "' was built for another workspace");

  // Written in a copy: a refusal leaves the routes as they were.
  const CoreServices* const language = services.get();
  const CoreServices* const old = lookup(_routes.byLanguageId, meta.languageId);
  Routes routes = _routes;
  if (old) {
    const auto obsolete = [old](const auto& row) { return row.second == old; };
    std::erase_if(routes.byLanguageId, obsolete);
    std::erase_if(routes.byExtension, obsolete);
    std::erase_if(routes.byFileName, obsolete);
    std::ranges::replace(routes.all, old, language);
  } else {
    routes.all.push_back(language);
  }
  std::vector<Observation> collisions;
  const auto claim = [&](ByName& table, std::string key, const char* kind) {
    if (key.empty()) return;
    auto& row = *table.try_emplace(std::move(key), language).first;
    if (row.second == language) return;
    collisions.push_back({.severity = ObservationSeverity::Warning,
                          .code = ObservationCode::LanguageMappingCollision,
                          .message = std::string("two languages claim ") +
                                     kind + " '" + row.first + "'",
                          .uri = {},
                          .languageId = meta.languageId});
    row.second = language;
  };
  claim(routes.byLanguageId, meta.languageId, "language id");
  for (const auto& extension : meta.fileExtensions)
    claim(routes.byExtension, normalizeExtension(extension), "extension");
  for (const auto& name : meta.fileNames)
    claim(routes.byFileName, name, "file name");
  _owned.push_back(std::move(services));
  _routes = std::move(routes);
  for (const Observation& collision : collisions)
    shared.observabilitySink->publish(collision);
}

const CoreServices* DefaultServiceRegistry::lookup(
    const ByName& table, std::string_view key) noexcept {
  const auto it = table.find(key);
  return it == table.end() ? nullptr : it->second;
}

const CoreServices* DefaultServiceRegistry::findServices(
    std::string_view uri, std::string_view languageId) const {
  if (!languageId.empty())
    if (const CoreServices* const claimed =
            lookup(_routes.byLanguageId, languageId))
      return claimed;
  if (const CoreServices* const named =
          lookup(_routes.byFileName, uriFileName(uri)))
    return named;
  return lookup(_routes.byExtension, uriExtension(uri));
}

const CoreServices& DefaultServiceRegistry::getServices(
    std::string_view uri, std::string_view languageId) const {
  // An empty registry is its own failure: nothing was ever installed, which
  // no URI-shaped message would say.
  if (_routes.byLanguageId.empty())
    throw ServiceRegistryError(
        "cursiv: the service registry is empty -- no language was "
        "registered");
  if (const CoreServices* const services = findServices(uri, languageId))
    return *services;
  throw ServiceRegistryError("cursiv: no language claims '" + std::string(uri) +
                             "'");
}

}  // namespace cursiv
