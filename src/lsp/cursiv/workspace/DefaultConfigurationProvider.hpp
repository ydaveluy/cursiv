// One map from a section, a registered language, to the client's whole value
// for it. A pull's answer is read by position, in the order it asked.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"

namespace cursiv {

class DefaultConfigurationProvider : public ConfigurationProvider {
 public:
  explicit DefaultConfigurationProvider(
      const SharedLspServices& shared) noexcept
      : _shared(shared) {}

  void initialize(const lsp::InitializeParams&) override;
  void initialized() override;

  void updateConfiguration(const lsp::DidChangeConfigurationParams&) override;
  [[nodiscard]] std::optional<JsonValue> getConfiguration(
      std::string_view language, std::string_view configuration) const override;

  [[nodiscard]] Subscription onConfigurationSectionUpdate(
      ConfigurationSectionListener) override;

 protected:
  // Stores the section's value and tells no one.
  void updateSectionConfiguration(const std::string& section, JsonValue value);

 private:
  // The language ids of every registered language, in registration order,
  // deduplicated.
  [[nodiscard]] std::vector<std::string> sections() const;
  // Asks for these sections, and drops the answer to an earlier pull.
  void pullConfiguration(std::vector<std::string> names);
  // Stores the value of every section, then tells the listeners of each.
  void receive(const JsonValue::Object& values);

  const SharedLspServices& _shared;
  // Transparent, so a lookup by `string_view` materialises no string.
  std::map<std::string, JsonValue, std::less<>> _bySection;
  mutable std::mutex _mutex;
  detail::Listeners<ConfigurationSectionListener> _listeners;
  // The number of the last pull, the only one whose answer counts.
  std::uint64_t _lastPull = 0;
  bool _supported = false;
  // Whether the client accepts a `didChangeConfiguration` registration.
  bool _dynamicRegistration = false;
};

}  // namespace cursiv
