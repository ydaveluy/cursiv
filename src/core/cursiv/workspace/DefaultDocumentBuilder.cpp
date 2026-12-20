#include "cursiv/workspace/DefaultDocumentBuilder.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <typeinfo>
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
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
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

template <class Call>
void keep_first_failure(std::exception_ptr& failure, Call&& call) {
  try {
    call();
  } catch (...) {
    if (!failure) failure = std::current_exception();
  }
}

// Finish the whole list before reporting the first failure.
template <class Listener, class Tell>
void tell_every(const std::vector<Listener*>& listeners, Tell&& tell) {
  std::exception_ptr failure;
  for (Listener* const listener : listeners)
    keep_first_failure(failure, [&] { tell(*listener); });
  if (failure) std::rethrow_exception(failure);
}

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
        d->language != nullptr &&
        (phaseEnd != DocumentState::Validated ||
         getBuildOptions(*d).validation))
      work.push_back(d);
  // Keep request order within each group, with open documents first.
  if (!std::ranges::is_partitioned(work, &Document::isOpen))
    std::ranges::stable_partition(work, &Document::isOpen);
  return work;
}

void DefaultDocumentBuilder::runPhase(
    std::span<Document* const> all, std::initializer_list<Step> steps,
    const CancellationToken& token,
    std::optional<cursiv::FunctionRef<void()>> beforePublish) {
  const DocumentState phaseEnd = (steps.end() - 1)->state;
  std::vector<Document*> work = pending(all, phaseEnd);
  // Tested even when there is nothing to do: a workspace whose whole tail is
  // unclaimed would otherwise never look at the token again.
  throwIfCancelled(token);
  // Deferred notifications need the original states after the join.
  std::vector<DocumentState> entries;
  if (beforePublish && !_documentPhaseListeners.empty()) {
    entries.reserve(work.size());
    for (const Document* d : work) entries.push_back(d->state.load());
  }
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
        wakeDocumentWaiters(d);
        break;
      }
      d.state = step.state;
      wakeDocumentWaiters(d);
      if (!beforePublish) notifyDocumentPhase(d, step.state, token);
    }
  };
  std::exception_ptr failure;
  try {
    // The pool is a required slot: a container without it is refused at
    // registration, so no null check.
    _shared.taskScheduler->parallelFor(token, work, run);
  } catch (...) {
    if (!beforePublish) throw;
    failure = std::current_exception();
  }
  if (beforePublish) {
    // Published exports can invalidate old links even when this phase failed.
    bool published = true;
    try {
      (*beforePublish)();
    } catch (...) {
      published = false;
      failure = std::current_exception();
    }
    // Each document's states in order, up to the first that fails, as `run`
    // does.
    std::mutex failures;
    const auto tell = [&](std::size_t i) {
      for (const Step& step : steps) {
        if (entries[i] >= step.state || work[i]->state.load() < step.state)
          continue;
        try {
          notifyDocumentPhase(*work[i], step.state, token);
        } catch (...) {
          const std::scoped_lock lock(failures);
          if (failure == nullptr) failure = std::current_exception();
          return;
        }
      }
    };
    if (!entries.empty()) {
      const auto indices = std::views::iota(std::size_t{0}, work.size());
      // Unpublished, the write does not allow immediate reads yet: told on
      // this thread, whose reads run inline.
      if (published)
        _shared.taskScheduler->parallelFor(kNoCancel, indices, tell);
      else
        for (const std::size_t i : indices) tell(i);
    }
    if (failure != nullptr) std::rethrow_exception(failure);
  }
  throwIfCancelled(token);
  // Pending documents start at or below the first step. Each successive
  // step keeps only the documents that reached it.
  for (const Step& step : steps) {
    std::erase_if(
        work, [&](const Document* d) { return d->state.load() < step.state; });
    if (step.state == DocumentState::Validated)
      for (Document* d : all)
        if (d->buildFailed) {
          prepareBuild({&d, 1}, getBuildOptions(*d));
          tell_every(_documentPhaseListeners,
                     [&](DocumentPhaseListener& listener) {
                       listener.onDocumentBuildFailed(*d);
                     });
        }
    publishWorkspaceState(step.state);
    // After the state is published, on this thread: a listener that waits on
    // the state it is told about must not deadlock, and a cancelled phase, gone
    // by exception above, is never reported.
    notifyBuildPhase(work, step.state, token);
  }
}

