#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <span>
#include <stop_token>
#include <unordered_map>
#include <vector>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::detail {
namespace {

static_assert(public_ref_state(kRefObserved) == RefState::Resolving);
static_assert(static_cast<unsigned>(RefState::ErrorThrown) < 0x80);

// Nested resolutions are bounded by stretches of native stack of this size:
// see `resolve_deep`.
constexpr unsigned kStretchBits = 15;

// Unwinds a nest to its driving resolution: see `resolve_deep`.
struct PutOff final : OperationCancelled {};

// What a nest unwound, for its driving resolution to ask again.
struct PutOffs {
  struct Note {
    const RefAccess* ref = nullptr;
    std::size_t place = 0;  // on `path`, while it is there
    // Where on `path` the longest cycle through it starts.
    std::size_t low = std::numeric_limits<std::size_t>::max();
    bool cycle = false;
    bool answered = false;
  };
  std::unordered_map<const RefAccess*, Note> notes;
  // The resolutions unwound that are still in flight, asked again newest first.
  std::vector<Note*> path;

  [[nodiscard]] bool inFlight(const Note& note) const noexcept {
    return note.place < path.size() && path[note.place] == &note;
  }
  void ask() {
    while (!path.empty()) {
      Note& note = *path.back();
      (void)note.ref->resolve();
      note.answered = true;
      path.pop_back();
      if (note.low < path.size()) close(note.low);
    }
  }
  // The path closes a cycle from `place` on. Its last resolution is marked, and
  // passes the mark down when it leaves the path.
  void close(std::size_t place) noexcept {
    if (path.empty()) return;
    Note& last = *path.back();
    last.cycle = true;
    last.low = std::min(last.low, place);
  }
};

// One resolution in flight, or the root of a phase. Linked by `prev`, a
// thread's frames are what it is computing, newest first; another thread reads
// them only while their owner waits.
struct Frame {
  // Null for a root.
  const RefAccess* ref = nullptr;
  // The phase's token: a root's own, inherited by every resolution under it.
  const CancellationToken& cancelToken;
  Frame* prev = nullptr;
  // What the nest it stands in put off, once a resolution drives that nest.
  PutOffs* putOffs = nullptr;
  // Set by whichever thread finds the cycle this resolution stands in.
  std::atomic<bool> cycle{false};
  // A nested lookup could not read its scopes yet.
  bool early = false;
  // In a link, a miss is an answer, `early` or not.
  bool settles = false;
};

struct Wait {
  RefState& target;
  Frame* chain;
  const CancellationToken& token;
  std::condition_variable wake;
  Wait* next = nullptr;
  // Scratch for a cycle search, protected by the coordinator mutex.
  Wait* parent = nullptr;
  Wait* todo = nullptr;
  bool seen = false;
};

struct Waits {
  std::mutex mutex;
  Wait* head = nullptr;
};

Waits& waits() {
  static Waits shared;
  return shared;
}

// The root every thread's frames start from: outside a phase, nothing cancels
// a resolution.
Frame no_phase{.cancelToken = kNoCancel};

thread_local Frame* newest = &no_phase;

class Filed {
 public:
  explicit Filed(Frame& frame) noexcept : _frame(frame) {
    frame.prev = newest;
    newest = &frame;
  }
  ~Filed() {
    assert(newest == &_frame &&
           "a resolution ends on the thread that began it, innermost first");
    newest = _frame.prev;
  }
  Filed(const Filed&) = delete;
  Filed& operator=(const Filed&) = delete;

