// What a service hands to whoever listens to its events, and how it tells them.
#pragma once

#include <exception>
#include <memory>
#include <utility>
#include <vector>

namespace cursiv {

// Listens until its last copy is destroyed. It may outlive the service.
using Subscription = std::shared_ptr<const void>;

namespace detail {

template <class Listener>
using Listeners = std::vector<std::weak_ptr<const Listener>>;

template <class Listener>
[[nodiscard]] Subscription subscribe(Listeners<Listener>& listeners,
                                     Listener listener) {
  std::erase_if(listeners, [](const auto& entry) { return entry.expired(); });
  auto held = std::make_shared<const Listener>(std::move(listener));
  listeners.push_back(held);
  return held;
}

template <class Call>
void keep_first_failure(std::exception_ptr& failure, Call&& call) {
  try {
    call();
  } catch (...) {
    if (!failure) failure = std::current_exception();
  }
}

// Finish the whole list before reporting the first failure.
template <class Listener, class Tell>
void tell_every(const Listeners<Listener>& listeners, Tell&& tell) {
  std::exception_ptr failure;
  for (const auto& entry : listeners)
    if (const auto listener = entry.lock())
      keep_first_failure(failure, [&] { tell(*listener); });
  if (failure) std::rethrow_exception(failure);
}

}  // namespace detail

}  // namespace cursiv
