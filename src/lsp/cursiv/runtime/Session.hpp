#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include "cursiv/execution/TaskQueue.hpp"
#include "cursiv/rpc/ActiveRequests.hpp"
#include "cursiv/rpc/ByteStream.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/runtime/ClientSupport.hpp"
#include "cursiv/runtime/Connection.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/runtime/MessageHandlers.hpp"
#include "cursiv/runtime/NotificationQueue.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Subscription.hpp"

namespace cursiv {
struct SharedLspServices;
}  // namespace cursiv

namespace cursiv::detail {

// One session of the services over a stream. Its thread reads the messages:
// the notifications go to the queue that writes the workspace, and the requests
// to a pool that reads it.
class Session final : public LanguageClient {
 public:
  Session(SharedLspServices& shared, ByteStream& stream);
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  // Cuts the build under way, cancels the requests and waits for their end.
  ~Session() override;

  // Reads messages until `exit` or the end of the stream. Whether the client
  // asked for `shutdown` before.
  [[nodiscard]] bool run();

 private:
  // The session is open from the answer to `initialize` until `shutdown`.
  // Outside it a request is refused, and a notification dropped both ways.
  enum class State : std::uint8_t { Unopened, Open, Closed };

  // A request holds its thread while it waits for a state, so there are many
  // more than an editor keeps waiting.
  static constexpr std::size_t kRequestThreads = 16;

  void send(std::string_view method, WriteParams params, Reply then) override;

  // False when the message says to exit.
  [[nodiscard]] bool receive(JsonValue&& message);
  void receiveRequest(const JsonValue& id, std::string_view method,
                      JsonValue&& params);
  void receiveNotification(std::string_view method, JsonValue&& params);
  void receiveReply(JsonValue::Object& message);

  void initialize(const JsonValue& id, JsonValue&& params);
  void shutdown(const JsonValue& id);
  void refuse(const JsonValue& id, const RequestError& error);

  SharedLspServices& _shared;
  Connection _connection;
  std::atomic<State> _state = State::Unopened;
  ClientSupport _client;
  MessageHandlers _handlers;

  ActiveRequests _active;
  // The requests to the client that wait for its answer.
  struct Pending {
    Reply then;
    NotificationKind kind = NotificationKind::Answer;
  };
  std::mutex _pendingMutex;
  std::unordered_map<std::int64_t, Pending> _pending;
  std::int64_t _lastId = 0;

  NotificationQueue _queue;
  Subscription _updates;
  // Destroyed first: a request it still answers reads the members above.
  TaskQueue _requests{kRequestThreads};
};

}  // namespace cursiv::detail
