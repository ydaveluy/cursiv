#include "cursiv/runtime/LanguageServer.hpp"

#include <functional>
#include <string_view>
#include <utility>

#include "cursiv/runtime/MessageHandlers.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"

namespace cursiv {

namespace {

// The one value the parameters hold: a client wraps a value that is no object
// in an array.
const JsonValue& unwrapped(const JsonValue& params) {
  return params.isArray() && params.array().size() == 1 ? params.array().front()
                                                        : params;
}

}  // namespace

void LanguageServer::onRequest(
    std::string_view method,
    std::function<JsonValue(const JsonValue&, const CancellationToken&)>
        handler) {
  _handlers.add(method, [handler = std::move(handler)](
                            JsonValue&& params, const CancellationToken& token,
                            detail::JsonWriter& result) {
    result.write(handler(unwrapped(params), token));
  });
}

void LanguageServer::onNotification(
    std::string_view method, std::function<void(const JsonValue&)> handler) {
  _handlers.add(method, detail::MessageHandlers::Notification{
                            [handler = std::move(handler)](
                                JsonValue&& params) -> std::function<void()> {
                              return [&handler, params = std::move(params)] {
                                handler(unwrapped(params));
                              };
                            },
                            detail::NotificationKind::Write});
}

}  // namespace cursiv
