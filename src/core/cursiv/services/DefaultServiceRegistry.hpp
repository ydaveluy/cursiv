#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultSharedCoreService.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"

// Three routing tables, one row per key. A later registration replaces the
// mapping an earlier language claimed.

namespace cursiv {

class DefaultServiceRegistry : public ServiceRegistry,
                               protected DefaultSharedCoreService {
 public:
  using DefaultSharedCoreService::DefaultSharedCoreService;

  void registerServices(std::unique_ptr<CoreServices> services) override;

  [[nodiscard]] const CoreServices& getServices(
      std::string_view uri, std::string_view languageId = {}) const override;
  [[nodiscard]] const CoreServices* findServices(
      std::string_view uri, std::string_view languageId = {}) const override;

  [[nodiscard]] std::span<const CoreServices* const> all()
      const noexcept override {
    return _routes.all;
  }

 private:
  using ByName =
      std::unordered_map<std::string, const CoreServices*,
                         detail::TransparentStringHash, std::equal_to<>>;

  [[nodiscard]] static const CoreServices* lookup(
      const ByName& table, std::string_view key) noexcept;

  // `all` lists the current routing targets, in registration order.
  struct Routes {
    std::vector<const CoreServices*> all;
    ByName byLanguageId;
    ByName byExtension;
    ByName byFileName;
  };

  // Owns active and released containers: documents may still name a released
  // language.
  std::vector<std::unique_ptr<CoreServices>> _owned;
  Routes _routes;
};

}  // namespace cursiv
