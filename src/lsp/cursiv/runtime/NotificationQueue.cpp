#include "cursiv/runtime/NotificationQueue.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/runtime/MessageHandlers.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/LanguageServiceError.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv::detail {

using enum NotificationKind;

NotificationQueue::NotificationQueue(SharedCoreServices& shared)
    : _shared(shared),
      _lock(*shared.workspaceLock),
      _thread([this] { run(); }) {}

NotificationQueue::~NotificationQueue() { stop(); }

std::uint64_t NotificationQueue::posted() const {
  const std::scoped_lock lock(_mutex);
  return _posted;
}

void NotificationQueue::waitApplied(std::uint64_t upTo,
                                    const CancellationToken& token) {
  std::unique_lock lock(_mutex);
  // A request normally finds its predecessors applied. Only a pending wait
  // needs to register with the token.
  if (!_stopped && _applied < upTo)
    _advanced.wait(lock, token, [&] { return _stopped || _applied >= upTo; });
  if (_stopped) OperationCancelled::raise();
  throwIfCancelled(token);
}

void NotificationQueue::changesAnnounced() {
  bool unwanted = false;
  {
    const std::scoped_lock lock(_mutex);
    if (std::this_thread::get_id() != _worker) return;
    if (_running == Update) {
      // From here on, no request waits for it.
      ++_applied;
      _running = Answer;
    }
    unwanted = superseded();
  }
  _advanced.notify_all();
  if (unwanted) _lock.cancelWrite();
}

void NotificationQueue::post(std::string_view method,
                             std::function<void()> task,
                             NotificationKind kind) {
  bool cuts = kind == Update;
  if (cuts) {
    const std::scoped_lock lock(_mutex);
    cuts = _running != Write &&
           std::ranges::find(_tasks, Write, &Task::kind) == _tasks.end();
  }
  // Before the task is queued, which may then already run, and outside the
  // mutex, as cancelling runs callbacks.
  if (cuts) _lock.cancelWrite();
  {
    const std::scoped_lock lock(_mutex);
    if (_stopped) return;
    _tasks.push_back({std::move(task), method, kind});
    if (kind != Answer) ++_posted;
  }
  _queued.notify_one();
}

void NotificationQueue::finish() {
  {
    std::unique_lock lock(_mutex);
    _stopped = true;
    while (!_tasks.empty() && _tasks.back().kind != Write) _tasks.pop_back();
    _queued.notify_one();
    _advanced.notify_all();
    _advanced.wait(lock,
                   [this] { return _tasks.empty() && _running != Write; });
  }
  _lock.cancelWrite();
}

void NotificationQueue::stop() {
  if (!_thread.joinable()) return;
  {
    const std::scoped_lock lock(_mutex);
    _stopped = true;
    _tasks.clear();
  }
  _queued.notify_one();
  _advanced.notify_all();
  _lock.cancelWrite();
  _thread.join();
}

bool NotificationQueue::superseded() const {
  if (_running == Write) return false;
  const auto next = std::ranges::find_if(
      _tasks, [](NotificationKind kind) { return kind != Answer; },
      &Task::kind);
  return next == _tasks.end() ? _stopped : next->kind == Update;
}

bool NotificationQueue::builtNothing() const {
  const std::scoped_lock lock(_mutex);
  return _running == Update && !superseded();
}

void NotificationQueue::run() {
  {
    const std::scoped_lock lock(_mutex);
    _worker = std::this_thread::get_id();
  }
  for (;;) {
    Task task;
    {
      std::unique_lock lock(_mutex);
      _queued.wait(lock, [this] { return _stopped || !_tasks.empty(); });
      if (_tasks.empty()) return;
      task = std::move(_tasks.front());
      _tasks.pop_front();
      _running = task.kind;
    }
    const auto attempt = [&](const auto& step) {
      try {
        step();
      } catch (const OperationCancelled&) {  // NOLINT(bugprone-empty-catch)
      } catch (...) {
        reportFailure(task.method);
      }
    };
    attempt(task.run);
    // The state is read in the write, behind the one the update cut.
    if (builtNothing())
      attempt([this] {
        _lock.write([this](const CancellationToken& token) {
          if (_lock.publishedState() < DocumentState::Validated)
            _shared.documentBuilder->update({}, {}, token);
        });
      });
    {
      const std::scoped_lock lock(_mutex);
      if (_running != Answer) ++_applied;
      _running.reset();
    }
    _advanced.notify_all();
  }
}

void NotificationQueue::reportFailure(std::string_view method) const noexcept {
  try {
    _shared.observabilitySink->publish(
        {.severity = ObservationSeverity::Warning,
         .code = ObservationCode::NotificationThrew,
         .message = std::string(method) +
                    " threw: " + what_of(std::current_exception()),
         .uri = {},
         .languageId = {}});
  } catch (...) {  // NOLINT(bugprone-empty-catch): nothing left to tell it to
  }
}

}  // namespace cursiv::detail