void DefaultDocumentBuilder::notifyBuildPhase(
    std::span<Document* const> documents, DocumentState state,
    const CancellationToken& token) {
  tell_every(_phaseListeners, [&](BuildPhaseListener& listener) {
    listener.onBuildPhase(state, documents, token);
  });
}

bool DefaultDocumentBuilder::resultsAreIncomplete(
    const Document& document, const BuildOptions& options) const {
  const CoreServices* const language = document.language;
  if (language == nullptr) return false;
  return options.validation &&
         !findMissingValidationCategories(document, *language,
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
  tell_every(_updateListeners, [&](DocumentUpdateListener& listener) {
    listener.onUpdate(changed, deleted);
  });
}

void DefaultDocumentBuilder::notifyDocumentPhase(
    Document& document, DocumentState state, const CancellationToken& token) {
  tell_every(_documentPhaseListeners, [&](DocumentPhaseListener& listener) {
    try {
      listener.onDocumentPhase(document, state, token);
    } catch (const OperationCancelled&) {
      // The phase tests the token itself, once every listener has received.
    }
  });
}

void DefaultDocumentBuilder::addDocumentPhaseListener(
    DocumentPhaseListener& listener) {
  _documentPhaseListeners.push_back(&listener);
}

void DefaultDocumentBuilder::removeDocumentPhaseListener(
    DocumentPhaseListener& listener) {
  std::erase(_documentPhaseListeners, &listener);
}

void DefaultDocumentBuilder::addBuildPhaseListener(
    BuildPhaseListener& listener) {
  _phaseListeners.push_back(&listener);
}

void DefaultDocumentBuilder::removeBuildPhaseListener(
    BuildPhaseListener& listener) {
  std::erase(_phaseListeners, &listener);
}

void DefaultDocumentBuilder::addDocumentUpdateListener(
    DocumentUpdateListener& listener) {
  _updateListeners.push_back(&listener);
}

void DefaultDocumentBuilder::removeDocumentUpdateListener(
    DocumentUpdateListener& listener) {
  std::erase(_updateListeners, &listener);
}

BuildOptions DefaultDocumentBuilder::getBuildOptions(
    const Document& document) const {
  if (const auto at = _records.find(document.id);
      at != _records.end() && at->second.request)
    return *at->second.request;
  return document.language != nullptr
             ? updateBuildOptionsFor(*document.language)
             : _updateBuildOptions;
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
  runAttempt([&] {
    // A long series of targeted builds can touch the whole store.
    if (_changed.size() >= _shared.documents->size()) _reviewed.clear();
    if (_reviewed.empty()) _changed.clear();
    std::vector<std::string_view> uris;
    uris.reserve(documents.size());
    for (Document* d : documents) {
      uris.push_back(d->uri);
      if (d->buildFailed) resetDocument(*d, d->state.load());
      if (!_reviewed.empty() && d->state.load() < DocumentState::Validated)
        _changed.push_back(d->id);
    }

    // Only the resets made by subscribers join this explicit request.
    const auto first = _changed.size();
    emitUpdate(uris, {});
    prepareBuild(documents, options);
    std::vector<Document*> work(documents.begin(), documents.end());
    auto reset = std::span(_changed).subspan(first);
    std::ranges::sort(reset);
    for (const auto id : reset)
      if (auto d = _shared.documents->getDocument(id)) work.push_back(d.get());
    buildDocuments(std::move(work), token);
  });
}

void DefaultDocumentBuilder::buildDocuments(
    std::optional<std::vector<Document*>> requested,
    const CancellationToken& token) {
  Documents& store = *_shared.documents;
  std::vector<std::shared_ptr<Document>> held;
  IndexManager& index = *_shared.indexManager;
  const DocumentFactory& factory = *_shared.documentFactory;

  const auto indexed = index.indexedDocumentCount();
  auto work = requested ? std::move(*requested) : prepareUpdate(indexed);
  // Parallel phases schedule each document once, in request order.
  std::unordered_set<Document*> scheduled(work.size());
  std::erase_if(work, [&](Document* d) { return !scheduled.insert(d).second; });

  // A missing reference row outside the request may be an interrupted link.
  auto accounted = indexed;
  bool newContent = false;
  bool hasScopes = indexed != 0;
  for (const Document* d : work) {
    const auto state = d->state.load();
    if (state < DocumentState::IndexedReferences) ++accounted;
    if (state < DocumentState::IndexedContent) newContent = true;
    if (state >= DocumentState::ComputedScopes) hasScopes = true;
  }
  const bool complete = accounted == store.size();
  bool canRelink = true;
  if (!complete) {
    held = store.all();
    for (const auto& d : held) {
      const auto state = d->state.load();
      if (state < DocumentState::IndexedContent && !d->buildFailed &&
          !scheduled.contains(d.get()))
        canRelink = false;
      if (state >= DocumentState::ComputedScopes) hasScopes = true;
    }
  }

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
  // Drop unindexed resolutions before readers enter. New exports can
  // invalidate them even outside the requested documents.
  const auto unlink = [&](Document* d) {
    if (d->state.load() >= DocumentState::IndexedReferences) return;
    if (const CoreServices* language = d->language; language != nullptr) {
      language->linker->unlink(*d);
      lower(*d, DocumentState::ComputedScopes);
    }
  };
  if (newContent && !complete) {
    for (const auto& d : held) unlink(d.get());
  } else {
    for (Document* d : work) unlink(d);
  }

  if (changed.empty()) _shared.workspaceLock->allowImmediateReads();

  const auto publishContent = [&] {
    reconcile(index.affectedDocuments(changed), changed);
    _shared.workspaceLock->allowImmediateReads();
  };

  runPhase(work,
           {{DocumentState::Parsed,
             [&](Document& d, const CoreServices&,
                 const CancellationToken& phase) { factory.update(d, phase); }},
            {DocumentState::IndexedContent,
             [&](const Document& d, const CoreServices&,
                 const CancellationToken& phase) {
               index.updateContent(d, phase);
             }}},
           token,
           !changed.empty()
               ? std::optional<cursiv::FunctionRef<void()>>{publishContent}
               : std::nullopt);

  try {
    // A barrier before linking: every local scope is written before the first
    // link reads one, so a cross-document lookup never memoizes a false miss.
    runPhase(work,
             {{DocumentState::ComputedScopes,
               [](Document& d, const CoreServices& language,
                  const CancellationToken& phase) {
                 computeLocalScopes(d, language, phase);
               }}},
             token);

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
             token);
  } catch (...) {
    // Linked but not indexed is a state the document cannot keep: back to
    // `ComputedScopes`, so the next build relinks it. Its memo is dropped
    // there, before that build allows immediate reads.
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
           token);

  for (const Document* const d : work)
    if (const auto at = _records.find(d->id);
        at != _records.end() && at->second.request) {
      const auto last = at->second.request->validation
                            ? DocumentState::Validated
                            : DocumentState::IndexedReferences;
      at->second.completed = d->buildFailed || d->state.load() >= last;
      if (!at->second.completed) _reviewed.clear();
    }
}

