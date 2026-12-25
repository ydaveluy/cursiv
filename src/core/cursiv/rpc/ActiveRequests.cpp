#include "cursiv/rpc/ActiveRequests.hpp"

#include <cmath>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv::detail {

bool is_request_id(const JsonValue& id) {
  return id.isString() || id.isInteger() ||
         (id.isNumber() && std::trunc(id.number()) == id.number() &&
          std::abs(id.number()) <= 0x1p53);
}

std::optional<CancellationToken> ActiveRequests::add(const std::string& id) {
  const std::scoped_lock lock(_mutex);
  const auto [request, added] = _requests.try_emplace(id);
  if (!added) return std::nullopt;
  return request->second.get_token();
}

void ActiveRequests::remove(std::string_view id) {
  const std::scoped_lock lock(_mutex);
  if (const auto request = _requests.find(id); request != _requests.end())
    _requests.erase(request);
}

// Stopping runs the callbacks of the token, so never under the lock.
void ActiveRequests::cancel(std::string_view id) {
  CancellationTokenSource source(std::nostopstate);
  {
    const std::scoped_lock lock(_mutex);
    if (const auto request = _requests.find(id); request != _requests.end())
      source = request->second;
  }
  source.request_stop();
}

void ActiveRequests::cancelAll() {
  std::vector<CancellationTokenSource> sources;
  {
    const std::scoped_lock lock(_mutex);
    sources.reserve(_requests.size());
    for (const auto& [id, source] : _requests) sources.push_back(source);
  }
  for (CancellationTokenSource& source : sources) source.request_stop();
}

}  // namespace cursiv::detail
