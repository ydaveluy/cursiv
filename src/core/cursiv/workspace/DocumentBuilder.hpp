#pragma once

#include <functional>
#include <span>
#include <string_view>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

// What an update changes, documents not indexed yet included, once per update
// and before the rebuild: the only news of a deletion. A listener may
// send another document back down with `resetToState`: it is rebuilt too.
using DocumentUpdateListener =
    std::function<void(std::span<const std::string_view> changed,
                       std::span<const std::string_view> deleted)>;

// Each time the builder sends a document back to a state, such as one that
// reads a changed document; told even when it already stood there.
using DocumentResetListener =
    std::function<void(const Document&, DocumentState)>;

// Called on the build's thread once per build that reaches the state, with the
// documents the phase carried, possibly none. A cancelled phase is never told.
// It runs once the lock has the state, beside the reads at it. An isolated
// build tells the lock none: `WorkspaceLock::publishedState` stays at
// `Changed`.
using BuildPhaseListener = std::function<void(std::span<Document* const> built,
                                              const CancellationToken&)>;

// Called on a worker as a document reaches the state, inside the write. Read
// only that document, without the lock or a wait; use a `BuildPhaseListener` to
// read the others. One that throws fails the build; the others still receive.
using DocumentPhaseListener =
    std::function<void(Document&, const CancellationToken&)>;

// A document whose build failed, before the workspace reaches `Validated`, even
// with validation disabled.
using DocumentBuildFailedListener = std::function<void(const Document&)>;

// Builds, updates and resets run inside a `WorkspaceLock::write`, or where
// nobody reads the workspace, as on a command line.
class DocumentBuilder {
 public:
  virtual ~DocumentBuilder() noexcept = default;

  // Listeners are configuration: subscribed and dropped outside any build. The
  // lists are read inside builds without a lock, which this rule makes safe.
  [[nodiscard]] virtual Subscription onUpdate(DocumentUpdateListener) = 0;
  [[nodiscard]] virtual Subscription onReset(DocumentResetListener) = 0;
  [[nodiscard]] virtual Subscription onBuildPhase(DocumentState,
                                                  BuildPhaseListener) = 0;
  [[nodiscard]] virtual Subscription onDocumentPhase(DocumentState,
                                                     DocumentPhaseListener) = 0;
  [[nodiscard]] virtual Subscription onDocumentBuildFailed(
      DocumentBuildFailedListener) = 0;

  // The named documents take the supplied options and run missing categories.
  // Automatic relinking waits while a document outside the build still needs
  // to publish its exports. Failed documents do not block it.
  virtual void build(std::span<Document* const>, const CancellationToken&,
                     const BuildOptions& = {}) = 0;

  // Applies the changes, then builds: the token cuts the build, never the
  // changes. Before readers are let in, a changed target or export resets its
  // dependants, and any changed or new document retries unresolved references.
  virtual void update(std::span<const std::string_view> changed,
                      std::span<const std::string_view> deleted,
                      const CancellationToken&) = 0;

  // Updates ask for `kBuiltIn` and `kFast` by default. An interrupted request
  // survives automatic relinking until an explicit build or reset replaces it.
  [[nodiscard]] virtual BuildOptions& updateBuildOptions() noexcept = 0;
  [[nodiscard]] virtual const BuildOptions& updateBuildOptions()
      const noexcept = 0;

  // Undoes every state above the one given. Back to `Changed`, the tree goes,
  // and every document with a reference into it goes back to `ComputedScopes`
  // first. Throws `std::logic_error` once its write has run a build that is not
  // isolated.
  virtual void resetToState(Document&, DocumentState) = 0;
};

}  // namespace cursiv
