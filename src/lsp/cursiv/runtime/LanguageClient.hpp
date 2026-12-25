#pragma once

#include <functional>
#include <string_view>
#include <utility>

#include "cursiv/protocol/Message.hpp"
#include "cursiv/protocol/Serialization.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"

namespace cursiv {

// The client of the session, to which any thread may send any message. Outside
// the session, which goes from the answer to `initialize` until `shutdown`, a
// message is dropped.
//
// A message of the protocol is sent by its type, from
// `cursiv/protocol/Messages.hpp`, and any other by its name. The answer to a
// request is given to `then` where the workspace is written, so `then` never
// waits for a build. An error goes to the observability sink instead.
class LanguageClient {
 public:
  virtual ~LanguageClient() noexcept = default;

  template <lsp::ServerNotification M>
  void sendNotification(const typename M::Params& params) {
    send(M::kMethod, ParamsOf{params}, {});
  }

  template <lsp::ServerRequest M>
    requires lsp::HasParams<M>
  void sendRequest(const typename M::Params& params,
                   std::function<void(typename M::Result)> then = {}) {
    send(M::kMethod, ParamsOf{params}, reply<M>(std::move(then)));
  }
  template <lsp::ServerRequest M>
    requires(!lsp::HasParams<M>)
  void sendRequest(std::function<void(typename M::Result)> then = {}) {
    send(M::kMethod, [](detail::JsonWriter&) {}, reply<M>(std::move(then)));
  }

  // Null sends no parameters. A value that is no object goes in an array of
  // one, as JSON-RPC asks for an object or an array.
  void sendNotification(std::string_view method,
                        const JsonValue& params = nullptr);
  void sendRequest(std::string_view method, const JsonValue& params,
                   std::function<void(JsonValue)> then);

 protected:
  using WriteParams = cursiv::FunctionRef<void(detail::JsonWriter&)>;
  using Reply = std::function<void(JsonValue&&)>;

  // Sends a request when there is a `then`, else a notification. `params`
  // writes the `params` member of the message, or nothing.
  virtual void send(std::string_view method, WriteParams params,
                    Reply then) = 0;

 private:
  template <class Params>
  struct ParamsOf {
    const Params& params;
    void operator()(detail::JsonWriter& message) const {
      message.plainKey("params");
      lsp::writeJson(params, message);
    }
  };
  template <class Params>
  ParamsOf(const Params&) -> ParamsOf<Params>;

  template <class M>
  static Reply reply(std::function<void(typename M::Result)> then) {
    return [then = std::move(then)](JsonValue&& json) {
      if (!then) return;
      typename M::Result result{};
      lsp::readJson(std::move(json), result);
      then(std::move(result));
    };
  }
};

}  // namespace cursiv
