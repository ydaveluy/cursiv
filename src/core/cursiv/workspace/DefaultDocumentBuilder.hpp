#pragma once

#include <array>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

class BuildProgress;
struct CoreServices;
struct SharedCoreServices;

// Documents advance in parallel, with barriers before linking and validation.
// New exports invalidate their dependants before readers enter.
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

  [[nodiscard]] Subscription onUpdate(DocumentUpdateListener) override;
  [[nodiscard]] Subscription onReset(DocumentResetListener) override;
  [[nodiscard]] Subscription onBuildPhase(DocumentState,
                                          BuildPhaseListener) override;
  [[nodiscard]] Subscription onDocumentPhase(DocumentState,
                                             DocumentPhaseListener) override;
  [[nodiscard]] Subscription onDocumentBuildFailed(
      DocumentBuildFailedListener) override;

  ~DefaultDocumentBuilder() noexcept override = default;

 protected:
  // The phase's work list. An override keeps each document once: two bodies on
  // one document would run at the same time.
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
                              BuildProgress&, const CancellationToken&);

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

  // Tells one document's state to its listeners, in subscription order, from
  // the worker that reached it. `OperationCancelled` counts as received;
  // another failure is rethrown after the last listener.
  virtual void notifyDocumentPhase(Document&, DocumentState,
                                   const CancellationToken&);

 private:
  // Throws `std::logic_error` once the write lets reads in: one may then hold
  // any tree or link, so nothing may be reset.
  void refuseResetDuringReads() const;
  // Drop pointers to moving targets before their trees go. Here and below, a
  // listener's failure goes to `failure` when there is one, and stops nothing.
  void letGoOf(const std::unordered_set<DocumentId>& moved, bool repair,
               std::exception_ptr& failure);
  // Takes a document below `IndexedReferences` back to `ComputedScopes`: no
  // dependency row protects the targets of its links. Listeners are told even
  // if it held none.
  void dropUnindexedLinks(Document& document,
                          std::exception_ptr* failure = nullptr);
  // A relink keeps an unfinished request. A batch defers notifications
  // until all its documents have released their trees.
  enum class Reset { Explicit, Relink, Batch };
  void resetDocument(Document& document, DocumentState state,
                     Reset reason = Reset::Explicit,
                     std::exception_ptr* failure = nullptr);
  // Takes the state down and tells it. The caches kept per state forget the
  // document even when its state stays, as its resolutions may have gone.
  void lower(Document& document, DocumentState state,
             std::exception_ptr* failure = nullptr);
  void notifyReset(const Document& document, DocumentState state) const;

  // One state of a phase and the work that reaches it.
  struct Step {
    DocumentState state;
    cursiv::FunctionRef<void(Document&, const CoreServices&,
                             const CancellationToken&)>
        body;
  };

  // A document runs the steps above the state it entered at, each told as it is
  // reached, `ComputedScopes` once the states before it are published.
  // `beforePublish` runs after the workers, even when the phase failed.
  void runPhase(
      std::span<Document* const> all, std::initializer_list<Step> steps,
      BuildProgress&, const CancellationToken&,
      std::optional<cursiv::FunctionRef<void()>> beforePublish = std::nullopt);

  static void computeLocalScopes(Document&, const CoreServices&,
                                 const CancellationToken&);
  static void bindReferences(Document&);
  void applyUpdate(std::span<const std::string_view> changed,
                   std::span<const std::string_view> deleted);
  // The state a request is done at.
  [[nodiscard]] static DocumentState lastState(const BuildOptions&);
  // Resume unfinished builds and select documents missing requested checks.
  [[nodiscard]] std::vector<Document*> prepareUpdate();

  SharedCoreServices& _shared;
  BuildOptions _updateBuildOptions;
  // Read inside builds without a lock, under the interface's subscription rule.
  // A dropped listener is skipped, and leaves the list at the next
  // subscription.
  template <class Listener>
  using ListenersByState =
      std::array<detail::Listeners<Listener>, kDocumentStateCount>;
  detail::Listeners<DocumentUpdateListener> _updateListeners;
  detail::Listeners<DocumentResetListener> _resetListeners;
  ListenersByState<BuildPhaseListener> _buildPhaseListeners;
  ListenersByState<DocumentPhaseListener> _documentPhaseListeners;
  detail::Listeners<DocumentBuildFailedListener> _buildFailedListeners;
  // Whether an explicit build brought exports or scopes since an update last
  // retried the broken references.
  bool _newExports = false;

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
