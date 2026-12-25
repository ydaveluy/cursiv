#include "cursiv/workspace/DefaultConfigurationProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"

namespace cursiv {

namespace {

// One registration, one stable id. The protocol identifies a dynamic
// registration by the id the server chose, and a server that generated a fresh
// one per session could never unregister the previous.
constexpr std::string_view kDidChangeConfigurationId =
    "cursiv.workspace.didChangeConfiguration";

}  // namespace

// Matched by description against what `registry` declares: configuration
// is the one place a category must arrive as text.
std::vector<const cursiv::ValidationCategory*> detail::validation_categories(
    const JsonValue& validation, const ValidationRegistry& registry) {
  std::vector<const cursiv::ValidationCategory*> out;
  const JsonValue* names = &validation;
  if (names->isObject()) {
    names = names->object().find("categories");
    if (names == nullptr) return out;
  }
  if (!names->isArray()) return out;

  for (const JsonValue& name : names->array()) {
    if (!name.isString()) continue;
    const std::string& spelled = name.string();
    const cursiv::ValidationCategory* found = nullptr;
    // The built-in categories match by name whether or not a check declared
    // them yet ("fast" always means cursiv's `kFast`); the language's own
    // categories match through its registry.
    if (spelled == cursiv::kBuiltIn.description) {
      found = &cursiv::kBuiltIn;
    } else if (spelled == cursiv::kFast.description) {
      found = &cursiv::kFast;
    } else if (spelled == cursiv::kSlow.description) {
      found = &cursiv::kSlow;
    } else {
      for (const cursiv::ValidationCategory* category : registry.categories())
        if (category->description != nullptr &&
            spelled == category->description) {
          found = category;
          break;
        }
    }
    if (found != nullptr && std::ranges::find(out, found) == out.end())
      out.push_back(found);
  }
  return out;
}

DefaultConfigurationProvider::~DefaultConfigurationProvider() noexcept =
    default;

Subscription DefaultConfigurationProvider::onConfigurationSectionUpdate(
    ConfigurationSectionListener listener) {
  return detail::subscribe(_listeners, std::move(listener));
}

void DefaultConfigurationProvider::updateSectionConfiguration(
    const std::string& section, JsonValue value) {
  const std::scoped_lock lock(_mutex);
  _bySection.insert_or_assign(section, std::move(value));
}

// The listeners are told outside the lock: they may read the new settings.
void DefaultConfigurationProvider::receive(const JsonValue::Object& values) {
  for (const auto& [section, value] : values)
    updateSectionConfiguration(section, value);
  std::exception_ptr failure;
  for (const auto& [section, value] : values)
    detail::keep_first_failure(failure, [&] {
      detail::tell_every(
          _listeners, [&](const auto& listener) { listener(section, value); });
    });
  if (failure) std::rethrow_exception(failure);
}

std::vector<std::string> DefaultConfigurationProvider::sections() const {
  std::vector<std::string> names;
  for (const CoreServices* language : _shared.serviceRegistry->all()) {
    const std::string& id = language->languageMetaData.languageId;
    if (!id.empty() && std::ranges::find(names, id) == names.end())
      names.push_back(id);
  }
  return names;
}

void DefaultConfigurationProvider::initialize(
    const lsp::InitializeParams& params) {
  _supported = params.capabilities.workspace.has_value() &&
               params.capabilities.workspace->configuration.value_or(false);
  _dynamicRegistration =
      params.capabilities.workspace.has_value() &&
      params.capabilities.workspace->didChangeConfiguration.has_value() &&
      params.capabilities.workspace->didChangeConfiguration->dynamicRegistration
          .value_or(false);
}

// Subscribe before pulling: a change made meanwhile is then announced. Only a
// client that accepts the registration is asked; another may still send the
// notification itself.
void DefaultConfigurationProvider::initialized() {
  LanguageClient* const client = _shared.languageClient;
  const std::vector<std::string> names = sections();
  if (_dynamicRegistration && client != nullptr && !names.empty()) {
    JsonValue::Array section(names.begin(), names.end());
    client->sendRequest<lsp::RegistrationRequest>(
        {.registrations = {
             {.id = std::string(kDidChangeConfigurationId),
              .method =
                  std::string(lsp::DidChangeConfigurationNotification::kMethod),
              .registerOptions =
                  JsonValue::Object{{"section", std::move(section)}}}}});
  }
  pullConfiguration();
}

void DefaultConfigurationProvider::pullConfiguration() {
  LanguageClient* const client = _shared.languageClient;
  std::vector<std::string> names = sections();
  if (!_supported || client == nullptr || names.empty()) return;

  // No `scopeUri`: the workspace-level value of each section.
  lsp::ConfigurationParams request;
  request.items.reserve(names.size());
  for (const std::string& name : names) {
    lsp::ConfigurationItem item;
    item.section = name;
    request.items.push_back(std::move(item));
  }

  _changed.clear();
  // `this` outlives the answer: the provider is a slot of the shared container
  // and the container outlives the session that installed the client.
  client->sendRequest<lsp::ConfigurationRequest>(
      request, [this, names = std::move(names),
                pull = ++_lastPull](std::vector<JsonValue> values) {
        if (pull != _lastPull) return;
        // Matched by position, clamped by length. The protocol answers one
        // value per item in the order asked; a client that answers short is
        // wrong, and reading past its array would be worse than believing it.
        JsonValue::Object received;
        const std::size_t count = std::min(names.size(), values.size());
        for (std::size_t i = 0; i < count; ++i)
          if (!_changed.contains(names[i]))
            received[names[i]] = std::move(values[i]);
        receive(received);
      });
}

void DefaultConfigurationProvider::updateConfiguration(
    const lsp::DidChangeConfigurationParams& params) {
  // Pull clients announce a change without sending values. VS Code also
  // sends an empty object when a registered section has been removed.
  if (params.settings.isNull() ||
      (params.settings.isObject() && params.settings.object().empty())) {
    pullConfiguration();
  } else if (params.settings.isObject()) {
    const JsonValue::Object& values = params.settings.object();
    for (const auto& [section, value] : values) _changed.insert(section);
    receive(values);
  }
}

std::optional<JsonValue> DefaultConfigurationProvider::getConfiguration(
    std::string_view language, std::string_view configuration) const {
  const std::scoped_lock lock(_mutex);
  const auto it = _bySection.find(language);
  if (it == _bySection.end() || !it->second.isObject()) return std::nullopt;
  const JsonValue* value = it->second.object().find(configuration);
  if (value == nullptr) return std::nullopt;
  return *value;
}

}  // namespace cursiv