void DefaultDocumentBuilder::update(std::span<const std::string_view> changed,
                                    std::span<const std::string_view> deleted,
                                    const CancellationToken& token) {
  runAttempt([&] {
    applyUpdate(changed, deleted);
    throwIfCancelled(token);
    buildDocuments(std::nullopt, token);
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

  // A deleted folder is every document under it, the same way.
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

  // Broken references first, even with an empty moved set: this is the whole
  // repair path for a reference broken by a symbol that has since appeared
  // somewhere else.
  letGoOf(moved, true);

  std::exception_ptr failure;
  for (const auto& d : resets)
    keep_first_failure(failure, [&] {
      resetDocument(*d, DocumentState::Changed, Reset::Batch);
    });

  // A tree that survived a refused reset may still point into the batch.
  // Release those links before notifying anyone or changing the store.
  const bool incomplete = failure != nullptr;
  if (incomplete)
    for (const auto& d : resets)
      if (d->state.load() >= DocumentState::ComputedScopes)
        keep_first_failure(failure, [&] {
          resetDocument(*d, DocumentState::ComputedScopes, Reset::Batch);
        });
  for (const auto& d : resets) {
    const auto state = d->state.load();
    if (state == DocumentState::Changed ||
        state == DocumentState::ComputedScopes)
      keep_first_failure(failure, [&] { notifyReset(*d, state); });
  }
  if (incomplete) std::rethrow_exception(failure);
  for (const std::string_view uri : deletedUris)
    keep_first_failure(failure, [&] { cleanUpDeleted(uri); });

  // Install new documents at `Changed`. As in the initial scan, a custom
  // filter can admit files that no language claims.
  const DocumentFactory& factory = *_shared.documentFactory;
  std::size_t installed = 0;
  for (const std::string_view uri : changedUris)
    keep_first_failure(failure, [&] {
      if (!store.hasDocument(uri)) {
        try {
          auto d =
              factory.create(TextDocument::create(std::string(uri), {}, 0, {}));
          store.addDocument(d);
          _changed.push_back(d->id);
        } catch (const ServiceRegistryError&) {
          return;
        }
      }
      changedUris[installed++] = uri;
    });
  changedUris.resize(installed);

  // Report the changes visible in the store even if a listener failed.
  keep_first_failure(failure, [&] { emitUpdate(changedUris, deletedUris); });
  if (failure) std::rethrow_exception(failure);
}

bool DefaultDocumentBuilder::validationIsLanguageWide() const noexcept {
  return typeid(*this) == typeid(DefaultDocumentBuilder);
}

std::vector<Document*> DefaultDocumentBuilder::prepareUpdate(
    std::size_t indexed) {
  struct Request {
    BuildOptions options;
    std::vector<Document*> documents;
  };
  std::unordered_map<const CoreServices*, Request> asked;
  const bool languageWide = validationIsLanguageWide();
  if (!languageWide) _reviewed.clear();
  bool complete = !_reviewed.empty();
  const auto requestFor = [&](const CoreServices* language) -> Request& {
    auto [at, fresh] = asked.try_emplace(language);
    if (!fresh) return at->second;
    auto& options = at->second.options;
    options = language ? updateBuildOptionsFor(*language) : _updateBuildOptions;
    if (!languageWide) return at->second;

    auto wanted = options.validationCategories;
    if (!options.validation)
      wanted.clear();
    else if (language && wanted.empty()) {
      const auto categories = language->validationRegistry->categories();
      wanted.push_back(&kBuiltIn);
      wanted.insert(wanted.end(), categories.begin(), categories.end());
    }
    auto& previous = _reviewed[language];
    if (wanted != previous) {
      previous = std::move(wanted);
      complete = false;
    }
    return at->second;
  };
  // Only the current registry can vouch for a language's lifetime.
  for (const auto* language : _shared.serviceRegistry->all())
    if (_reviewed.contains(language)) requestFor(language);
  if (std::erase_if(_reviewed, [&](const auto& item) {
        return item.first && !asked.contains(item.first);
      }))
    complete = false;

  std::vector<Document*> work;
  bool interrupted = false;
  const auto consider = [&](Document& d) {
    if (const auto at = _records.find(d.id);
        at != _records.end() && at->second.request) {
      if (!at->second.completed) {
        interrupted = true;
        work.push_back(&d);
        return;
      }
      if (d.buildFailed) return;
    }
    auto& request = requestFor(d.language);
    if (d.state.load() < DocumentState::Validated ||
        resultsAreIncomplete(d, request.options)) {
      work.push_back(&d);
      request.documents.push_back(&d);
    }
  };

  if (complete) {
    std::ranges::sort(_changed);
    _changed.erase(std::ranges::unique(_changed).begin(), _changed.end());
    complete = indexed_except(*_shared.documents, indexed, _changed);
  }
  if (complete) {
    for (const auto id : _changed)
      if (auto d = _shared.documents->getDocument(id)) consider(*d);
  } else {
    _shared.documents->visit([&](const auto& d) { consider(*d); });
  }

  _changed.clear();
  // The next update checks the categories omitted by a resumed request.
  if (interrupted) _reviewed.clear();
  for (const auto& [language, request] : asked)
    prepareBuild(request.documents, request.options);
  return work;
}

void DefaultDocumentBuilder::refuseResetDuringReads() const {
  if (_shared.workspaceLock->immediateReadsAllowed())
    throw std::logic_error(
        "cursiv: a document is reset before its write allows immediate "
        "reads: one build per write, and no reset from a listener");
}

void DefaultDocumentBuilder::letGoOf(
    const std::unordered_set<DocumentId>& moved, bool repair) {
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
      resetDocument(*d, ComputedScopes, Reset::Relink);
    else if (!moved.empty() && d->state.load() < IndexedReferences) {
      // Unindexed resolutions have no dependency row to protect their targets.
      if (const CoreServices* language = d->language; language != nullptr) {
        language->linker->unlink(*d);
        lower(*d, ComputedScopes);
      }
    }
  });
}

