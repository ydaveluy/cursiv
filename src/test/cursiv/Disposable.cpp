#include "cursiv/Disposable.hpp"

#include <functional>
#include <utility>

namespace cursiv::test {

Disposable::Disposable(std::function<void()> action)
    : _action(std::move(action)) {}

Disposable& Disposable::operator=(Disposable&& other) noexcept {
  Disposable taken(std::move(other));
  std::swap(_action, taken._action);
  return *this;
}

Disposable::~Disposable() {
  try {
    dispose();
  } catch (...) {  // NOLINT(bugprone-empty-catch): a destructor cannot throw
  }
}

void Disposable::dispose() {
  if (const auto action = std::exchange(_action, nullptr)) action();
}

}  // namespace cursiv::test
