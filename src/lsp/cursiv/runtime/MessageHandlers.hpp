#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "cursiv/protocol/Message.hpp"
#include "cursiv/protocol/Serialization.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"

namespace cursiv::detail {

// What a notification is to the requests behind it: a `Write` is waited for to
// its end, an `Update` (a document update, the scan, or the settings asked of
// the client) until it announces its changes, and an `Answer` (another reply,
// or a change of settings) not at all.
enum class NotificationKind : std::uint8_t { Write, Update, Answer };

// What answers each request and receives each notification, by method.
struct MessageHandlers {
  template <class Handler>
  using Table = std::unordered_map<std::string, Handler, TransparentStringHash,
                                   std::equal_to<>>;

  // Reads the parameters, null when there are none, and writes the result.
  using Request = std::function<void(
      JsonValue&& params, const CancellationToken& token, JsonWriter& result)>;
  // Reads the parameters and returns the call to run with them, so that what
  // cannot be read never takes the place of an update.
  struct Notification {
    std::function<std::function<void()>(JsonValue&& params)> read;
    NotificationKind kind = NotificationKind::Write;
  };

  Table<Request> requests;
  Table<Notification> notifications;

  // The last handler added is the one used.
  void add(std::string_view method, Request handler) {
    requests.insert_or_assign(std::string(method), std::move(handler));
  }
  void add(std::string_view method, Notification handler) {
    notifications.insert_or_assign(std::string(method), std::move(handler));
  }

  // `call` answers `M::Params` and a token with a `M::Result`.
  template <lsp::ClientRequest M, class Call>
  void onRequest(Call call) {
    add(M::kMethod, [call = std::move(call)](JsonValue&& json,
                                             const CancellationToken& token,
                                             JsonWriter& result) {
      typename M::Params params{};
      lsp::readJson(std::move(json), params);
      const typename M::Result value = call(params, token);
      lsp::writeJson(value, result);
    });
  }

  // `call` receives `M::Params`.
  template <lsp::ClientNotification M, class Call>
  void onNotification(NotificationKind kind, Call call) {
    add(M::kMethod,
        Notification{[call = std::move(call)](
                         JsonValue&& json) -> std::function<void()> {
                       typename M::Params params{};
                       lsp::readJson(std::move(json), params);
                       return [&call, params = std::move(params)] {
                         call(params);
                       };
                     },
                     kind});
  }
};

}  // namespace cursiv::detail
