#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

#include "cursiv/runtime/MessageHandlers.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace cursiv {
struct SharedCoreServices;
class WorkspaceLock;
}  // namespace cursiv

namespace cursiv::detail {

// The workspace writer: notifications and the client's replies run here in
// order, off the reading thread. An update cuts the build before it, but not
// its change, unless a `Write` comes between: it runs on what is built. A build
// the update does not resume, as it writes nothing, is finished here.
class NotificationQueue {
 public:
  explicit NotificationQueue(SharedCoreServices& shared);
  NotificationQueue(const NotificationQueue&) = delete;
  NotificationQueue& operator=(const NotificationQueue&) = delete;
  ~NotificationQueue();

  // What has been posted and applied: a request records the first on the
  // reading thread, in the client's order, and waits for the second before it
  // reads. The wait throws when it is cancelled.
  [[nodiscard]] std::uint64_t posted() const;
  void waitApplied(std::uint64_t upTo, const CancellationToken& token);

  // A write announced its changes. On this queue's thread they are the running
  // task's: an update counts as applied, and a build nobody wants is cut.
  void changesAnnounced();

  // `method` names the task to the observability sink when it fails, and
  // outlives the queue.
  void post(std::string_view method, std::function<void()> task,
            NotificationKind kind);

  // Takes nothing more. Returns once the last `Write` has run, behind all that
  // was posted before it; what came after is dropped or cut.
  void finish();

  // Cuts the task in flight at its next check, drops the rest and joins the
  // thread.
  void stop();

 private:
  struct Task {
    std::function<void()> run;
    std::string_view method;
    NotificationKind kind = NotificationKind::Write;
  };

  // Whether the running task's build is wanted by nobody: an update comes
  // next, or the end of the queue. Called under the mutex.
  [[nodiscard]] bool superseded() const;
  // Whether the running task was an update that built nothing, leaves an
  // unfinished build, and has no other update behind it.
  [[nodiscard]] bool leavesUnfinishedBuild() const;
  void run();
  // A task has no reply to carry its failure: the sink is told.
  void reportFailure(std::string_view method) const noexcept;

  SharedCoreServices& _shared;
  WorkspaceLock& _lock;
  mutable std::mutex _mutex;
  // For the thread, when there is a task to run; and for the requests that
  // wait, when one advanced.
  std::condition_variable _queued;
  std::condition_variable_any _advanced;
  std::deque<Task> _tasks;
  std::optional<NotificationKind> _running;
  // Counted without the `Answer` tasks.
  std::uint64_t _posted = 0;
  std::uint64_t _applied = 0;
  bool _stopped = false;
  std::thread::id _worker;
  std::thread _thread;
};

}  // namespace cursiv::detail
