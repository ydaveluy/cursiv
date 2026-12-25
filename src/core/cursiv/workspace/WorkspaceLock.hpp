#pragma once

#include <concepts>
#include <optional>
#include <string_view>
#include <type_traits>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"

namespace cursiv {

class BuildProgress;
struct Document;

// What a read gives back. It owns its data: a pointer or a view into the
// workspace, such as a `std::string_view` of a text, dies with the next write.
template <class T>
concept ReadAnswer = std::movable<T> && !std::is_pointer_v<T>;

// One writer, shared readers; a write that waits goes before a new read. An
// action takes the lock no second time, except to read inside a write: that
// runs inline. A build worker never takes it. An action's exception reaches the
// caller, except an `OperationCancelled` from a write's: `write` absorbs it.
class WorkspaceLock {
 public:
  virtual ~WorkspaceLock() noexcept = default;

  // An action runs on the calling thread, so it lives on that stack for the
  // whole call; it cannot be null.
  using WriteAction = cursiv::FunctionRef<void(const CancellationToken&)>;
  using ReadAction = cursiv::FunctionRef<void()>;
  using DocumentReadAction = cursiv::FunctionRef<void(const Document&)>;

  // Writes are served in entry order, and a new write cancels the previous one
  // without skipping it: `action` always runs, token already cancelled or not,
  // because that is where the text is installed. It ends with one call to
  // `DocumentBuilder::update`, which also finishes the build it cancelled.
  virtual void write(WriteAction action) = 0;
  // Cancels the last submitted write, which still runs, for a write about to
  // come: the reads wait for that one.
  virtual void cancelWrite() = 0;

  // What `action` answers on the document at `uri`, as soon as it meets the
  // requirement, from `Parsed` on. It runs beside the rest of the build: read
  // nothing a later state writes. Empty when there is no such document, when
  // the build failed or left it out, or when a write cut it and none is there
  // to resume it. Throws `OperationCancelled` once the token stops. Never from
  // a notification handler: the build may be behind it.
  template <class Action>
    requires std::invocable<Action&, const Document&> &&
             ReadAnswer<std::invoke_result_t<Action&, const Document&>>
  auto readAt(std::string_view uri, ServiceRequirement requirement,
              Action&& action, const CancellationToken& token) {
    std::optional<std::invoke_result_t<Action&, const Document&>> answer;
    readDocument(
        uri, requirement,
        [&](const Document& document) { answer.emplace(action(document)); },
        token);
    return answer;
  }
  // The same on every document, once the whole workspace has reached the state
  // and the build-phase listeners have heard it. At `Changed` it is never
  // empty: read only what no build writes, such as which documents there are.
  template <class Action>
    requires std::invocable<Action&> &&
             ReadAnswer<std::invoke_result_t<Action&>>
  auto readAt(DocumentState state, Action&& action,
              const CancellationToken& token) {
    std::optional<std::invoke_result_t<Action&>> answer;
    readWorkspace(state, [&] { answer.emplace(action()); }, token);
    return answer;
  }

  // Runs `action` behind every write, whatever states they left: before a write
  // that must not cancel another. Throws as `readAt`.
  virtual void read(ReadAction action, const CancellationToken&) = 0;

  // The last state a build published for the whole workspace. A document it
  // failed or left out, as one it does not validate, stays below.
  [[nodiscard]] virtual DocumentState publishedState() const noexcept = 0;

  // For a document builder: runs `build`, inside a write, or alone where nobody
  // reads yet. Nothing is reached any more until it publishes a state, which an
  // isolated one never does. Throws `std::logic_error` inside another build,
  // and once the write has let reads in: it runs one build, after any isolated
  // ones.
  using BuildAction = cursiv::FunctionRef<void(BuildProgress&)>;
  virtual void runBuild(bool isolated, BuildAction build) = 0;
  // Whether the serving write has let reads in.
  [[nodiscard]] virtual bool readsAllowed() const = 0;

 protected:
  // Run `action`, or return without it where `readAt` is empty.
  virtual void readDocument(std::string_view uri, ServiceRequirement,
                            DocumentReadAction action,
                            const CancellationToken&) = 0;
  virtual void readWorkspace(DocumentState, ReadAction action,
                             const CancellationToken&) = 0;
};

}  // namespace cursiv
