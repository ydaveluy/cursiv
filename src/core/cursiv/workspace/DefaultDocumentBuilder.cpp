#include "cursiv/workspace/DefaultDocumentBuilder.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/references/Linker.hpp"
#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/BuildProgress.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/LanguageServiceError.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"

namespace cursiv {

namespace {

// Only documents outside the change set need an intact reference row.
bool indexed_except(const Documents& store, std::size_t indexed,
                    const auto& changed) {
  if (indexed == store.size()) return true;
  for (const auto id : changed)
    if (auto d = store.getDocument(id);
        d && d->state.load() < DocumentState::IndexedReferences)
      ++indexed;
  return indexed == store.size();
}

// A partial index needs the whole snapshot. Both walks follow document order.
void visit_sources(const Documents& store,
                   std::span<const std::shared_ptr<Document>> held,
                   const std::unordered_set<DocumentId>& affected, auto visit) {
  if (!held.empty()) {
    for (const auto& d : held) visit(d.get(), affected.contains(d->id));
    return;
  }
  std::vector<DocumentId> ids(affected.begin(), affected.end());
  std::ranges::sort(ids);
  for (const auto id : ids)
    if (auto d = store.getDocument(id)) visit(d.get(), true);
}

}  // namespace

DefaultDocumentBuilder::DefaultDocumentBuilder(SharedCoreServices& shared)
    : _shared(shared), _updateBuildOptions(detail::typing_build_options()) {}

std::vector<Document*> DefaultDocumentBuilder::pending(
    std::span<Document* const> all, DocumentState phaseEnd) const {
  std::vector<Document*> work;
  work.reserve(all.size());
  for (Document* d : all)
    if (!d->buildFailed && d->state.load() < phaseEnd &&
        (phaseEnd != DocumentState::Validated ||
         getBuildOptions(*d).validation))
      work.push_back(d);
  // Keep request order within each group, with open documents first.
  std::ranges::stable_partition(work, &Document::isOpen);
  return work;
}

void DefaultDocumentBuilder::runPhase(
    std::span<Document* const> all, std::initializer_list<Step> steps,
    BuildProgress& progress, const CancellationToken& token,
    std::optional<cursiv::FunctionRef<void()>> beforePublish) {
  const DocumentState phaseEnd = (steps.end() - 1)->state;
  std::vector<Document*> work = pending(all, phaseEnd);
  // One held back from an earlier phase waits for the next build.
  std::erase_if(work, [&](const Document* d) {
    return static_cast<int>(d->state.load()) + 1 <
           static_cast<int>(steps.begin()->state);
  });
  // Tested even when there is nothing to do: a cancelled build must not end as
  // a complete one.
  throwIfCancelled(token);
  const auto publish = [&](Document& d, DocumentState state) {
    d.state = state;
    progress.notifyDocument(d);
    notifyDocumentPhase(d, state, token);
  };
  const auto run = [&](Document* document) {
    Document& d = *document;
    const DocumentState entry = d.state.load();
    for (const Step& step : steps) {
      if (entry >= step.state) continue;
      throwIfCancelled(token);
      try {
        step.body(d, *d.language, token);
      } catch (const detail::LanguageServiceError& error) {
        d.reportBuildFailure(error.what());
      }
      if (d.buildFailed) {
        progress.notifyDocument(d);
        break;
      }
      if (step.state != DocumentState::ComputedScopes) publish(d, step.state);
    }
  };
  std::exception_ptr failure;
  // The pool is a required slot: a container without it is refused at
  // registration, so no null check.
  detail::keep_first_failure(
      failure, [&] { _shared.taskScheduler->parallelFor(token, work, run); });
  // Published exports can invalidate old links even when this phase failed.
  if (beforePublish) (*beforePublish)();
  if (failure != nullptr) std::rethrow_exception(failure);
  throwIfCancelled(token);
  // Pending documents start at or below the first step. Each successive
  // step keeps only the documents that reached it.
  for (const Step& step : steps) {
    if (step.state == DocumentState::ComputedScopes) {
      // The exports are announced before any reference is readable. A listener
      // or waiter may follow one into any other document: bind all the scopes
      // before publishing the first one.
      throwIfCancelled(token);
      for (Document* d : work)
        if (!d->buildFailed) bindReferences(*d);
      const auto ready = [&](Document* d) {
        if (!d->buildFailed) publish(*d, step.state);
      };
      if (_documentPhaseListeners[static_cast<std::size_t>(step.state)].empty())
        for (Document* d : work) ready(d);
      else
        _shared.taskScheduler->parallelFor(kNoCancel, work, ready);
      throwIfCancelled(token);
    }
    std::erase_if(
        work, [&](const Document* d) { return d->state.load() < step.state; });
    if (step.state == DocumentState::Validated)
      for (Document* d : all)
        if (d->buildFailed) {
          prepareBuild({&d, 1}, getBuildOptions(*d));
          detail::tell_every(_buildFailedListeners,
                             [&](const auto& listener) { listener(*d); });
        }
    // The listeners hear the state on this thread, before any other reads at
    // it: one may empty a cache. A cancelled phase, gone by exception above, is
    // never reported.
    progress.reachState(step.state);
    detail::keep_first_failure(
        failure, [&] { notifyBuildPhase(work, step.state, token); });
    progress.publishState(step.state);
    if (failure != nullptr) std::rethrow_exception(failure);
  }
}

void DefaultDocumentBuilder::notifyBuildPhase(
    std::span<Document* const> documents, DocumentState state,
    const CancellationToken& token) {
  detail::tell_every(_buildPhaseListeners[static_cast<std::size_t>(state)],
                     [&](const auto& listener) { listener(documents, token); });
}

bool DefaultDocumentBuilder::resultsAreIncomplete(
    const Document& document, const BuildOptions& options) const {
  return options.validation &&
         !findMissingValidationCategories(document, *document.language,
                                          options.validationCategories)
              .empty();
}

void DefaultDocumentBuilder::cleanUpDeleted(std::string_view uri) {
  const auto id = _shared.documents->getDocumentId(uri);
  if (id == kNoDocument) return;
  _shared.indexManager->remove(id);
  (void)_shared.documents->deleteDocument(id);
}

void DefaultDocumentBuilder::markAsCompleted(
    const Document& document, std::span<const ValidationCategory* const> ran) {
  auto& record = _records[document.id];
  if (record.revision != document.buildRevision) {
    record.revision = document.buildRevision;
    record.ran.clear();
  }
  // All or none: past the reservation nothing allocates, so a refusal records
  // no category of `ran`.
  record.ran.reserve(record.ran.size() + ran.size());
  for (const ValidationCategory* category : ran)
    if (std::ranges::find(record.ran, category) == record.ran.end())
      record.ran.push_back(category);
}

std::vector<std::string> DefaultDocumentBuilder::findChangedUris(
    std::string_view changed) const {
  // The common case, and the cheap one: the workspace already holds it.
  if (const std::shared_ptr<Document> held =
          _shared.documents->getDocument(changed))
    return {held->uri};

  const FileSystemProvider& files = *_shared.fileSystemProvider;
  const WorkspaceManager& workspace = *_shared.workspaceManager;
  FileSystemNode entry;
  try {
    entry = files.stat(changed);
  } catch (const FileSystemError&) {
    // The entry may have disappeared since the editor reported it.
    return {};
  }
  if (!workspace.isIncluded(entry)) return {};
  // Never stopped: an update records every change before it may stop.
  if (entry.isDirectory) return workspace.searchFolder(changed, kNoCancel);
  return {normalizeUri(changed)};
}

void DefaultDocumentBuilder::emitUpdate(
    std::span<const std::string_view> changed,
    std::span<const std::string_view> deleted) {
  detail::tell_every(_updateListeners,
                     [&](const auto& listener) { listener(changed, deleted); });
}

void DefaultDocumentBuilder::notifyDocumentPhase(
    Document& document, DocumentState state, const CancellationToken& token) {
  detail::tell_every(_documentPhaseListeners[static_cast<std::size_t>(state)],
                     [&](const auto& listener) {
                       try {
                         listener(document, token);
                       } catch (const OperationCancelled&) {
                         // The phase tests the token itself, once every
                         // listener has received.
                       }
                     });
}

Subscription DefaultDocumentBuilder::onUpdate(DocumentUpdateListener listener) {
  return detail::subscribe(_updateListeners, std::move(listener));
}

Subscription DefaultDocumentBuilder::onReset(DocumentResetListener listener) {
  return detail::subscribe(_resetListeners, std::move(listener));
}

Subscription DefaultDocumentBuilder::onBuildPhase(DocumentState state,
                                                  BuildPhaseListener listener) {
  return detail::subscribe(
      _buildPhaseListeners[static_cast<std::size_t>(state)],
      std::move(listener));
}

Subscription DefaultDocumentBuilder::onDocumentPhase(
    DocumentState state, DocumentPhaseListener listener) {
  return detail::subscribe(
      _documentPhaseListeners[static_cast<std::size_t>(state)],
      std::move(listener));
}

Subscription DefaultDocumentBuilder::onDocumentBuildFailed(
    DocumentBuildFailedListener listener) {
  return detail::subscribe(_buildFailedListeners, std::move(listener));
}

BuildOptions DefaultDocumentBuilder::getBuildOptions(
    const Document& document) const {
  if (const auto at = _records.find(document.id);
      at != _records.end() && at->second.request)
    return *at->second.request;
  return updateBuildOptionsFor(*document.language);
}

BuildOptions DefaultDocumentBuilder::updateBuildOptionsFor(
    const CoreServices&) const {
  return _updateBuildOptions;
}

void DefaultDocumentBuilder::prepareBuild(std::span<Document* const> documents,
                                          const BuildOptions& options) {
  for (const Document* const d : documents) {
    auto& record = _records[d->id];
    record.request.emplace(options);
    record.completed = false;
  }
}

void DefaultDocumentBuilder::build(std::span<Document* const> documents,
                                   const CancellationToken& token,
                                   const BuildOptions& options) {
  // The index and the requests are keyed by the store's identities.
  for (const Document* const d : documents)
    if (_shared.documents->getDocument(d->id).get() != d)
      throw DocumentStoreError("cursiv: '" + d->uri +
                               "' is built once the store holds it: add it "
                               "with Documents::addDocument");
  const auto body = [&](BuildProgress& progress) {
    std::vector<std::string_view> uris;
    uris.reserve(documents.size());
    for (Document* d : documents) {
      uris.push_back(d->uri);
      if (d->buildFailed) resetDocument(*d, d->state.load());
    }
    // The documents a subscriber resets join this explicit request.
    std::vector<DocumentId> reset;
    {
      const auto resets = onReset(
          [&](const Document& d, DocumentState) { reset.push_back(d.id); });
      emitUpdate(uris, {});
    }
    prepareBuild(documents, options);
    std::vector<Document*> work(documents.begin(), documents.end());
    std::ranges::sort(reset);
    for (const auto id : reset)
      if (auto d = _shared.documents->getDocument(id)) work.push_back(d.get());
    buildDocuments(std::move(work), progress, token);
  };
  _shared.workspaceLock->runBuild(options.isolated, body);
}

void DefaultDocumentBuilder::buildDocuments(
    std::optional<std::vector<Document*>> requested, BuildProgress& progress,
    const CancellationToken& token) {
  Documents& store = *_shared.documents;
  std::vector<std::shared_ptr<Document>> held;
  IndexManager& index = *_shared.indexManager;
  const DocumentFactory& factory = *_shared.documentFactory;

  const auto indexed = index.indexedDocumentCount();
  auto work = requested ? std::move(*requested) : prepareUpdate();
  // Parallel phases schedule each document once, in request order.
  std::unordered_set<Document*> scheduled(work.size());
  std::erase_if(work, [&](Document* d) { return !scheduled.insert(d).second; });

  // A missing reference row outside the request may be an interrupted link.
  auto accounted = indexed;
  bool newContent = false, newScopes = false;
  bool hasScopes = indexed != 0;
  for (const Document* d : work) {
    const auto state = d->state.load();
    if (state < DocumentState::IndexedReferences) ++accounted;
    if (state < DocumentState::IndexedContent) newContent = true;
    if (state < DocumentState::ComputedScopes) newScopes = true;
    if (state >= DocumentState::ComputedScopes) hasScopes = true;
  }
  const bool complete = accounted == store.size();
  bool canRelink = true;
  if (!complete) {
    held = store.all();
    for (const auto& d : held) {
      const auto state = d->state.load();
      if (state >= DocumentState::ComputedScopes) {
        hasScopes = true;
        continue;
      }
      if (d->buildFailed) continue;
      // A published export needs its scopes even on a targeted resume.
      if (state == DocumentState::IndexedContent) {
        newScopes = true;
        if (scheduled.insert(d.get()).second) work.push_back(d.get());
      } else if (!scheduled.contains(d.get())) {
        canRelink = false;
      }
    }
  }

  if (requested && newScopes && hasScopes) _newExports = true;

  const auto reconcile = [&](const std::unordered_set<DocumentId>& affected,
                             const std::unordered_set<DocumentId>& moved) {
    visit_sources(store, held, affected, [&](Document* d, bool relink) {
      const auto state = d->state.load();
      if (moved.empty()) {
        if (state < DocumentState::IndexedContent) return;
      } else if (moved.contains(d->id) ||
                 (state <= DocumentState::ComputedScopes &&
                  scheduled.contains(d))) {
        return;
      }
      if (relink) {
        if (state >= DocumentState::IndexedContent)
          resetDocument(*d, DocumentState::ComputedScopes, Reset::Relink);
      } else if (state != DocumentState::ComputedScopes || d->buildFailed) {
        return;
      }
      if (canRelink && scheduled.insert(d).second) work.push_back(d);
    });
  };
  reconcile(index.affectedDocuments({}), {});

  std::unordered_set<DocumentId> changed;
  if (newContent && hasScopes)
    for (const Document* d : work)
      if (d->state.load() < DocumentState::IndexedContent)
        changed.insert(d->id);

  // A document `Validated` by a narrower request re-enters the validating phase
  // alone: the tree, the scopes and both index halves stand.
  for (Document* d : work)
    if (d->state.load() == DocumentState::Validated &&
        resultsAreIncomplete(*d, getBuildOptions(*d)))
      lower(*d, DocumentState::IndexedReferences);
  // Drop unindexed resolutions before readers enter. New exports or scopes can
  // invalidate them even outside the requested documents.
  if (newScopes && !complete) {
    for (const auto& d : held) dropUnindexedLinks(*d);
  } else {
    for (Document* d : work) dropUnindexedLinks(*d);
  }

  // All that had to go down is down, unless new exports take more with them:
  // `publishContent` then lets the reads in.
  if (changed.empty()) progress.allowReads();

  const auto publishContent = [&] {
    reconcile(index.affectedDocuments(changed), changed);
    progress.allowReads();
  };

  runPhase(
      work,
      {{DocumentState::Parsed,
        [&](Document& d, const CoreServices&, const CancellationToken& phase) {
          factory.update(d, phase);
        }},
       {DocumentState::IndexedContent,
        [&](const Document& d, const CoreServices&,
            const CancellationToken& phase) { index.updateContent(d, phase); }},
       {DocumentState::ComputedScopes,
        [](Document& d, const CoreServices& language,
           const CancellationToken& phase) {
          computeLocalScopes(d, language, phase);
        }}},
      progress, token,
      !changed.empty()
          ? std::optional<cursiv::FunctionRef<void()>>{publishContent}
          : std::nullopt);

  try {
    // A phase of its own: every local scope is written before the first link
    // reads one, so a cross-document lookup never memoizes a false miss.
    runPhase(work,
             {{DocumentState::Linked,
               [](Document& d, const CoreServices& language,
                  const CancellationToken& phase) {
                 detail::language_call(
                     "Linking", [&] { language.linker->link(d, phase); });
               }},
              {DocumentState::IndexedReferences,
               [&](const Document& d, const CoreServices&,
                   const CancellationToken& phase) {
                 index.updateReferences(d, phase);
               }}},
             progress, token);
  } catch (...) {
    // Linked but not indexed is a state the document cannot keep: back to
    // `ComputedScopes`, so the next build relinks it. Its memo is dropped
    // there, before that build lets reads in.
    for (Document* d : work)
      if (d->state.load() == DocumentState::Linked)
        lower(*d, DocumentState::ComputedScopes);
    throw;
  }

  for (const Document* const d : work) _records.try_emplace(d->id);
  runPhase(work,
           {{DocumentState::Validated,
             [this](Document& d, const CoreServices& language,
                    const CancellationToken& phase) {
               // Per document, not per build: each keeps what it was asked.
               const BuildOptions options = getBuildOptions(d);
               validate(d, language, options.validationCategories, phase);
             }}},
           progress, token);

  for (const Document* const d : work)
    if (const auto at = _records.find(d->id);
        at != _records.end() && at->second.request)
      at->second.completed =
          d->buildFailed || d->state.load() >= lastState(*at->second.request);
}

void DefaultDocumentBuilder::update(std::span<const std::string_view> changed,
                                    std::span<const std::string_view> deleted,
                                    const CancellationToken& token) {
  _shared.workspaceLock->runBuild(false, [&](BuildProgress& progress) {
    applyUpdate(changed, deleted);
    throwIfCancelled(token);
    buildDocuments(std::nullopt, progress, token);
  });
}

void DefaultDocumentBuilder::applyUpdate(
    std::span<const std::string_view> changed,
    std::span<const std::string_view> deleted) {
  Documents& store = *_shared.documents;

  // Expanded first, and everything below reads the expansion: a folder reported
  // as changed is every document under it, and a subscriber told the folder
  // would have nothing to look up.
  std::vector<std::string> expanded;
  for (const std::string_view uri : changed)
    for (std::string& found : findChangedUris(uri))
      expanded.push_back(std::move(found));
  std::ranges::sort(expanded);
  expanded.erase(std::ranges::unique(expanded).begin(), expanded.end());
  std::vector<std::string_view> changedUris(expanded.begin(), expanded.end());

  // A held document is itself, whatever lies under its URI; a folder is every
  // document under it.
  std::vector<std::string> gone;
  for (const std::string_view uri : deleted) {
    if (const std::shared_ptr<Document> held = store.getDocument(uri)) {
      gone.push_back(held->uri);
      continue;
    }
    for (const std::shared_ptr<Document>& d : store.getDocuments(uri))
      gone.push_back(d->uri);
  }
  std::ranges::sort(gone);
  gone.erase(std::ranges::unique(gone).begin(), gone.end());
  const std::vector<std::string_view> deletedUris(gone.begin(), gone.end());

  // A URI keeps its identity after deletion. An open document at `Parsed`
  // keeps its fresh parse unless it is being deleted.
  std::unordered_set<DocumentId> moved;
  std::vector<std::shared_ptr<Document>> resets;
  resets.reserve(changedUris.size() + deletedUris.size());
  const auto note = [&](std::string_view uri, bool deleting) {
    const DocumentId id = store.getDocumentId(uri);
    if (id == kNoDocument) return;
    moved.insert(id);
    auto d = store.getDocument(id);
    if (!d) return;
    if (!deleting && d->isOpen && d->state == DocumentState::Parsed &&
        !d->buildFailed)
      return;
    resets.push_back(std::move(d));
  };
  for (const std::string_view uri : changedUris) note(uri, false);
  for (const std::string_view uri : deletedUris) note(uri, true);

  // Told as changed and kept as they are: the documents not indexed yet, which
  // joined the store by themselves or whose build was cut.
  std::vector<std::shared_ptr<Document>> unindexed;
  if (!indexed_except(store, _shared.indexManager->indexedDocumentCount(),
                      moved))
    store.visit([&](const std::shared_ptr<Document>& d) {
      if (d->state.load() < DocumentState::IndexedContent && !d->buildFailed &&
          !moved.contains(d->id))
        unindexed.push_back(d);
    });

  // A listener's failure stops no reset and no deletion: it is rethrown last.
  std::exception_ptr failure;
  // Broken references first, unless the exports stand since the last retry: a
  // changed, new or newly built document may declare the symbol they miss.
  if (_newExports || !changedUris.empty() || !deletedUris.empty() ||
      _shared.indexManager->indexedDocumentCount() != store.size()) {
    letGoOf(moved, true, failure);
    _newExports = false;
  }

  std::exception_ptr refused;
  for (const auto& d : resets)
    detail::keep_first_failure(refused, [&] {
      resetDocument(*d, DocumentState::Changed, Reset::Batch);
    });

  // A tree that survived a refused reset may still point into the batch.
  // Release those links before notifying anyone or changing the store.
  if (refused)
    for (const auto& d : resets)
      if (d->state.load() >= DocumentState::ComputedScopes)
        detail::keep_first_failure(refused, [&] {
          resetDocument(*d, DocumentState::ComputedScopes, Reset::Batch);
        });
  for (const auto& d : resets) {
    const auto state = d->state.load();
    if (state == DocumentState::Changed ||
        state == DocumentState::ComputedScopes)
      detail::keep_first_failure(failure, [&] { notifyReset(*d, state); });
  }
  if (refused) std::rethrow_exception(refused);
  for (const std::string_view uri : deletedUris)
    detail::keep_first_failure(failure, [&] { cleanUpDeleted(uri); });

  // Install new documents at `Changed`. As in the initial scan, a custom
  // filter can admit files that no language claims.
  const DocumentFactory& factory = *_shared.documentFactory;
  std::size_t installed = 0;
  for (const std::string_view uri : changedUris)
    detail::keep_first_failure(failure, [&] {
      if (!store.hasDocument(uri)) {
        try {
          auto d =
              factory.create(TextDocument::create(std::string(uri), {}, 0, {}));
          store.addDocument(d);
        } catch (const ServiceRegistryError&) {
          return;
        }
      }
      changedUris[installed++] = uri;
    });
  changedUris.resize(installed);
  for (const auto& d : unindexed) changedUris.push_back(d->uri);

  // Report the changes visible in the store even if a listener failed.
  detail::keep_first_failure(failure,
                             [&] { emitUpdate(changedUris, deletedUris); });
  if (failure) std::rethrow_exception(failure);
}

DocumentState DefaultDocumentBuilder::lastState(const BuildOptions& options) {
  return options.validation ? DocumentState::Validated
                            : DocumentState::IndexedReferences;
}

std::vector<Document*> DefaultDocumentBuilder::prepareUpdate() {
  std::unordered_map<const CoreServices*, BuildOptions> asked;
  std::vector<Document*> work;
  _shared.documents->visit([&](const std::shared_ptr<Document>& held) {
    Document* const d = held.get();
    if (const auto at = _records.find(d->id);
        at != _records.end() && at->second.request) {
      if (!at->second.completed) return work.push_back(d);
      if (d->buildFailed) return;
    }
    const auto [at, fresh] = asked.try_emplace(d->language);
    BuildOptions& options = at->second;
    if (fresh) options = updateBuildOptionsFor(*d->language);
    if (d->state.load() >= lastState(options) &&
        !resultsAreIncomplete(*d, options))
      return;
    work.push_back(d);
    prepareBuild({&d, 1}, options);
  });
  return work;
}

void DefaultDocumentBuilder::refuseResetDuringReads() const {
  if (_shared.workspaceLock->readsAllowed())
    throw std::logic_error(
        "cursiv: a document is reset before the build of its write lets reads "
        "in, never after");
}

void DefaultDocumentBuilder::letGoOf(
    const std::unordered_set<DocumentId>& moved, bool repair,
    std::exception_ptr& failure) {
  refuseResetDuringReads();
  using enum DocumentState;
  const IndexManager& index = *_shared.indexManager;
  auto affected = index.affectedDocuments(moved);
  Documents& store = *_shared.documents;
  std::vector<std::shared_ptr<Document>> held;
  if (!indexed_except(store, index.indexedDocumentCount(), moved))
    held = store.all();
  if (repair) {
    std::unordered_set<DocumentId> retries;
    for (const auto& d : held)
      if (d->state.load() < IndexedReferences && d->hasLinkingErrors())
        retries.insert(d->id);
    index.collectUnresolved(moved, retries);
    if (!retries.empty()) affected.merge(retries);
  }
  visit_sources(store, held, affected, [&](Document* d, bool relink) {
    if (moved.contains(d->id)) return;
    if (relink)
      resetDocument(*d, ComputedScopes, Reset::Relink, &failure);
    else if (!moved.empty())
      dropUnindexedLinks(*d, &failure);
  });
}

void DefaultDocumentBuilder::dropUnindexedLinks(Document& document,
                                                std::exception_ptr* failure) {
  const CoreServices* const language = document.language;
  if (document.state.load() >= DocumentState::IndexedReferences) return;
  refuseResetDuringReads();
  // Unbound references have resolved nothing. Those of a document whose scopes
  // were not published are unbound: they are computed again beside readers.
  if (DocumentReferences* const references =
          document.parseResult.references.get();
      references != nullptr && references->document.load() != nullptr) {
    language->linker->unlink(document);
    if (document.state.load() < DocumentState::ComputedScopes)
      references->document.store(nullptr, std::memory_order_release);
  }
  lower(document, DocumentState::ComputedScopes, failure);
}

void DefaultDocumentBuilder::resetToState(Document& document,
                                          DocumentState state) {
  // A deleted instance keeps its id, which may now name another tree.
  if (document.id != kNoDocument &&
      _shared.documents->getDocument(document.id).get() != &document)
    return;
  std::exception_ptr failure;
  if (state == DocumentState::Changed &&
      document.state.load() != DocumentState::Changed)
    letGoOf({document.id}, false, failure);
  resetDocument(document, state, Reset::Explicit, &failure);
  if (failure) std::rethrow_exception(failure);
}

void DefaultDocumentBuilder::resetDocument(Document& document,
                                           DocumentState state, Reset reason,
                                           std::exception_ptr* failure) {
  refuseResetDuringReads();
  IndexManager& index = *_shared.indexManager;
  const CoreServices* language = document.language;
  using enum DocumentState;
  // A document at `Changed` already holds an empty result. Above it, one is
  // made before anything is undone: a refused allocation leaves the document
  // and its index rows as they were.
  std::optional<ParseResult> empty;
  if (state == Changed && document.state.load() != Changed) empty.emplace();
  if (document.buildFailed && state > document.state.load()) return;
  // Undoes `Linked` in a tree that stays, for any target below `Linked`: any
  // read can memoize a resolution. Before the rest: resolutions go before the
  // descriptions they name, and a linker that throws leaves the document whole.
  if (state != Changed && state <= ComputedScopes)
    language->linker->unlink(document);
  switch (state) {
    case Changed:
      [[fallthrough]];
    case Parsed:
      index.removeContent(document.id);
      [[fallthrough]];
    case IndexedContent:
      // Undoes `ComputedScopes`: without its scopes no reference is readable.
      document.localSymbols = {};
      if (DocumentReferences* const references =
              document.parseResult.references.get())
        references->document.store(nullptr, std::memory_order_release);
      [[fallthrough]];
    case ComputedScopes:
      [[fallthrough]];
    case Linked:
      index.removeReferences(document.id);
      [[fallthrough]];
    case IndexedReferences:
      document.diagnostics.clear();
      document.buildFailed = false;
      if (auto at = _records.find(document.id); at != _records.end()) {
        auto& record = at->second;
        if (reason == Reset::Relink && record.request && !record.completed)
          record.ran.clear();
        else
          _records.erase(at);
      }
      [[fallthrough]];
    case Validated:
      break;
  }
  // The tree goes last: dropping it invalidates every pointer above, the local
  // symbols included, and makes the text replaceable.
  if (empty) document.parseResult = std::move(*empty);
  if (reason == Reset::Batch)
    document.state = std::min(document.state.load(), state);
  else
    lower(document, state, failure);
}

void DefaultDocumentBuilder::lower(Document& document, DocumentState state,
                                   std::exception_ptr* failure) {
  if (document.state.load() > state) document.state = state;
  if (failure == nullptr) return notifyReset(document, state);
  detail::keep_first_failure(*failure, [&] { notifyReset(document, state); });
}

void DefaultDocumentBuilder::notifyReset(const Document& document,
                                         DocumentState state) const {
  detail::tell_every(_resetListeners,
                     [&](const auto& listener) { listener(document, state); });
}

void DefaultDocumentBuilder::computeLocalScopes(
    Document& document, const CoreServices& language,
    const CancellationToken& token) {
  document.localSymbols = detail::language_call("Computing local scopes", [&] {
    return language.scopeComputation->collectLocalSymbols(document, token);
  });
}

void DefaultDocumentBuilder::bindReferences(Document& document) {
  // Makes the references readable from `ComputedScopes` on. Stored with release
  // order: a reader that sees the document sees its local symbols.
  if (DocumentReferences* const references =
          document.parseResult.references.get())
    references->document.store(&document, std::memory_order_release);
}

// What `requested` still asks of `document`. An empty request means the
// `kBuiltIn` half and every category of the language's registry.
std::vector<const ValidationCategory*>
DefaultDocumentBuilder::findMissingValidationCategories(
    const Document& document, const CoreServices& language,
    std::span<const ValidationCategory* const> requested) const {
  const bool all = requested.empty();
  if (all) requested = language.validationRegistry->categories();
  std::span<const ValidationCategory* const> ran;
  if (const auto it = _records.find(document.id);
      it != _records.end() && it->second.revision == document.buildRevision)
    ran = it->second.ran;
  std::vector<const ValidationCategory*> missing;
  const auto want = [&](const ValidationCategory* category) {
    if (std::ranges::find(ran, category) != ran.end() ||
        std::ranges::find(missing, category) != missing.end())
      return;
    if (missing.empty()) missing.reserve(requested.size() + all);
    missing.push_back(category);
  };
  if (all) want(&kBuiltIn);
  for (const auto* category : requested) want(category);
  return missing;
}

// Runs only the categories the request still needs and merges their diagnostics
// into the published ones.
void DefaultDocumentBuilder::validate(
    Document& document, const CoreServices& language,
    std::span<const ValidationCategory* const> categories,
    const CancellationToken& token) {
  const std::vector<const ValidationCategory*> missing =
      findMissingValidationCategories(document, language, categories);
  if (missing.empty()) return markAsCompleted(document, missing);

  std::vector<Diagnostic> found = detail::language_call("Validation", [&] {
    return language.documentValidator->validateDocument(
        document, token, {.categories = missing});
  });
  std::vector<Diagnostic>& published = document.diagnostics;
  published.reserve(published.size() + found.size());

  // Recorded before the diagnostics are published, which cannot fail: a
  // record that throws publishes nothing, and the next build runs the same
  // categories once, not twice.
  markAsCompleted(document, missing);
  const auto added =
      published.insert(published.end(), std::move_iterator(found.begin()),
                       std::move_iterator(found.end()));
  std::ranges::inplace_merge(published, added, {},
                             [](const Diagnostic& d) { return d.range.begin; });
}

}  // namespace cursiv
