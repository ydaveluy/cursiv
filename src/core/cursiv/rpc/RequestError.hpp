#pragma once

#include <cstdint>
#include <exception>
#include <stdexcept>
#include <string>

#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {

// The error codes of JSON-RPC and of the Language Server Protocol. A server may
// answer with others.
struct ErrorCodes {
  static constexpr std::int32_t ParseError = -32700;
  static constexpr std::int32_t InvalidRequest = -32600;
  static constexpr std::int32_t MethodNotFound = -32601;
  static constexpr std::int32_t InvalidParams = -32602;
  static constexpr std::int32_t InternalError = -32603;
  static constexpr std::int32_t ServerNotInitialized = -32002;
  static constexpr std::int32_t UnknownErrorCode = -32001;
  static constexpr std::int32_t RequestFailed = -32803;
  static constexpr std::int32_t ServerCancelled = -32802;
  static constexpr std::int32_t ContentModified = -32801;
  static constexpr std::int32_t RequestCancelled = -32800;
};

// Thrown while a request is handled, it becomes the request's answer.
class RequestError : public std::runtime_error {
 public:
  explicit RequestError(const std::string& message,
                        std::int32_t code = ErrorCodes::RequestFailed,
                        JsonValue data = {});

  [[nodiscard]] std::int32_t code() const noexcept { return _code; }
  // Null for an error without data.
  [[nodiscard]] const JsonValue& data() const noexcept { return _data; }

 private:
  std::int32_t _code;
  JsonValue _data;
};

namespace detail {

// What a request that threw `failure` is answered with.
[[nodiscard]] RequestError request_error(const std::exception_ptr& failure);

// The JSON-RPC message that answers `error`. A null `id` leaves the id out.
[[nodiscard]] JsonValue error_answer(const JsonValue* id,
                                     const RequestError& error);

}  // namespace detail

}  // namespace cursiv
