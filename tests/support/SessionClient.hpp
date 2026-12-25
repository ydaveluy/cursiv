// A client of a server in this process, over a stream in memory.
#pragma once

#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Serialization.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/runtime/LanguageServerRuntime.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "support/Wire.hpp"

namespace support {

// Sends typed requests to the one session on `shared`. A language client the
// test installed stays, and hears what the server says.
class SessionClient {
 public:
  explicit SessionClient(cursiv::SharedLspServices& shared) : _shared(shared) {}

  // Starts the session.
  cursiv::lsp::InitializeResult initialize(
      const cursiv::lsp::InitializeParams& params = {}) {
    cursiv::LanguageClient* const installed = _shared.languageClient;
    _session = std::make_unique<Session>(_shared);
    auto answer = send<cursiv::lsp::InitializeRequest>(params);
    answer.wait();
    if (installed != nullptr) _shared.languageClient = installed;
    return answer.get();
  }

  // The answer; an error answer is a `RequestError`.
  template <class M>
  [[nodiscard]] std::future<typename M::Result> send(
      const typename M::Params& params) {
    std::promise<typename M::Result> promise;
    auto answer = promise.get_future();
    _session->request(
        M::kMethod, to_json(params),
        [promise = std::make_shared<decltype(promise)>(std::move(promise))](
            cursiv::JsonValue::Object& reply) {
          try {
            if (const auto* const error = reply.find("error"))
              throw cursiv::RequestError(
                  error->object().at("message").string(),
                  static_cast<int>(error->object().at("code").integer()));
            typename M::Result result{};
            cursiv::lsp::readJson(std::move(reply.at("result")), result);
            promise->set_value(std::move(result));
          } catch (...) {
            promise->set_exception(std::current_exception());
          }
        });
    return answer;
  }
  template <class M>
  typename M::Result ask(const typename M::Params& params) {
    return send<M>(params).get();
  }
  template <class M>
  void notify(const typename M::Params& params) {
    _session->wire.send(cursiv::JsonValue::Object{{"jsonrpc", "2.0"},
                                                  {"method", M::kMethod},
                                                  {"params", to_json(params)}});
  }

 private:
  struct Session {
    using Reply = std::function<void(cursiv::JsonValue::Object&)>;

    Wire wire;
    std::mutex mutex;
    std::unordered_map<std::int64_t, Reply> waiting;
    std::int64_t lastId = 0;
    std::future<int> served;
    std::jthread reading;

    explicit Session(cursiv::SharedLspServices& shared)
        : served(std::async(std::launch::async,
                            [this, &shared] {
                              return cursiv::startLanguageServer(shared,
                                                                 wire.server);
                            })),
          reading([this] {
            while (auto message = wire.read()) receive(message->object());
          }) {}
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() {
      wire.requests.close();
      served.wait();
      wire.responses.close();
    }

    void request(std::string_view method, cursiv::JsonValue params,
                 Reply then) {
      const std::scoped_lock lock(mutex);
      waiting.emplace(++lastId, std::move(then));
      wire.send(cursiv::JsonValue::Object{{"jsonrpc", "2.0"},
                                          {"id", lastId},
                                          {"method", method},
                                          {"params", std::move(params)}});
    }
    void receive(cursiv::JsonValue::Object& message) {
      if (message.contains("method")) return;
      Reply then;
      {
        const std::scoped_lock lock(mutex);
        then = std::move(waiting.at(message.at("id").integer()));
      }
      then(message);
    }
  };

  cursiv::SharedLspServices& _shared;
  std::unique_ptr<Session> _session;
};

}  // namespace support
