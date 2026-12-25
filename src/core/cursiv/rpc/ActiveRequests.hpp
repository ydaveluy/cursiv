#pragma once

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"

namespace cursiv {
class JsonValue;
}  // namespace cursiv

namespace cursiv::detail {

// A string or a whole number.
[[nodiscard]] bool is_request_id(const JsonValue& id);

// The requests being answered, each by its id's JSON text, and the way to
// cancel them. Any thread may call it.
class ActiveRequests {
 public:
  // The token of a new request; nothing when its id is in use.
  [[nodiscard]] std::optional<CancellationToken> add(const std::string& id);
  // Called before the answer is written: the client may use the id again as
  // soon as it reads it.
  void remove(std::string_view id);

  void cancel(std::string_view id);
  void cancelAll();

 private:
  std::mutex _mutex;
  std::unordered_map<std::string, CancellationTokenSource,
                     TransparentStringHash, std::equal_to<>>
      _requests;
};

}  // namespace cursiv::detail
