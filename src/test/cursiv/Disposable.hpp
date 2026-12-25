// A cleanup that runs once: on `dispose()`, or when its owner goes away.
#pragma once

#include <functional>
#include <utility>

namespace cursiv::test {

class Disposable {
 public:
  Disposable() = default;
  explicit Disposable(std::function<void()> action);
  Disposable(Disposable&& other) noexcept
      : _action(std::exchange(other._action, nullptr)) {}
  Disposable& operator=(Disposable&& other) noexcept;
  ~Disposable();

  // Runs the cleanup now. A second call has nothing left to run.
  void dispose();

 private:
  std::function<void()> _action;
};

}  // namespace cursiv::test
