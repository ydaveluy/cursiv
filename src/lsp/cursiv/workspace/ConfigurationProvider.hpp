// The client's settings by section, a section being a language id.
// `initialized` sends the pull and returns; listeners are told of the answer.
#pragma once

#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"

namespace cursiv {

// Told of each value a notification or a pull brings, even one it already had.
using ConfigurationSectionListener =
    std::function<void(std::string_view section, const JsonValue& value)>;

namespace detail {

// The categories a language's `validation` setting names, matched against
// `registry` and the built-ins, from `[...]` or `{"categories": [...]}`.
[[nodiscard]] std::vector<const cursiv::ValidationCategory*>
validation_categories(const JsonValue& validation,
                      const ValidationRegistry& registry);

}  // namespace detail

class ConfigurationProvider {
 public:
  virtual ~ConfigurationProvider() noexcept = default;

  // Listeners are read without a lock as values arrive: subscribed and dropped
  // before the first one or after the last.
  [[nodiscard]] virtual Subscription onConfigurationSectionUpdate(
      ConfigurationSectionListener) = 0;

  // Pulling settings and registering for changes are independent capabilities.
  virtual void initialize(const lsp::InitializeParams&) = 0;

  // Registers for the change notification if the client accepts it, and pulls
  // the current values.
  virtual void initialized() = 0;

  // `workspace/didChangeConfiguration`: each key of `settings` is a section,
  // whose value replaces the section whole. Null or empty settings pull afresh.
  virtual void updateConfiguration(
      const lsp::DidChangeConfigurationParams&) = 0;

  // The value of `configuration` in `language`'s section, as the client last
  // gave it. `nullopt` when it never arrived, which differs from a null value.
  [[nodiscard]] virtual std::optional<JsonValue> getConfiguration(
      std::string_view language, std::string_view configuration) const = 0;
};

}  // namespace cursiv
