#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <stop_token>
#include <string_view>
#include <thread>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv {

struct SharedCoreServices;

// Destruction precondition: no thread is about to call it, and no write waits
// for its ticket, as a queued write would still run. A serving write and
// waiting reads are cancelled and drained.
class DefaultWorkspaceLock : public WorkspaceLock {
 public:
  explicit DefaultWorkspaceLock(const SharedCoreServices& shared) noexcept
      : _shared(shared) {}
  DefaultWorkspaceLock(const DefaultWorkspaceLock&) = delete;
  DefaultWorkspaceLock& operator=(const DefaultWorkspaceLock&) = delete;
  ~DefaultWorkspaceLock() noexcept override;

  void write(WriteAction action) override;
  void cancelWrite() override;
  void read(ReadAction action, const CancellationToken&) override;

  [[nodiscard]] DocumentState publishedState() const noexcept override {
    return _reached.load();
  }
  void runBuild(bool isolated, BuildAction build) override;
  [[nodiscard]] bool readsAllowed() const override;

 protected:
  void readDocument(std::string_view uri, ServiceRequirement,
                    DocumentReadAction action,
                    const CancellationToken&) override;
  void readWorkspace(DocumentState, ReadAction action,
                     const CancellationToken&) override;

 private:
  class Progress;
  // Whether a read may run now, never will, or has to wait.
  enum class Admission : std::uint8_t { Run, Never, Wait };
  // What a read at a state sleeps for: only a state it asked for wakes it.
  struct Awaited {
    DocumentState state;
    bool ofDocument = false;
    DocumentId id = kNoDocument;
  };
  [[nodiscard]] DocumentState readableState() const noexcept {
    return onWriter() ? _reached.load() : _published;
  }
  // What a read answers when its state is not reached.
  [[nodiscard]] Admission unreached() const noexcept {
    return _build == Build::Settled ? Admission::Never : Admission::Wait;
  }
  // Runs `action` once `admit` answers `Run`, asked under the mutex when a read
  // may run. Throws when cancelled or when the lock is destroyed.
  void readWhen(cursiv::FunctionRef<Admission()> admit, ReadAction action,
                const CancellationToken&, const Awaited* awaited = nullptr);
  [[nodiscard]] bool onWriter() const noexcept {
    return _writerThread == std::this_thread::get_id();
  }

  const SharedCoreServices& _shared;
  mutable std::mutex _m;
  // `condition_variable_any`: its `stop_token` overload registers the callback
  // and the wait as one operation, so a cancellation racing the last predicate
  // test cannot be lost. One for the writes and the destructor, one for the
  // reads.
  std::condition_variable_any _writeCv;
  std::condition_variable_any _readCv;

  std::uint64_t _ticketNext = 0;     // the next rank handed out
  std::uint64_t _ticketServing = 0;  // whose turn it is
  std::size_t _readers = 0;          // running reads
  std::size_t _waiting = 0;          // reads that sleep
  bool _stopping = false;
  // Set while the serving write holds exclusivity.
  std::thread::id _writerThread{};
  // Reads at a state may run beside the serving write. False while none holds.
  bool _readsAllowed = false;
  // The last submitted write's: every earlier one is already cancelled.
  std::stop_source _latest{std::nostopstate};

  // The last state of the build, which the serving write reads at, and the one
  // the other reads wait for: it follows once the listeners are done.
  std::atomic<DocumentState> _reached = DocumentState::Changed;
  DocumentState _published = DocumentState::Changed;
  // The last build. One that ended can be followed by another, of its write or,
  // when that one is cancelled, of the next. Settled, no state is coming: it
  // failed, or no write is there to resume it.
  enum class Build : std::uint8_t { None, Running, Ended, Settled };
  Build _build = Build::None;
  std::vector<const Awaited*> _awaited;
  // Those that await one document: with none, one that rises costs one load.
  std::atomic<std::uint32_t> _documentReads = 0;
};

}  // namespace cursiv