 private:
  Frame& _frame;
};

const Frame* resolving_frame(const Frame* chain, const RefState* ref) noexcept {
  for (const Frame* f = chain; f != nullptr; f = f->prev)
    if (f->ref != nullptr && &f->ref->state == ref) return f;
  return nullptr;
}

bool drives(const Frame& frame) noexcept {
  return frame.putOffs != nullptr && frame.prev->putOffs != frame.putOffs;
}

void mark_cycle(Frame* chain, const Frame* end) noexcept {
  for (auto* frame = chain; frame != nullptr; frame = frame->prev) {
    frame->cycle.store(true, std::memory_order_relaxed);
    if (drives(*frame)) frame->putOffs->close(0);
    if (frame == end) break;
  }
}

bool closes_cycle(Waits& shared, Wait& request) noexcept {
  for (auto* w = shared.head; w != nullptr; w = w->next) w->seen = false;
  Wait* todo = &request;
  while (todo != nullptr) {
    Wait* const current = todo;
    todo = current->todo;
    if (current->token.stop_requested() ||
        !ref_running(std::atomic_ref<RefState>(current->target)
                         .load(std::memory_order_acquire)))
      continue;
    if (const auto* end = resolving_frame(request.chain, &current->target)) {
      mark_cycle(request.chain, end);
      for (auto* w = current; w != &request; w = w->parent)
        mark_cycle(w->chain, resolving_frame(w->chain, &w->parent->target));
      return true;
    }
    for (auto* w = shared.head; w != nullptr; w = w->next) {
      if (w->seen || resolving_frame(w->chain, &current->target) == nullptr)
        continue;
      w->seen = true;
      w->parent = current;
      w->todo = todo;
      todo = w;
    }
  }
  return false;
}

CURSIV_COLD CURSIV_NOINLINE RefState wait_for_reference(RefState& state) {
  Frame* const chain = newest;
  if (const auto* mine = resolving_frame(chain, &state)) {
    mark_cycle(chain, mine);
    return RefState::ErrorCycle;
  }

  auto& shared = waits();
  Wait request{state, chain, chain->cancelToken, {}};
  // Construct before locking: an already cancelled token invokes this inline.
  // Destruction joins any callback after the unique_lock below has unlocked,
  // and before the condition variable is destroyed.
  std::stop_callback cancelled(request.token, [&] {
    const std::scoped_lock lock(shared.mutex);
    request.wake.notify_one();
  });
  std::unique_lock lock(shared.mutex);
  throwIfCancelled(request.token);
  const std::atomic_ref st(state);
  if (RefState expected = RefState::Resolving;
      !st.compare_exchange_strong(expected, kRefObserved,
                                  std::memory_order_acq_rel,
                                  std::memory_order_acquire) &&
      expected != kRefObserved)
    return expected;

  if (closes_cycle(shared, request)) return RefState::ErrorCycle;
  request.next = shared.head;
  shared.head = &request;
  struct Unlink {
    Waits& shared;
    Wait& request;
    ~Unlink() {
      auto** at = &shared.head;
      while (*at != &request) at = &(*at)->next;
      *at = request.next;
    }
  } unlink{shared, request};
  // A publisher that missed the observed bit does not wake this wait, so it
  // looks again each millisecond. A state that runs without the bit has a new
  // producer: the next pass registers with it.
  for (;;) {
    const RefState current = st.load(std::memory_order_acquire);
    if (current != kRefObserved) return current;
    request.wake.wait_for(lock, std::chrono::milliseconds(1));
    throwIfCancelled(request.token);
  }
}

void publish(RefState& state, RefState result) noexcept {
  const std::atomic_ref st(state);
  // Not one locked step: a reader that registers between the two looks again.
  if (st.load(std::memory_order_relaxed) == RefState::Resolving) [[likely]] {
    st.store(result, std::memory_order_release);
    return;
  }
  // A reader registered itself first. Publishing under the same lock makes
  // both the state check before sleep and the cycle search observe one order.
  auto& shared = waits();
  const std::scoped_lock lock(shared.mutex);
  st.store(result, std::memory_order_release);
  for (auto* w = shared.head; w != nullptr; w = w->next)
    if (&w->target == &state) w->wake.notify_one();
}

// Computes under `frame` unless its phase is cancelled: the answer published,
// or what leaves cleared and published.
template <class Compute>
CURSIV_ALWAYS_INLINE inline RefState settle(const RefAccess& ref,
                                            const Frame& frame,
                                            Compute compute) {
  auto& state = ref.state;
  try {
    throwIfCancelled(frame.cancelToken);
    RefState result = compute();
    if (frame.cycle.load(std::memory_order_relaxed) && hasError(result))
      result = RefState::ErrorCycle;
    publish(state, result);
    return result;
  } catch (...) {
    ref.clear();
    publish(state, RefState::Unresolved);
    throw;
  }
}

// Unwinds a nest to its driving resolution, which asks each again.
[[noreturn]] void put_off(const Frame& frame) {
  // Every allocation comes before the path changes.
  const PutOff unwind;
  PutOffs& nest = *frame.putOffs;
  std::vector<PutOffs::Note*> unwound;
  for (const Frame* f = &frame; !drives(*f); f = f->prev) {
    PutOffs::Note& note = nest.notes[f->ref];
    note.ref = f->ref;
    note.cycle |= f->cycle.load(std::memory_order_relaxed);
    if (!nest.inFlight(note)) unwound.push_back(&note);
  }
  auto place = nest.path.size();
  nest.path.insert(nest.path.end(), unwound.rbegin(), unwound.rend());
  for (; place < nest.path.size(); ++place) nest.path[place]->place = place;
  throw unwind;
}

// A resolution under a driving one.
RefState resolve_in_nest(Frame& frame, const RefAccess& ref, bool far) {
  PutOffs& nest = *frame.putOffs;
  const auto found = nest.notes.find(&ref);
  const PutOffs::Note* const note =
      found == nest.notes.end() ? nullptr : &found->second;
  const bool asked =
      note != nullptr && !nest.path.empty() && nest.path.back() == note;
  if (asked && note->cycle) frame.cycle.store(true, std::memory_order_relaxed);
  if (asked || (note == nullptr && !far))
    return settle(ref, frame, [&] { return ref.resolver->resolve(ref); });

  publish(ref.state, RefState::Unresolved);
  if (note == nullptr || !(note->answered || nest.inFlight(*note)))
    put_off(frame);
  if (note->answered) {
    // Its scopes were missing, and still are.
    frame.prev->early = true;
    return RefState::Unresolved;
  }
  nest.close(note->place);
  for (Frame* f = frame.prev; !drives(*f); f = f->prev)
    f->cycle.store(true, std::memory_order_relaxed);
  return RefState::ErrorCycle;
}

// A resolution in a nest too deep for one stretch of native stack. The first to
// start another stretch drives the nest: a later one unwinds the nest down to
// it, which asks again what was unwound, from the last on. So a nest stays
// within about two stretches, and gets the answers of a plain recursion.
CURSIV_COLD CURSIV_NOINLINE RefState resolve_deep(Frame& frame,
                                                  const RefAccess& ref,
                                                  bool far) {
  if (frame.putOffs != nullptr) return resolve_in_nest(frame, ref, far);
  PutOffs putOffs;
  frame.putOffs = &putOffs;
  return settle(ref, frame, [&] {
    for (;;) {
      try {
        putOffs.ask();
        frame.early = false;  // set on behalf of those it asked
        return ref.resolver->resolve(ref);
      } catch (const PutOff&) {
        ref.clear();
      }
    }
  });
}

}  // namespace

