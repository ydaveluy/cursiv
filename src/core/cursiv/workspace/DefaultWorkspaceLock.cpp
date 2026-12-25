#include "cursiv/workspace/DefaultWorkspaceLock.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <thread>
#include <utility>

#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/BuildProgress.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"

namespace cursiv {

DefaultWorkspaceLock::~DefaultWorkspaceLock() noexcept {
  std::stop_source latest{std::nostopstate};
  {
    std::scoped_lock lock(_m);
    // A write still waiting for its ticket here would be served into a
    // workspace being destroyed: one entered write is allowed, a second is a
    // caller bug.
    assert(_ticketNext - _ticketServing <= 1 &&
           "a write was still waiting for its ticket at destruction");
    _stopping = true;
    latest = _latest;
  }
  // Unblock first, cancel second, and never under the mutex: `request_stop`
  // invokes user callbacks synchronously and one may want in here.
  _readCv.notify_all();
  if (latest.stop_possible()) latest.request_stop();
  {
    std::unique_lock lock(_m);
    // Everyone out: waiting reads, reads running beside a write, and every
    // entered write.
    _writeCv.wait(lock, [this]() {
      return _waiting == 0 && _readers == 0 && _ticketNext == _ticketServing;
    });
  }
}

void DefaultWorkspaceLock::write(WriteAction action) {
  // With no memory for a stop source, the write runs uncancellable: its action
  // always runs.
  std::stop_source mine{std::nostopstate};
  try {
    mine = std::stop_source();
  } catch (const std::bad_alloc&) {  // NOLINT(bugprone-empty-catch)
  }
  std::stop_source superseded{std::nostopstate};
  std::uint64_t ticket = 0;
  {
    std::scoped_lock lock(_m);
    ticket = _ticketNext++;
    superseded = std::exchange(_latest, mine);
  }
  // Outside the lock: see the destructor.
  if (superseded.stop_possible()) superseded.request_stop();

  {
    std::unique_lock lock(_m);
    _writeCv.wait(lock, [this, ticket]() {
      return _ticketServing == ticket && _readers == 0;
    });
    // From here to the end of the action this thread's reads are the writer's
    // own and run inline in `read()`.
    _writerThread = std::this_thread::get_id();
  }

  std::exception_ptr failure;
  try {
    // The action always runs, even while shutting down: skipping it would
    // install no text while reporting success.
    action(mine.get_token());
  } catch (const OperationCancelled&) {
    // Absorbed: a cancellation is not a failure.
  } catch (...) {
    failure = std::current_exception();
  }

  // Wakeups happen under the mutex: the destructor destroys it once everyone is
  // out. Only `request_stop` runs outside it, as it calls user callbacks.
  {
    std::scoped_lock lock(_m);
    _readsAllowed = false;
    if (_build == Build::Ended && !mine.stop_requested())
      _build = Build::Settled;
    ++_ticketServing;
    _writerThread = {};
    _writeCv.notify_all();
    _readCv.notify_all();
  }
  if (failure != nullptr) std::rethrow_exception(failure);
}

void DefaultWorkspaceLock::read(ReadAction action,
                                const CancellationToken& token) {
  readWhen(
      [this] {
        return onWriter() || _ticketNext == _ticketServing ? Admission::Run
                                                           : Admission::Wait;
      },
      action, token);
}

void DefaultWorkspaceLock::readWorkspace(DocumentState state, ReadAction action,
                                         const CancellationToken& token) {
  const Awaited awaited{.state = state};
  readWhen(
      [&] {
        if (readableState() >= state) return Admission::Run;
        return unreached();
      },
      action, token, &awaited);
}

void DefaultWorkspaceLock::readDocument(std::string_view uri,
                                        ServiceRequirement requirement,
                                        DocumentReadAction action,
                                        const CancellationToken& token) {
  assert(requirement.state >= DocumentState::Parsed &&
         "a document is read from `Parsed` on: a build writes its text before");
  Awaited awaited{.state = requirement.state,
                  .ofDocument = !requirement.workspace};
  DocumentId& id = awaited.id;
  std::shared_ptr<const Document> document;
  readWhen(
      [&] {
        const bool reached = readableState() >= requirement.state;
        if (requirement.workspace && !reached) return unreached();
        // Asked each time: a write can replace the document of an id. A read
        // that sleeps keeps none alive.
        if (id == kNoDocument) id = _shared.documents->getDocumentId(uri);
        auto held = _shared.documents->getDocument(id);
        if (held == nullptr) return Admission::Never;
        if (held->state.load() >= requirement.state) {
          document = std::move(held);
          return Admission::Run;
        }
        // A document below a state the workspace reached was skipped.
        return reached || held->buildFailed ? Admission::Never : unreached();
      },
      [&] {
        // Let go of before the read ends: the workspace may go next.
        const auto held = std::move(document);
        action(*held);
      },
      token, &awaited);
}

void DefaultWorkspaceLock::readWhen(cursiv::FunctionRef<Admission()> admit,
                                    ReadAction action,
                                    const CancellationToken& token,
                                    const Awaited* awaited) {
  std::exception_ptr failure;
  auto admission = Admission::Wait;
  {
    std::unique_lock lock(_m);
    // The writer's own read runs inline: it already holds exclusivity, and
    // what it waited for would never come.
    if (onWriter()) {
      admission = admit();
      lock.unlock();
      throwIfCancelled(token);
      if (admission == Admission::Run) action();
      return;
    }
    const auto answered = [&]() noexcept {
      if (_stopping) return true;
      // A write that waits for its turn goes first.
      if (_ticketNext - _ticketServing == (_readsAllowed ? 1U : 0U)) try {
          admission = admit();
        } catch (...) {
          failure = std::current_exception();
          return true;
        }
      return admission != Admission::Wait;
    };
    if (!answered()) {
      if (awaited != nullptr) _awaited.push_back(awaited);
      // Counted before the next test: a worker that reads no waiter has stored
      // its document's state before this count, and the test sees it.
      const bool ofDocument = awaited != nullptr && awaited->ofDocument;
      if (ofDocument) _documentReads.fetch_add(1);
      ++_waiting;
      (void)_readCv.wait(lock, token, answered);
      --_waiting;
      if (ofDocument) _documentReads.fetch_sub(1);
      if (awaited != nullptr) {
        *std::ranges::find(_awaited, awaited) = _awaited.back();
        _awaited.pop_back();
      }
      if (_stopping) _writeCv.notify_all();
    }
    // Tested last: the token can stop as the read is admitted.
    throwIfCancelled(token);
    if (_stopping) OperationCancelled::raise();
    if (failure != nullptr) std::rethrow_exception(failure);
    if (admission == Admission::Never) return;
    ++_readers;
  }

  try {
    action();
  } catch (...) {
    failure = std::current_exception();
  }

  {
    std::scoped_lock lock(_m);
    // Only the last reader out changes what a write or the destructor tests.
    if (--_readers == 0) [[likely]]
      _writeCv.notify_all();
  }
  if (failure != nullptr) std::rethrow_exception(failure);
}

class DefaultWorkspaceLock::Progress final : public BuildProgress {
 public:
  Progress(DefaultWorkspaceLock& lock, bool isolated) noexcept
      : _lock(lock), _isolated(isolated) {}

