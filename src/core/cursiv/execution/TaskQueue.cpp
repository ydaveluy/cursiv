#include "cursiv/execution/TaskQueue.hpp"

#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace cursiv::detail {

TaskQueue::~TaskQueue() noexcept {
  {
    const std::scoped_lock lock(_mutex);
    _stopping = true;
  }
  _changed.notify_all();
  for (std::thread& thread : _threads) thread.join();
}

void TaskQueue::add(Task task) {
  {
    const std::scoped_lock lock(_mutex);
    if (_threads.empty() ||
        (_tasks.size() >= _idle && _threads.size() < _maxThreads)) {
      try {
        _threads.emplace_back([this] { run(); });
      } catch (const std::system_error&) {
        // The task waits for a running thread, as when all are busy.
        if (_threads.empty()) throw;
      }
    }
    _tasks.push(std::move(task));
  }
  _changed.notify_one();
}

void TaskQueue::run() noexcept {
  std::unique_lock lock(_mutex);
  for (;;) {
    ++_idle;
    _changed.wait(lock, [this] { return _stopping || !_tasks.empty(); });
    --_idle;
    if (_tasks.empty()) return;
    {
      const Task task = std::move(_tasks.front());
      _tasks.pop();
      lock.unlock();
      task();
    }
    lock.lock();
  }
}

}  // namespace cursiv::detail
