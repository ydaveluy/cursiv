#include "cursiv/rpc/ActiveRequests.hpp"

#include "cursiv/Check.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace {

using cursiv::detail::ActiveRequests;

void an_id_is_a_string_or_a_whole_number() {
  using cursiv::detail::is_request_id;
  // An integer is exact however large it is, a double only up to 2^53.
  for (const cursiv::JsonValue& id :
       {cursiv::JsonValue("a"), cursiv::JsonValue(""), cursiv::JsonValue(-1),
        cursiv::JsonValue(2147483648), cursiv::JsonValue(9007199254740994),
        cursiv::JsonValue(0x1p53)})
    CHECK(is_request_id(id));
  for (const cursiv::JsonValue& id :
       {cursiv::JsonValue(nullptr), cursiv::JsonValue(1.5),
        cursiv::JsonValue(0x1p54), cursiv::JsonValue(true),
        cursiv::JsonValue(cursiv::JsonValue::Array{})})
    CHECK(!is_request_id(id));
}

void an_id_serves_one_request_at_a_time() {
  ActiveRequests requests;
  CHECK(requests.add("1").has_value());
  CHECK(!requests.add("1").has_value());
  // The string "1", as its JSON text.
  CHECK(requests.add("\"1\"").has_value());
  requests.remove("1");
  CHECK(requests.add("1").has_value());
}

void a_request_is_cancelled_by_its_id() {
  ActiveRequests requests;
  const auto first = requests.add("1");
  const auto second = requests.add("2");
  const auto ended = requests.add("3");
  requests.remove("3");
  requests.cancel("1");
  requests.cancel("unknown");
  CHECK(first->stop_requested() && !second->stop_requested());
  requests.cancelAll();
  CHECK(second->stop_requested() && !ended->stop_requested());
  // Those that come later are not cancelled.
  CHECK(!requests.add("4")->stop_requested());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  an_id_is_a_string_or_a_whole_number();
  an_id_serves_one_request_at_a_time();
  a_request_is_cancelled_by_its_id();
  return cursiv::test::report("ActiveRequests_test");
}
