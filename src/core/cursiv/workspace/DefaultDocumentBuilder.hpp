#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

struct CoreServices;
struct SharedCoreServices;

// Documents advance in parallel, with barriers before scoping and linking.
// Resets for new exports happen before any reader is let in. Services are
// read through `_shared` at each use, so one replaced between builds is safe.
class DefaultDocumentBuilder : public DocumentBuilder {
 public:
  explicit DefaultDocumentBuilder(SharedCoreServices& shared);

  void build(std::span<Document* const>, const CancellationToken&,
             const BuildOptions& = {}) override;
  void update(std::span<const std::string_view> changed,
              std::span<const std::string_view> deleted,
              const CancellationToken&) override;
  void resetToState(Document&, DocumentState) override;
  [[nodiscard]] BuildOptions& updateBuildOptions() noexcept override {
    return _updateBuildOptions;
  }
  [[nodiscard]] const BuildOptions& updateBuildOptions()
      const noexcept override {
    return _updateBuildOptions;
  }

  void addBuildPhaseListener(BuildPhaseListener&) override;
  void removeBuildPhaseListener(BuildPhaseListener&) override;
  void addDocumentPhaseListener(DocumentPhaseListener&) override;
  void removeDocumentPhaseListener(DocumentPhaseListener&) override;
  void addDocumentUpdateListener(DocumentUpdateListener&) override;
  void removeDocumentUpdateListener(DocumentUpdateListener&) override;

  [[nodiscard]] WaitOutcome waitUntil(DocumentState,
                                      const CancellationToken&) const override;
  [[nodiscard]] WaitOutcome waitUntil(DocumentState, DocumentId,
                                      const CancellationToken&) const override;
  [[nodiscard]] DocumentState currentState() const noexcept override;
  ~DefaultDocumentBuilder() noexcept override = default;

 protected:
  // The phase's work list. A document no language claims is left out: it keeps
  // its state, and a wait on it answers `Unreachable`. An override keeps each
  // document once: two bodies on one document would run at the same time.
  [[nodiscard]] virtual std::vector<Document*> pending(
      std::span<Document* const> all, DocumentState phaseEnd) const;

  virtual void validate(Document&, const CoreServices&,
                        std::span<const ValidationCategory* const> categories,
                        const CancellationToken&);

  // What this document was last built with, or what an update asks of it when
  // it has never been built.
  [[nodiscard]] virtual BuildOptions getBuildOptions(const Document&) const;

  // What an update asks of a document of `language`: `updateBuildOptions()`,
  // unless a language is configured otherwise. Asked off the builder's lock,
  // from any worker.
  [[nodiscard]] virtual BuildOptions updateBuildOptionsFor(
      const CoreServices& language) const;

  // Requests are fixed between phases, before workers read their options.
  virtual void prepareBuild(std::span<Document* const>, const BuildOptions&);

  // An absent request selects the documents of an update after listeners ran.
  virtual void buildDocuments(std::optional<std::vector<Document*>> requested,
                              const CancellationToken&);

  // The categories of `requested` this document still needs: the request
  // expanded (empty is the built-in half plus every category the language's
  // registry declares), minus what already ran on this revision.
  [[nodiscard]] virtual std::vector<const ValidationCategory*>
  findMissingValidationCategories(
      const Document&, const CoreServices&,
      std::span<const ValidationCategory* const> requested) const;

  // A state reached, told to the listeners. Called on the publishing thread
  // once the phase has drained, with the documents that reached the state in
  // this build.
  virtual void notifyBuildPhase(std::span<Document* const>, DocumentState,
                                const CancellationToken&);

  // Whether this document still lacks part of what `options` asks. A
  // `Validated` document is done with the categories it was asked, never with
  // everything, so a wider request after a narrower one reopens it here.
  [[nodiscard]] virtual bool resultsAreIncomplete(const Document&,
                                                  const BuildOptions&) const;

  // A custom builder checks every document unless its validation requests
  // depend only on the language options and registered categories.
  [[nodiscard]] virtual bool validationIsLanguageWide() const noexcept;

  // Removes a deleted document once the whole batch has been reset.
  virtual void cleanUpDeleted(std::string_view uri);

  // Records the categories that just ran against the document's revision.
  // Called before their diagnostics are published: an override records all of
  // `ran` or none of it.
  virtual void markAsCompleted(const Document&,
                               std::span<const ValidationCategory* const> ran);

  // The URIs one reported change touches: a held document is itself, a
  // directory is every document under it, a file the store lacks is that file.
  // A URI `WorkspaceManager::isIncluded` refuses touches nothing.
  [[nodiscard]] virtual std::vector<std::string> findChangedUris(
      std::string_view changed) const;

