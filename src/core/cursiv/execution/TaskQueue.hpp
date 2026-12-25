#pragma once

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace cursiv::detail {

// Runs tasks in the order they come, on up to `maxThreads` threads of its own,
// one at least. Unlike a `WorkerPool`'s, a task may wait for long.
class TaskQueue {
 public:
  // It must not throw.
  using Task = std::function<void()>;

  explicit TaskQueue(std::size_t maxThreads) noexcept
      : _maxThreads(maxThreads) {}
  TaskQueue(const TaskQueue&) = delete;
  TaskQueue& operator=(const TaskQueue&) = delete;
  // Runs the tasks left, then joins the threads.
  ~TaskQueue() noexcept;

  // Not for a task to call. Throws when there is no thread to run the task.
  void add(Task task);

 private:
  void run() noexcept;

  std::size_t _maxThreads;
  std::mutex _mutex;
  std::condition_variable _changed;
  std::queue<Task> _tasks;
  std::size_t _idle = 0;
  bool _stopping = false;
  std::vector<std::thread> _threads;
};

}  // namespace cursiv::detail