void DefaultDocumentBuilder::resetToState(Document& document,
                                          DocumentState state) {
  // `Changed` destroys the tree: a resolved reference into it is a pointer, so
  // every document that read it lets go first.
  if (state == DocumentState::Changed &&
      document.state.load() != DocumentState::Changed)
    letGoOf({document.id}, false);
  resetDocument(document, state);
}

void DefaultDocumentBuilder::resetDocument(Document& document,
                                           DocumentState state, Reset reason) {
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
  if (document.state.load() > state || document.buildFailed)
    _changed.push_back(document.id);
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
              document.parseResult.references.get()) {
        references->linker.store(nullptr, std::memory_order_release);
        references->document.store(nullptr, std::memory_order_relaxed);
      }
      [[fallthrough]];
    case ComputedScopes:
      // Undoes `Linked` in a tree that stays, for any target below `Linked`:
      // any read can memoize a resolution, and resolutions go before the
      // descriptions they name.
      if (language != nullptr && state != Changed)
        language->linker->unlink(document);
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
  lower(document, state, reason != Reset::Batch);
}

void DefaultDocumentBuilder::lower(Document& document, DocumentState state,
                                   bool notify) {
  if (document.state.load() > state) document.state = state;
  if (notify) notifyReset(document, state);
}

void DefaultDocumentBuilder::notifyReset(const Document& document,
                                         DocumentState state) const {
  tell_every(_updateListeners, [&](DocumentUpdateListener& listener) {
    listener.onReset(document, state);
  });
}

