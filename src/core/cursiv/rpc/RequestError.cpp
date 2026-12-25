#include "cursiv/rpc/RequestError.hpp"

#include <cstdint>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {

RequestError::RequestError(const std::string& message, std::int32_t code,
                           JsonValue data)
    : std::runtime_error(message), _code(code), _data(std::move(data)) {}

RequestError detail::request_error(const std::exception_ptr& failure) {
  try {
    std::rethrow_exception(failure);
  } catch (const RequestError& error) {
    return error;
  } catch (const OperationCancelled&) {
    return RequestError("Request cancelled", ErrorCodes::RequestCancelled);
  } catch (const JsonError& error) {
    return RequestError(error.what(), ErrorCodes::InvalidParams);
  } catch (const std::exception& error) {
    return RequestError(error.what(), ErrorCodes::InternalError);
  } catch (...) {
    return RequestError("Unknown exception", ErrorCodes::InternalError);
  }
}

JsonValue detail::error_answer(const JsonValue* id, const RequestError& error) {
  JsonValue::Object body{{"code", error.code()}, {"message", error.what()}};
  if (!error.data().isNull()) body.append("data", error.data());
  JsonValue::Object message{{"jsonrpc", "2.0"}};
  if (id != nullptr) message.append("id", *id);
  message.append("error", std::move(body));
  return message;
}

}  // namespace cursiv