  // What the workspace lost or gained, told before the rebuild that answers it.
  virtual void emitUpdate(std::span<const std::string_view> changed,
                          std::span<const std::string_view> deleted);

  // Tells one document's state to every listener, in registration order, from
  // the worker that reached it. `OperationCancelled` counts as received;
  // another failure is rethrown after the last listener.
  virtual void notifyDocumentPhase(Document&, DocumentState,
                                   const CancellationToken&);

 private:
  // Throws `std::logic_error` once the write allows immediate reads: a reader
  // may then hold any tree or link, so nothing may be reset.
  void refuseResetDuringReads() const;
  // Drop pointers to moving targets before their trees go.
  void letGoOf(const std::unordered_set<DocumentId>& moved, bool repair);
  // A relink keeps an unfinished request. A batch defers notifications
  // until all its documents have released their trees.
  enum class Reset { Explicit, Relink, Batch };
  void resetDocument(Document& document, DocumentState state,
                     Reset reason = Reset::Explicit);
  // Where every document state goes down. The caches kept per state forget the
  // document even when its state stays, as its resolutions may have gone.
  void lower(Document& document, DocumentState state, bool notify = true);
  void notifyReset(const Document& document, DocumentState state) const;

  // One state of a phase and the work that reaches it.
  struct Step {
    DocumentState state;
    cursiv::FunctionRef<void(Document&, const CoreServices&,
                             const CancellationToken&)>
        body;
  };

  // A document runs the steps above the state it entered at, and each state is
  // published once the phase has drained. A step is told as it is reached, or,
  // with `beforePublish`, after it runs, even when the phase failed.
  void runPhase(
      std::span<Document* const> all, std::initializer_list<Step> steps,
      const CancellationToken&,
      std::optional<cursiv::FunctionRef<void()>> beforePublish = std::nullopt);

  static void computeLocalScopes(Document&, const CoreServices&,
                                 const CancellationToken&);
  static void bindReferences(Document&, const CoreServices&);
  void applyUpdate(std::span<const std::string_view> changed,
                   std::span<const std::string_view> deleted);
  // Resume unfinished builds and select documents missing requested checks.
  [[nodiscard]] std::vector<Document*> prepareUpdate(std::size_t indexed);
  void runAttempt(cursiv::FunctionRef<void()> body);
  [[nodiscard]] std::uint64_t beginAttempt();
  // A document's new state wakes whoever waits on that document, not only at
  // the end of the phase.
  void wakeDocumentWaiters(const Document&) const;
  void publishWorkspaceState(DocumentState);
  void publishFailure(std::uint64_t attempt);
  [[nodiscard]] bool failedSince(std::uint64_t attempt) const noexcept {
    return _failedAttempt != 0 && _failedAttempt >= attempt;
  }

  SharedCoreServices& _shared;
  BuildOptions _updateBuildOptions;
  // Read inside builds without a lock, under the interface's registration
  // rule: listeners are configuration, installed outside any build.
  std::vector<BuildPhaseListener*> _phaseListeners;
  std::vector<DocumentPhaseListener*> _documentPhaseListeners;
  std::vector<DocumentUpdateListener*> _updateListeners;
  // Documents to reconsider since the last update, including listener resets.
  std::vector<DocumentId> _changed;
  std::unordered_map<const CoreServices*,
                     std::vector<const ValidationCategory*>>
      _reviewed;

  mutable std::mutex _stateMutex;
  // `condition_variable_any`: its `stop_token` overload registers the callback
  // and the wait as one operation, so a cancellation racing the last predicate
  // test cannot be lost.
  mutable std::condition_variable_any _stateCv;
  // Written under `_stateMutex`; atomic so `currentState` reads it off the
  // lock.
  std::atomic<DocumentState> _currentState = DocumentState::Changed;
  std::uint64_t _buildAttempt = 0;
  std::uint64_t _failedAttempt = 0;  // 0 is "none"
  // Raised under `_stateMutex` by a per-document wait: with none, a state
  // change costs one load.
  mutable std::atomic<std::uint32_t> _documentWaiters = 0;
  // The document of each such wait, under `_stateMutex`: a document nobody
  // waits on wakes nobody.
  mutable std::vector<DocumentId> _awaited;
  // How many times each state was published: a waiter woken by the publication
  // it awaits has been served, even if a later build already dropped
  // `_currentState` back.
  std::array<std::uint64_t, kDocumentStateCount> _published{};
  // Inserted and erased only by the builder's thread, outside phases. Every
  // document of the validating phase has its record first; a body touches only
  // its own.
  struct BuildRecord {
    std::optional<BuildOptions> request;
    bool completed = false;
    std::uint64_t revision = 0;
    std::vector<const ValidationCategory*> ran;
  };
  std::unordered_map<DocumentId, BuildRecord> _records;
};

}  // namespace cursiv