  void allowReads() override {
    {
      const std::scoped_lock lock(_lock._m);
      // Only the write itself lets reads in: a build outside of one has none
      // to run beside.
      if (_isolated || !_lock.onWriter()) return;
      _lock._readsAllowed = true;
    }
    _lock._readCv.notify_all();
  }

  void reachState(DocumentState state) override {
    if (!_isolated) _lock._reached = state;
  }

  void publishState(DocumentState state) override {
    if (_isolated) return;
    reachState(state);
    {
      const std::scoped_lock lock(_lock._m);
      _lock._published = state;
      if (std::ranges::none_of(_lock._awaited, [&](const Awaited* read) {
            return read->state <= state;
          }))
        return;
    }
    _lock._readCv.notify_all();
  }

  void notifyDocument(const Document& document) override {
    if (_isolated || _lock._documentReads.load() == 0) return;
    {
      // Taken: a read between its test and its sleep holds it.
      const std::scoped_lock lock(_lock._m);
      if (std::ranges::none_of(_lock._awaited, [&](const Awaited* read) {
            return read->id == document.id &&
                   (read->state <= document.state.load() ||
                    document.buildFailed);
          }))
        return;
    }
    _lock._readCv.notify_all();
  }

 private:
  DefaultWorkspaceLock& _lock;
  const bool _isolated;
};

void DefaultWorkspaceLock::runBuild(bool isolated, BuildAction build) {
  {
    const std::scoped_lock lock(_m);
    if (_build == Build::Running || _readsAllowed)
      throw std::logic_error(
          "cursiv: a write runs one build, after any isolated ones, and never "
          "one inside another");
    _build = Build::Running;
    _reached = _published = DocumentState::Changed;
  }
  const auto end = [&](Build how) {
    const std::scoped_lock lock(_m);
    _build = onWriter() ? how : Build::Settled;
    if (_build == Build::Settled) _readCv.notify_all();
  };
  Progress progress(*this, isolated);
  try {
    build(progress);
  } catch (const OperationCancelled&) {
    end(Build::Ended);
    throw;
  } catch (...) {
    end(Build::Settled);
    throw;
  }
  end(Build::Ended);
}

bool DefaultWorkspaceLock::readsAllowed() const {
  const std::scoped_lock lock(_m);
  return _readsAllowed;
}

void DefaultWorkspaceLock::cancelWrite() {
  std::stop_source latest{std::nostopstate};
  {
    std::scoped_lock lock(_m);
    latest = _latest;
  }
  if (latest.stop_possible()) latest.request_stop();
}

}  // namespace cursiv