RefState RefAccess::resolve_slow() const {
  const std::atomic_ref st(state);
  RefState current = RefState::Unresolved;
  while (!st.compare_exchange_strong(current, RefState::Resolving,
                                     std::memory_order_acq_rel,
                                     std::memory_order_acquire)) {
    while (ref_running(current)) current = wait_for_reference(state);
    if (current != RefState::Unresolved) return current;
  }
  Frame frame{.ref = this,
              .cancelToken = newest->cancelToken,
              .putOffs = newest->putOffs,
              .settles = newest->settles};
  const Filed filed(frame);
  const bool far = ((reinterpret_cast<std::uintptr_t>(&frame) ^
                     reinterpret_cast<std::uintptr_t>(frame.prev)) >>
                    kStretchBits) != 0 &&
                   frame.prev->ref != nullptr;
  if (far || frame.putOffs != nullptr) [[unlikely]]
    return resolve_deep(frame, *this, far);
  return settle(*this, frame, [&] { return resolver->resolve(*this); });
}

}  // namespace cursiv::detail

namespace cursiv {

// A miss that depended on an unavailable scope is asked again, except in a
// link: it leaves no reference of a bound document without an answer.
RefState DocumentReferences::lookupFailure(std::uint32_t rank,
                                           RefState why) const noexcept {
  const auto* const frame = detail::newest;
  auto* const outer = frame->prev;
  if (why == RefState::Unresolved ||
      (why == RefState::ErrorNotFound && frame->early && !frame->settles)) {
    if (outer != nullptr && outer->ref != nullptr) outer->early = true;
    return RefState::Unresolved;
  }
  const auto bit = std::uint64_t{1} << (rank / blockSize());
  if (!(_failedBlocks.load(std::memory_order_relaxed) & bit))
    _failedBlocks.fetch_or(bit, std::memory_order_release);
  return why;
}

// Here, beside the frames: resolving a batch is a phase, and its root frame
// holds the `cancelToken` every resolution under it polls before it computes.
void DocumentReferences::resolveAll(std::span<const detail::RefHandle> which,
                                    const CancellationToken& cancelToken,
                                    bool settles) {
  if (which.empty()) return;
  detail::Frame root{.cancelToken = cancelToken, .settles = settles};
  const detail::Filed filed(root);
  for (const detail::RefHandle& h : which) {
    if (h.owner == nullptr) continue;
    (void)_f.reference(h).resolve();
  }
}

}  // namespace cursiv
