#include "cursiv/runtime/Session.hpp"

#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Serialization.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/rpc/ActiveRequests.hpp"
#include "cursiv/rpc/ByteStream.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/runtime/ClientSupport.hpp"
#include "cursiv/runtime/Connection.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/runtime/MessageHandlers.hpp"
#include "cursiv/runtime/NotificationQueue.hpp"
#include "cursiv/runtime/StandardHandlers.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"

namespace cursiv::detail {
namespace {

// The standard messages, and the language's own in their place.
MessageHandlers handlers_of(SharedLspServices& shared,
                            const ClientSupport& client) {
  MessageHandlers handlers = standard_handlers(shared, client);
  const MessageHandlers& own = shared.languageServer->messageHandlers();
  for (const auto& [method, handler] : own.requests)
    handlers.add(method, handler);
  for (const auto& [method, handler] : own.notifications)
    handlers.add(method, handler);
  return handlers;
}

// The answer to a request, whose result `write` writes, or its error. After a
// cancellation it is always the error: half a result is never an answer.
JsonWriter answer_to(const JsonValue& id, const CancellationToken& token,
                     FunctionRef<void(JsonWriter&)> write) {
  try {
    JsonWriter message = Connection::message();
    const auto object = message.begin();
    message.plainKey("jsonrpc");
    message.write("2.0");
    message.plainKey("id");
    message.write(id);
    message.plainKey("result");
    write(message);
    throwIfCancelled(token);
    message.endObject(object);
    return message;
  } catch (...) {
    JsonWriter message = Connection::message();
    message.write(error_answer(
        &id, token.stop_requested() ? RequestError("Request cancelled",
                                                   ErrorCodes::RequestCancelled)
                                    : request_error(std::current_exception())));
    return message;
  }
}

}  // namespace

Session::Session(SharedLspServices& shared, ByteStream& stream)
    : _shared(shared),
      _connection(stream),
      _handlers(handlers_of(shared, _client)),
      _queue(shared),
      _updates(shared.documentBuilder->onUpdate(
          [this](std::span<const std::string_view>,
                 std::span<const std::string_view>) {
            _queue.changesAnnounced();
          })) {}

// The requests first: a write under way may wait for one that reads. The queue
// next: its builds publish through the client.
Session::~Session() {
  _active.cancelAll();
  _queue.stop();
}

bool Session::run() {
  try {
    for (bool open = true; open;) {
      std::optional<JsonValue> message;
      try {
        message = _connection.read();
      } catch (const JsonError& error) {
        refuse(nullptr, RequestError(error.what(), ErrorCodes::ParseError));
        continue;
      }
      open = message.has_value() && receive(std::move(*message));
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch)
    // The stream is lost, or the process lacks memory or threads: the session
    // ends as at `exit`.
  }
  return _state.exchange(State::Closed) == State::Closed;
}

bool Session::receive(JsonValue&& message) {
  const auto invalid = [this](const JsonValue& id, const char* what) {
    refuse(id, RequestError(what, ErrorCodes::InvalidRequest));
    return true;
  };
  if (!message.isObject())
    return invalid(nullptr, "a message must be a JSON object");
  JsonValue::Object& members = message.object();
  const JsonValue* const id = members.find("id");
  const JsonValue* const method = members.find("method");
  if (method == nullptr) {
    if (id == nullptr)
      return invalid(nullptr, "a message must have a method or an id");
    receiveReply(members);
    return true;
  }
  if (id != nullptr && !is_request_id(*id))
    return invalid(nullptr, "an id must be a string or a whole number");
  if (!method->isString())
    return invalid(id != nullptr ? *id : JsonValue(),
                   "a method must be a string");
  JsonValue params;
  if (JsonValue* const given = members.find("params"))
    params = std::move(*given);
  if (id != nullptr)
    receiveRequest(*id, method->string(), std::move(params));
  else if (method->string() == lsp::ExitNotification::kMethod)
    return false;
  else
    receiveNotification(method->string(), std::move(params));
  return true;
}

void Session::receiveRequest(const JsonValue& id, std::string_view method,
                             JsonValue&& params) {
  const State state = _state;
  if (state == State::Closed)
    return refuse(id, RequestError("the server is shut down",
                                   ErrorCodes::InvalidRequest));
  if (method == lsp::InitializeRequest::kMethod) {
    if (state == State::Open)
      return refuse(id, RequestError("the server is already initialized",
                                     ErrorCodes::InvalidRequest));
    return initialize(id, std::move(params));
  }
  if (state == State::Unopened)
    return refuse(id, RequestError("the server is not initialized",
                                   ErrorCodes::ServerNotInitialized));
  if (method == lsp::ShutdownRequest::kMethod) return shutdown(id);
  const auto handler = _handlers.requests.find(method);
  if (handler == _handlers.requests.end())
    return refuse(id, RequestError("unknown method: " + std::string(method),
                                   ErrorCodes::MethodNotFound));
  const std::string key = id.toJsonString();
  const std::optional<CancellationToken> token = _active.add(key);
  if (!token)
    return refuse(id, RequestError("the request id is already in use",
                                   ErrorCodes::InvalidRequest));
  // The notifications sent before it are counted here, where the client's
  // order is known.
  _requests.add([this, id, key, token = *token, &handler = handler->second,
                 params = std::move(params),
                 behind = _queue.posted()]() mutable {
    JsonWriter answer = answer_to(id, token, [&](JsonWriter& result) {
      _queue.waitApplied(behind, token);
      handler(std::move(params), token, result);
    });
    _active.remove(key);
    _connection.write(answer);
  });
}

void Session::receiveNotification(std::string_view method, JsonValue&& params) {
  if (_state != State::Open) return;
  if (method == lsp::CancelNotification::kMethod) {
    if (const JsonValue* const id = params.field("id"))
      _active.cancel(id->toJsonString());
    return;
  }
  const auto handler = _handlers.notifications.find(method);
  if (handler == _handlers.notifications.end()) return;
  std::function<void()> task;
  NotificationKind kind = handler->second.kind;
  try {
    task = handler->second.read(std::move(params));
  } catch (...) {
    // The queue reports it, like any failure.
    task = [failure = std::current_exception()] {
      std::rethrow_exception(failure);
    };
    kind = NotificationKind::Answer;
  }
  _queue.post(handler->first, std::move(task), kind);
}

// An answer runs where the workspace is written.
void Session::receiveReply(JsonValue::Object& message) {
  const JsonValue* const id = message.find("id");
  Pending pending;
  if (id->isInteger()) {
    const std::scoped_lock lock(_pendingMutex);
    if (auto found = _pending.extract(id->integer()))
      pending = std::move(found.mapped());
  }
  if (!pending.then) return;
  _queue.post(
      "the client's reply",
      [then = std::move(pending.then), reply = std::move(message)]() mutable {
        const JsonValue* const error = reply.find("error");
        if (error != nullptr && !error->isNull())
          throw std::runtime_error(error->toJsonString());
        then(std::move(reply.at("result")));
      },
      pending.kind);
}

// A refused `initialize` may be tried again: what the client supports is kept
// for the accepted one.
void Session::initialize(const JsonValue& id, JsonValue&& params) {
  bool accepted = false;
  JsonWriter answer = answer_to(id, kNoCancel, [&](JsonWriter& result) {
    lsp::InitializeParams given;
    lsp::readJson(std::move(params), given);
    const ClientSupport client = client_support(given);
    lsp::writeJson(_shared.languageServer->initialize(given), result);
    _client = client;
    accepted = true;
  });
  // Before the answer: what is sent as soon as the client reads it is not
  // dropped.
  if (accepted) _state = State::Open;
  _connection.write(answer);
}

// A save and the language's own notifications still run, on the workspace built
// before them; no other build is worth waiting for.
void Session::shutdown(const JsonValue& id) {
  _state = State::Closed;
  _active.cancelAll();
  JsonWriter answer = answer_to(id, kNoCancel, [&](JsonWriter& result) {
    _queue.finish();
    result.write(nullptr);
  });
  _connection.write(answer);
}

void Session::refuse(const JsonValue& id, const RequestError& error) {
  JsonWriter message = Connection::message();
  message.write(error_answer(&id, error));
  _connection.write(message);
}

void Session::send(std::string_view method, WriteParams params, Reply then) {
  if (_state != State::Open) return;
  std::int64_t id = 0;
  if (then) {
    const std::scoped_lock lock(_pendingMutex);
    id = ++_lastId;
    // The settings cut the build before them: it would validate without them.
    _pending.emplace(id, Pending{std::move(then),
                                 method == lsp::ConfigurationRequest::kMethod
                                     ? NotificationKind::Update
                                     : NotificationKind::Answer});
  }
  JsonWriter message = Connection::message();
  const auto object = message.begin();
  message.plainKey("jsonrpc");
  message.write("2.0");
  if (id != 0) {
    message.plainKey("id");
    message.write(id);
  }
  message.plainKey("method");
  message.write(method);
  params(message);
  message.endObject(object);
  _connection.write(message);
}

}  // namespace cursiv::detail