void DefaultDocumentBuilder::computeLocalScopes(
    Document& document, const CoreServices& language,
    const CancellationToken& token) {
  document.localSymbols = detail::language_call("Computing local scopes", [&] {
    return language.scopeComputation->collectLocalSymbols(document, token);
  });
  bindReferences(document, language);
}

void DefaultDocumentBuilder::bindReferences(Document& document,
                                            const CoreServices& language) {
  // Makes the references readable from `ComputedScopes` on. The linker is
  // stored last, with release order: a reader that sees it sees the local
  // symbols.
  if (DocumentReferences* const references =
          document.parseResult.references.get()) {
    references->document.store(&document, std::memory_order_relaxed);
    references->linker.store(language.linker.get(), std::memory_order_release);
  }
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

// Runs only the categories the request still needs and appends their
// diagnostics to the published ones; the validator sorts the whole list.
void DefaultDocumentBuilder::validate(
    Document& document, const CoreServices& language,
    std::span<const ValidationCategory* const> categories,
    const CancellationToken& token) {
  const std::vector<const ValidationCategory*> missing =
      findMissingValidationCategories(document, language, categories);
  if (missing.empty()) return markAsCompleted(document, missing);

  // Reuse storage cleared by a reset. Published diagnostics stay visible
  // until the additional categories have completed.
  std::vector<Diagnostic> all;
  if (document.diagnostics.empty())
    all.swap(document.diagnostics);
  else
    all = document.diagnostics;
  detail::language_call("Validation", [&] {
    language.documentValidator->validateDocument(document, all, token,
                                                 {.categories = missing});
  });

  // Recorded before the diagnostics are published, which cannot fail: a
  // record that throws publishes nothing, and the next build runs the same
  // categories once, not twice.
  markAsCompleted(document, missing);
  document.diagnostics = std::move(all);
}

// One `build` or `update` call is one attempt. The workspace state drops
// first. A failure answers waiters with `BuildFailed`; a cancellation does
// not, as the write that supersedes it answers them.
void DefaultDocumentBuilder::runAttempt(cursiv::FunctionRef<void()> body) {
  const std::uint64_t attempt = beginAttempt();
  try {
    body();
  } catch (const OperationCancelled&) {
    _reviewed.clear();
    _changed.clear();
    throw;
  } catch (...) {
    _reviewed.clear();
    _changed.clear();
    publishFailure(attempt);
    throw;
  }
}

std::uint64_t DefaultDocumentBuilder::beginAttempt() {
  // Two builds never overlap: `build` runs under the workspace lock's
  // exclusivity, so `_buildAttempt` is monotone with nothing to arbitrate.
  const std::scoped_lock lock(_stateMutex);
  _currentState = DocumentState::Changed;
  return ++_buildAttempt;
}

void DefaultDocumentBuilder::wakeDocumentWaiters(
    const Document& document) const {
  if (_documentWaiters.load() == 0) return;
  {
    // Taken: a waiter between its test and its sleep holds it.
    const std::scoped_lock lock(_stateMutex);
    if (std::ranges::find(_awaited, document.id) == _awaited.end()) return;
  }
  _stateCv.notify_all();
}

void DefaultDocumentBuilder::publishWorkspaceState(DocumentState state) {
  {
    const std::scoped_lock lock(_stateMutex);
    _currentState = state;
    ++_published[static_cast<std::size_t>(state)];
  }
  _stateCv.notify_all();
}

// A build failure is signalled, not carried: the exception is rethrown to
// `build`'s caller, and a waiter only learns the state will not come. Attempts
// start at one and `_failedAttempt` at zero, so the rank is the flag.
void DefaultDocumentBuilder::publishFailure(std::uint64_t attempt) {
  {
    const std::scoped_lock lock(_stateMutex);
    _failedAttempt = attempt;
  }
  _stateCv.notify_all();
}

WaitOutcome DefaultDocumentBuilder::waitUntil(
    DocumentState state, const CancellationToken& token) const {
  const auto index = static_cast<std::size_t>(state);
  std::unique_lock lock(_stateMutex);
  if (token.stop_requested()) return WaitOutcome::Cancelled;
  if (_currentState >= state) return WaitOutcome::Reached;
  const std::uint64_t attempt = _buildAttempt;
  const std::uint64_t published = _published[index];
  const bool signalled = _stateCv.wait(lock, token, [&]() {
    return _currentState >= state || _published[index] != published ||
           failedSince(attempt);
  });
  if (!signalled) return WaitOutcome::Cancelled;
  if (_currentState >= state || _published[index] != published)
    return WaitOutcome::Reached;
  return WaitOutcome::BuildFailed;
}

// A per-document wait ends with the next build that finishes or fails. It is
// `Unreachable` when the workspace passes the state while the document of the
// id lags. A cancelled build ends none.
WaitOutcome DefaultDocumentBuilder::waitUntil(
    DocumentState state, DocumentId id, const CancellationToken& token) const {
  std::shared_ptr<Document> document;
  for (;;) {
    // The store is read under the workspace lock, never from the predicate,
    // and read again before an `Unreachable` answer, for a new document that
    // took the id; the handle keeps the awaited document alive.
    std::shared_ptr<Document> holder;
    if (!_shared.workspaceLock->read(
            [&] { holder = _shared.documents->getDocument(id); }, token,
            WorkspaceLock::ReadPriority::Immediate))
      return WaitOutcome::Cancelled;
    if (holder == nullptr || holder == document)
      return WaitOutcome::Unreachable;
    document = std::move(holder);

    std::unique_lock lock(_stateMutex);
    // Cancellation comes first: a cancelled caller has no answer to receive,
    // ready or not.
    if (token.stop_requested()) return WaitOutcome::Cancelled;
    // Counted before the first test of the predicate: a worker that reads no
    // waiter has stored its state before this count, and the test sees it.
    _awaited.push_back(id);
    _documentWaiters.fetch_add(1);
    // Left with the lock held: the wait takes it back before returning.
    struct Leave {
      std::vector<DocumentId>& awaited;
      std::atomic<std::uint32_t>& count;
      DocumentId id;
      ~Leave() {
        *std::ranges::find(awaited, id) = awaited.back();
        awaited.pop_back();
        count.fetch_sub(1);
      }
    } leave{_awaited, _documentWaiters, id};
    const std::uint64_t attempt = _buildAttempt;
    WaitOutcome outcome = WaitOutcome::Cancelled;
    const auto evaluate = [&]() {
      if (document->state.load() >= state) {
        outcome = WaitOutcome::Reached;
        return true;
      }
      if (document->buildFailed || failedSince(attempt)) {
        outcome = WaitOutcome::BuildFailed;
        return true;
      }
      if (_currentState >= state) {
        outcome = WaitOutcome::Unreachable;
        return true;
      }
      return false;
    };
    if (!_stateCv.wait(lock, token, evaluate)) return WaitOutcome::Cancelled;
    if (outcome != WaitOutcome::Unreachable) return outcome;
  }
}

DocumentState DefaultDocumentBuilder::currentState() const noexcept {
  return _currentState.load();
}

}  // namespace cursiv
