// The reader/writer lock: entry order, superseded and cancelled writes, the
// read inside a write, and the reads at a state, served beside the write.

#include "cursiv/workspace/DefaultWorkspaceLock.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/BuildProgress.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "support/Throws.hpp"

namespace {

using cursiv::BuildProgress;
using cursiv::DocumentState;
using cursiv::OperationCancelled;
using support::throws;

void wait_for(const std::atomic<bool>& flag) {
  while (!flag.load()) std::this_thread::yield();
}

// Long enough for another thread to reach where it waits.
void let_the_others_run() {
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

// A lock alone: none of these reads asks for a document.
struct Lock final {
  cursiv::SharedCoreServices shared;
  std::unique_ptr<cursiv::WorkspaceLock> held =
      std::make_unique<cursiv::DefaultWorkspaceLock>(shared);

  cursiv::WorkspaceLock& operator*() const { return *held; }
  cursiv::WorkspaceLock* operator->() const { return held.get(); }
  void build(cursiv::WorkspaceLock::BuildAction action) const {
    held->runBuild(false, action);
  }
  // Whether a read at the state ran.
  [[nodiscard]] bool reaches(DocumentState state) const {
    return held->readAt(
                   state, [] { return true; }, cursiv::kNoCancel)
        .has_value();
  }
};

void a_write_runs_and_a_read_sees_it() {
  const Lock lock;
  int value = 0;
  lock->write([&](const cursiv::CancellationToken&) { value = 1; });
  bool seen = false;
  lock->read([&] { seen = value == 1; }, cursiv::kNoCancel);
  CHECK(seen);
}

// A newer write cancels the running one and still lets it run to its end:
// entry order holds, the token is how the old one is told to hurry.
void a_newer_write_supersedes_the_running_one() {
  const Lock lock;
  std::vector<std::string> order;
  std::atomic<bool> entered{false};
  bool sawCancel = false;

  std::jthread first([&] {
    lock->write([&](const cursiv::CancellationToken& token) {
      entered = true;
      while (!token.stop_requested()) std::this_thread::yield();
      sawCancel = true;
      order.emplace_back("first");
    });
  });
  wait_for(entered);
  // Entering `write` here cancels the previous one before waiting its turn.
  lock->write(
      [&](const cursiv::CancellationToken&) { order.emplace_back("second"); });
  first.join();
  CHECK(sawCancel);
  CHECK(order == std::vector<std::string>({"first", "second"}));
}

// `cancelWrite` cancels the running write, which still runs to its end.
void cancel_write_cancels_the_running_one() {
  const Lock lock;
  std::atomic<bool> entered{false};
  bool ended = false;
  std::jthread writer([&] {
    lock->write([&](const cursiv::CancellationToken& token) {
      entered = true;
      while (!token.stop_requested()) std::this_thread::yield();
      ended = true;
    });
  });
  wait_for(entered);
  lock->cancelWrite();
  writer.join();
  CHECK(ended);
}

// A read inside a write runs inline on the writer's own thread. At a state the
// write has not reached it answers nothing, as nobody else would bring it.
void a_read_inside_a_write_runs_inline() {
  const Lock lock;
  bool inner = false;
  lock->write([&](const cursiv::CancellationToken&) {
    lock->read([&] { inner = true; }, cursiv::kNoCancel);
    CHECK(!lock.reaches(DocumentState::Linked));
    lock.build([](BuildProgress& progress) {
      progress.publishState(DocumentState::Linked);
    });
    CHECK(lock.reaches(DocumentState::Linked));
  });
  CHECK(inner);
}

// A cancelled read leaves its wait with an exception, and never runs.
void a_cancelled_read_does_not_run() {
  const Lock lock;
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  std::jthread writer([&] {
    lock->write([&](const cursiv::CancellationToken&) {
      entered = true;
      wait_for(release);
    });
  });
  wait_for(entered);
  cursiv::CancellationTokenSource source;
  bool ran = false;
  std::jthread reader([&] {
    CHECK(throws<OperationCancelled>(
        [&] { lock->read([&] { ran = true; }, source.get_token()); }));
  });
  CHECK(throws<OperationCancelled>([&] {
    std::jthread stopping([&] {
      let_the_others_run();
      source.request_stop();
    });
    lock->readAt(
        DocumentState::Linked, [&] { return ran = true; }, source.get_token());
  }));
  reader.join();
  CHECK(!ran);
  release = true;
}

// A read at a state runs beside the write, once the build has reached that
// state for the whole workspace. A plain one waits for the end of the write.
void a_read_at_a_state_runs_beside_the_write() {
  const Lock lock;
  std::atomic<bool> writing{false};
  std::atomic<bool> parsed{false};
  std::atomic<bool> linked{false};
  std::atomic<bool> release{false};
  std::atomic<bool> read{false};
  std::atomic<bool> readLinked{false};
  std::atomic<bool> readChanged{false};

  std::jthread writer([&] {
    lock->write([&](const cursiv::CancellationToken&) {
      lock.build([&](BuildProgress& progress) {
        writing = true;
        wait_for(parsed);
        progress.allowReads();
        wait_for(readChanged);
        progress.publishState(DocumentState::Parsed);
        wait_for(linked);
        progress.publishState(DocumentState::Linked);
      });
      wait_for(release);
    });
  });
  wait_for(writing);
  std::jthread plain([&] {
    lock->read([] {}, cursiv::kNoCancel);
    read = true;
  });
  std::jthread later([&] { readLinked = lock.reaches(DocumentState::Linked); });
  std::atomic<bool> readParsed{false};
  std::jthread sooner(
      [&] { readParsed = lock.reaches(DocumentState::Parsed); });
  // Not even at `Changed` before the build lets reads in: until then the write
  // drops trees.
  std::jthread first(
      [&] { readChanged = lock.reaches(DocumentState::Changed); });
  let_the_others_run();
  CHECK(!readChanged && !readParsed && !readLinked && !read);

  parsed = true;
  first.join();
  sooner.join();
  CHECK(readChanged && readParsed);
  let_the_others_run();
  CHECK(!readLinked && !read);

  linked = true;
  later.join();
  CHECK(readLinked && !read);
  release = true;
  plain.join();
  CHECK(read);
}

// A failed build that let reads in leaves those it will not serve empty before
// its write ends, and the next one makes them wait again.
void a_failed_build_leaves_its_reads_empty() {
  const Lock lock;
  std::atomic<bool> served{true};
  std::jthread waiting([&] { served = lock.reaches(DocumentState::Linked); });
  let_the_others_run();
  lock->write([&](const cursiv::CancellationToken&) {
    CHECK(throws<std::logic_error>([&] {
      lock.build([](BuildProgress& progress) {
        progress.allowReads();
        progress.publishState(DocumentState::Parsed);
        throw std::logic_error("boom");
      });
    }));
    waiting.join();
    CHECK(!served);
  });
  CHECK(lock.reaches(DocumentState::Parsed));
  CHECK(!lock.reaches(DocumentState::Linked));

  std::atomic<bool> building{false};
  std::atomic<bool> release{false};
  std::jthread writer([&] {
    lock->write([&](const cursiv::CancellationToken&) {
      lock.build([&](BuildProgress& progress) {
        building = true;
        wait_for(release);
        progress.publishState(DocumentState::Linked);
      });
    });
  });
  wait_for(building);
  std::jthread again([&] { served = lock.reaches(DocumentState::Linked); });
  let_the_others_run();
  CHECK(!served);
  release = true;
  again.join();
  CHECK(served);
}

// Whether a read of `Linked` finds no answer and sleeps.
bool waits(const Lock& lock) {
  cursiv::CancellationTokenSource source;
  const std::jthread stopping([&] {
    let_the_others_run();
    source.request_stop();
  });
  return throws<OperationCancelled>([&] {
    lock->readAt(
        DocumentState::Linked, [] { return true; }, source.get_token());
  });
}

// A build its write leaves unfinished is for the next write, when that one is
// announced by the cancellation of this one. Otherwise no write is there to
// resume it, and the reads are left empty.
void a_read_waits_for_an_unfinished_build_only_if_a_write_follows() {
  using Token = cursiv::CancellationToken;
  const auto cut = [](BuildProgress&) { OperationCancelled::raise(); };
  {  // Before any build, a write that runs none leaves the reads to the first.
    const Lock lock;
    lock->write([](const Token&) {});
    CHECK(waits(lock));
  }
  {  // Cut by a token of its own.
    const Lock lock;
    lock->write([&](const Token&) { lock.build(cut); });
    CHECK(!lock.reaches(DocumentState::Linked));
  }
  {  // Cut outside of a write.
    const Lock lock;
    CHECK(throws<OperationCancelled>([&] { lock.build(cut); }));
    CHECK(!lock.reaches(DocumentState::Linked));
  }
  // Cut by a write about to come. What the read gets once that one has run.
  const auto after = [&](const std::function<void(const Lock&)>& next) {
    const Lock lock;
    lock->write([&](const Token&) {
      lock->cancelWrite();
      lock.build(cut);
    });
    CHECK(waits(lock));
    next(lock);
    return lock.reaches(DocumentState::Linked);
  };
  // It runs no build, or a build that only checks, or fails first.
  CHECK(!after([](const Lock& lock) { lock->write([](const Token&) {}); }));
  CHECK(!after([](const Lock& lock) {
    lock->write(
        [&](const Token&) { lock->runBuild(true, [](BuildProgress&) {}); });
  }));
  CHECK(!after([](const Lock& lock) {
    CHECK(throws<std::logic_error>([&] {
      lock->write([](const Token&) { throw std::logic_error("boom"); });
    }));
  }));
  // It resumes the build.
  CHECK(after([](const Lock& lock) {
    lock->write([&](const Token&) {
      lock.build([](BuildProgress& progress) {
        progress.publishState(DocumentState::Validated);
      });
    });
  }));
}

// A write runs one build once it lets reads in, and a build runs no other: it
// would take down what the reads hold.
void a_build_starts_only_where_nobody_reads() {
  const Lock lock;
  const auto refused = [&](bool isolated) {
    return throws<std::logic_error>(
        [&] { lock->runBuild(isolated, [](BuildProgress&) {}); });
  };
  lock->write([&](const cursiv::CancellationToken&) {
    for (const bool isolated : {true, true, false})
      lock->runBuild(isolated, [&](BuildProgress& progress) {
        CHECK(refused(false) && refused(true));
        progress.allowReads();
        progress.publishState(DocumentState::Linked);
        CHECK(lock->readsAllowed() == !isolated);
        CHECK((lock->publishedState() == DocumentState::Linked) == !isolated);
      });
    CHECK(refused(false) && refused(true));
    CHECK(lock->publishedState() == DocumentState::Linked);
  });
  CHECK(!refused(false));
}

// A write drains the reads at a state before taking exclusivity: they are
// readers like any other, which is what keeps a reset off a tree one holds.
void a_write_waits_for_the_reads_at_a_state() {
  const Lock lock;
  std::atomic<bool> reading{false};
  std::atomic<bool> release{false};
  std::atomic<bool> wrote{false};

  std::jthread reader([&] {
    lock->readAt(
        DocumentState::Changed,
        [&] {
          reading = true;
          wait_for(release);
          return true;
        },
        cursiv::kNoCancel);
  });
  wait_for(reading);

  std::jthread writer([&] {
    lock->write([&](const cursiv::CancellationToken&) { wrote = true; });
  });
  let_the_others_run();
  CHECK(!wrote.load());
  release = true;
  writer.join();
  CHECK(wrote.load());
}

// A write that waits for its turn goes before a read asked after it, so that a
// flow of reads never delays an edit.
void a_waiting_write_goes_before_a_new_read() {
  const Lock lock;
  std::atomic<bool> superseded{false};
  std::atomic<bool> release{false};
  std::atomic<bool> advanced{false};
  std::vector<std::string> order;

  std::jthread first([&] {
    lock->write([&](const cursiv::CancellationToken& token) {
      lock.build([](BuildProgress& progress) {
        progress.allowReads();
        progress.publishState(DocumentState::Linked);
      });
      advanced = true;
      while (!token.stop_requested()) std::this_thread::yield();
      superseded = true;
      wait_for(release);
    });
  });
  wait_for(advanced);
  std::jthread second([&] {
    lock->write(
        [&](const cursiv::CancellationToken&) { order.emplace_back("write"); });
  });
  wait_for(superseded);
  std::jthread reader([&] {
    lock->readAt(
        DocumentState::Linked,
        [&] {
          order.emplace_back("read");
          return true;
        },
        cursiv::kNoCancel);
  });
  let_the_others_run();
  release = true;
  reader.join();
  second.join();
  CHECK(order == std::vector<std::string>({"write", "read"}));
}

// `allowReads` off the writer's own thread lets nothing in: a caller with no
// write in hand cannot admit itself.
void only_the_writer_lets_reads_in() {
  const Lock lock;
  std::atomic<bool> writing{false};
  std::atomic<bool> read{false};
  std::atomic<bool> release{false};

  std::jthread writer([&] {
    lock->write([&](const cursiv::CancellationToken&) {
      writing = true;
      wait_for(release);
    });
  });
  wait_for(writing);
  lock.build([](BuildProgress& progress) {
    progress.allowReads();
    progress.publishState(DocumentState::Linked);
  });
  CHECK(!lock->readsAllowed());

  std::jthread reader([&] { read = lock.reaches(DocumentState::Linked); });
  let_the_others_run();
  CHECK(!read.load());
  release = true;
  reader.join();
  CHECK(read.load());
}

// `readsAllowed` holds from `allowReads` to the end of the write, whoever asks.
void a_write_says_when_nothing_may_go_down() {
  const Lock lock;
  std::atomic<bool> writing{false};
  std::atomic<bool> go{false};
  std::atomic<bool> release{false};

  CHECK(!lock->readsAllowed());
  std::jthread writer([&] {
    lock->write([&](const cursiv::CancellationToken&) {
      writing = true;
      wait_for(go);
      lock.build([](BuildProgress& progress) { progress.allowReads(); });
      CHECK(lock->readsAllowed());
      wait_for(release);
    });
  });
  wait_for(writing);
  CHECK(!lock->readsAllowed());
  go = true;
  while (!lock->readsAllowed()) std::this_thread::yield();
  release = true;
  writer.join();
  CHECK(!lock->readsAllowed());
}

// Destroying the lock releases a read that waits for a state no build brings.
void a_destroyed_lock_releases_its_reads() {
  Lock lock;
  auto& waited = *lock;
  const std::jthread destroying([&] {
    let_the_others_run();
    lock.held.reset();
  });
  CHECK(throws<OperationCancelled>([&] {
    waited.readAt(
        DocumentState::Linked, [] { return true; }, cursiv::kNoCancel);
  }));
}

// Destroying the lock waits for the read that runs.
void a_destroyed_lock_outlives_its_running_read() {
  Lock lock;
  auto& read = *lock;
  std::atomic<bool> reading{false};
  std::atomic<bool> done{false};
  const std::jthread reader([&] {
    read.read(
        [&] {
          reading = true;
          let_the_others_run();
          done = true;
        },
        cursiv::kNoCancel);
  });
  wait_for(reading);
  lock.held.reset();
  CHECK(done);
}

// The end of a read lets every write queued behind it run, in turn.
void every_write_queued_behind_a_read_runs() {
  constexpr int kWriters = 8;
  for (int round = 0; round < 40; ++round) {
    const Lock lock;
    std::atomic<bool> reading{false};
    std::atomic<bool> release{false};
    std::atomic<int> started{0};
    std::atomic<int> written{0};
    std::vector<std::jthread> threads;
    threads.emplace_back([&] {
      lock->read(
          [&] {
            reading = true;
            wait_for(release);
          },
          cursiv::kNoCancel);
    });
    wait_for(reading);
    for (int i = 0; i < kWriters; ++i)
      threads.emplace_back([&] {
        ++started;
        lock->write([&](const cursiv::CancellationToken&) { ++written; });
      });
    while (started != kWriters) std::this_thread::yield();
    release = true;
    threads.clear();
    CHECK(written == kWriters);
  }
}

// The declared contract: an escaping `OperationCancelled` is absorbed by a
// write, any other exception propagates once the lock is released.
void an_exception_releases_the_lock() {
  const Lock lock;
  bool ran = false;
  lock->write([&](const cursiv::CancellationToken&) {
    ran = true;
    throw OperationCancelled();
  });
  CHECK(ran);  // absorbed: nothing escaped

  CHECK(throws<std::logic_error>([&] {
    lock->write([](const cursiv::CancellationToken&) {
      throw std::logic_error("boom");
    });
  }));
  CHECK(throws<std::logic_error>([&] {
    lock->readAt(
        DocumentState::Changed, []() -> int { throw std::logic_error("boom"); },
        cursiv::kNoCancel);
  }));

  int value = 0;
  lock->write([&](const cursiv::CancellationToken&) { value = 1; });
  CHECK(value == 1);
}

}  // namespace

int main() {
  a_write_runs_and_a_read_sees_it();
  a_newer_write_supersedes_the_running_one();
  cancel_write_cancels_the_running_one();
  a_read_inside_a_write_runs_inline();
  a_cancelled_read_does_not_run();
  a_read_at_a_state_runs_beside_the_write();
  a_failed_build_leaves_its_reads_empty();
  a_read_waits_for_an_unfinished_build_only_if_a_write_follows();
  a_build_starts_only_where_nobody_reads();
  a_write_waits_for_the_reads_at_a_state();
  a_waiting_write_goes_before_a_new_read();
  only_the_writer_lets_reads_in();
  a_write_says_when_nothing_may_go_down();
  a_destroyed_lock_releases_its_reads();
  a_destroyed_lock_outlives_its_running_read();
  every_write_queued_behind_a_read_runs();
  an_exception_releases_the_lock();
  return cursiv::test::report("DefaultWorkspaceLock_test");
}
