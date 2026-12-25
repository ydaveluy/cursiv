#include "cursiv/rpc/RequestError.hpp"

#include <cstdint>
#include <exception>
#include <stdexcept>
#include <string>

#include "cursiv/Check.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace {

using cursiv::ErrorCodes;

template <class Throw>
cursiv::RequestError error_of(Throw fail) {
  try {
    fail();
  } catch (...) {
    return cursiv::detail::request_error(std::current_exception());
  }
  return cursiv::RequestError("nothing was thrown", 0);
}

void a_failure_becomes_the_error_it_stands_for() {
  const auto own = error_of(
      [] { throw cursiv::RequestError("no", 7, cursiv::JsonValue("why")); });
  CHECK(own.code() == 7 && own.data() == "why" &&
        own.what() == std::string("no"));
  CHECK(cursiv::RequestError("no").code() == ErrorCodes::RequestFailed);
  CHECK(error_of([] { cursiv::OperationCancelled::raise(); }).code() ==
        ErrorCodes::RequestCancelled);
  CHECK(error_of([] { throw cursiv::JsonError("bad"); }).code() ==
        ErrorCodes::InvalidParams);
  const auto failed = error_of([] { throw std::runtime_error("broken"); });
  CHECK(failed.code() == ErrorCodes::InternalError &&
        failed.what() == std::string("broken"));
  CHECK(error_of([] { throw 42; }).code() == ErrorCodes::InternalError);
}

void an_answer_holds_the_id_and_the_data_it_has() {
  const cursiv::JsonValue id = "a";
  CHECK(cursiv::detail::error_answer(&id, cursiv::RequestError("no", 7)) ==
        cursiv::JsonValue::parse(
            R"({"jsonrpc":"2.0","id":"a","error":{"code":7,"message":"no"}})"));
  CHECK(cursiv::detail::error_answer(
            nullptr, cursiv::RequestError("no", 7, cursiv::JsonValue(1))) ==
        cursiv::JsonValue::parse(
            R"({"jsonrpc":"2.0","error":{"code":7,"message":"no","data":1}})"));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_failure_becomes_the_error_it_stands_for();
  an_answer_holds_the_id_and_the_data_it_has();
  return cursiv::test::report("RequestError_test");
}
