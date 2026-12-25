#include "cursiv/runtime/LanguageClient.hpp"

#include <functional>
#include <string_view>
#include <utility>

#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"

namespace cursiv {

namespace {

// Writes the parameters of a message sent by its name.
auto params_of(const JsonValue& params) {
  return [&params](detail::JsonWriter& message) {
    if (params.isNull()) return;
    message.plainKey("params");
    if (params.isObject()) return message.write(params);
    const auto one = message.begin();
    message.element();
    message.write(params);
    message.endArray(one);
  };
}

}  // namespace

void LanguageClient::sendNotification(std::string_view method,
                                      const JsonValue& params) {
  send(method, params_of(params), {});
}

void LanguageClient::sendRequest(std::string_view method,
                                 const JsonValue& params,
                                 std::function<void(JsonValue)> then) {
  send(method, params_of(params), [then = std::move(then)](JsonValue&& json) {
    if (then) then(std::move(json));
  });
}

}  // namespace cursiv
