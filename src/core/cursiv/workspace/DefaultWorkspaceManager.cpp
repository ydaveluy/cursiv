#include "cursiv/workspace/DefaultWorkspaceManager.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <memory>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"

namespace cursiv {

DefaultWorkspaceManager::~DefaultWorkspaceManager() noexcept = default;

void DefaultWorkspaceManager::loadAdditionalDocuments(
    std::span<const WorkspaceFolder>,
    cursiv::FunctionRef<void(std::string_view, std::string)>) {
  // no additional document by default: a language adds its library here
}

bool DefaultWorkspaceManager::shouldIncludeEntry(
    const FileSystemNode& entry) const {
  const std::string name = uriFileName(entry.uri);
  // Hidden entries are out.
  if (name.empty() || name.front() == '.') return false;
  // So are directories that hold no source of their own: scanning them can
  // make opening a workspace hang.
  if (entry.isDirectory) return name != "node_modules" && name != "out";
  // A file is in exactly when the build could route it.
  if (!entry.isFile) return false;
  return shared.serviceRegistry->hasServices(entry.uri);
}

bool DefaultWorkspaceManager::isIncluded(const FileSystemNode& entry) const {
  // Held by a workspace folder or by its root: an entry inside a folder but
  // outside its root is one the scan never reaches.
  bool held = false;
  for (const WorkspaceFolder& folder : workspaceFolders()) {
    const std::string root = getRootFolder(folder);
    const bool inRoot = containsUri(root, entry.uri);
    if (!inRoot && !containsUri(folder.uri, entry.uri)) continue;
    held = true;
    if (!inRoot) continue;
    // Walk canonical path segments. The scan enters the root unconditionally.
    FileSystemNode step{entry.isFile, entry.isDirectory,
                        normalizeUri(entry.uri)};
    for (;;) {
      if (step.uri.empty() || containsUri(step.uri, root)) return true;
      if (!shouldIncludeEntry(step)) break;
      step.isFile = false;
      step.isDirectory = true;
      while (step.uri.ends_with('/')) step.uri.pop_back();
      const auto slash = step.uri.rfind('/');
      step.uri.resize(slash == std::string::npos ? 0 : slash);
    }
  }
  return !held && shouldIncludeEntry(entry);
}

std::string DefaultWorkspaceManager::getRootFolder(
    const WorkspaceFolder& folder) const {
  return normalizeUri(folder.uri);
}

std::vector<std::string> DefaultWorkspaceManager::searchFolder(
    std::string_view folderUri, const CancellationToken& cancelToken) const {
  const FileSystemProvider& files = *shared.fileSystemProvider;
  std::vector<std::string> kept;
  // One level of folders at a time, listed on the pool and joined in order.
  std::vector folders{std::string(folderUri)};
  while (!folders.empty()) {
    std::vector<std::vector<FileSystemNode>> listed(folders.size());
    shared.taskScheduler->parallelFor(
        cancelToken, std::views::iota(std::size_t{0}, folders.size()),
        [&](std::size_t i) {
          const std::string& folder = folders[i];
          std::vector<FileSystemNode>& entries = listed[i];
          try {
            entries = files.readDirectory(folder);
          } catch (const FileSystemError& failure) {
            // One folder that cannot be listed must not hide the others. A
            // folder an update saw change is no root.
            const bool root = std::ranges::any_of(
                workspaceFolders(), [&](const WorkspaceFolder& open) {
                  return containsUri(folder, getRootFolder(open));
                });
            if (root &&
                shared.readErrors == SharedCoreServices::ReadErrors::Throw)
              throw;
            shared.observabilitySink->publish(
                {.severity = root ? ObservationSeverity::Error
                                  : ObservationSeverity::Warning,
                 .code = root ? ObservationCode::WorkspaceBootstrapFailed
                              : ObservationCode::WorkspaceDirectoryReadFailed,
                 .message = failure.what(),
                 .uri = folder,
                 .languageId = {}});
          }
          std::erase_if(entries, [&](const FileSystemNode& entry) {
            throwIfCancelled(cancelToken);
            return !shouldIncludeEntry(entry);
          });
        });
    folders.clear();
    for (std::vector<FileSystemNode>& entries : listed)
      for (FileSystemNode& entry : entries)
        if (entry.isDirectory)
          folders.push_back(std::move(entry.uri));
        else if (entry.isFile)
          kept.push_back(std::move(entry.uri));
  }
  return kept;
}

void DefaultWorkspaceManager::initializeWorkspace(
    std::span<const WorkspaceFolder> folders,
    const CancellationToken& cancelToken) {
  Documents& store = *shared.documents;
  const DocumentFactory& factory = *shared.documentFactory;
  const bool first = !isReady();

  // The closed documents of the folders no longer given and of their roots:
  // the scan takes back those it finds again.
  std::set<std::string> gone;
  for (const WorkspaceFolder& former : _folders) {
    if (std::ranges::any_of(folders, [&](const WorkspaceFolder& folder) {
          return equalsUri(folder.uri, former.uri);
        }))
      continue;
    for (const std::string& place : {former.uri, getRootFolder(former)})
      for (const auto& document : store.getDocuments(place))
        if (!document->isOpen) gone.insert(document->uri);
  }

  // A document already in the store stays, and is not replaced: what is there
  // is newer than the disk it came from.
  const auto add = [&](std::string_view uri, std::string text) {
    if (const auto held = store.getDocument(uri))
      gone.erase(held->uri);
    else
      store.addDocument(factory.fromString(std::move(text), uri, kNoCancel));
  };

  std::exception_ptr failure;
  try {
    _folders.assign(folders.begin(), folders.end());

    // (1) The additional documents, first and always.
    loadAdditionalDocuments(folders, add);

    // (2) Load on the pool and add in scan order. Cancellation applies to
    // the build below.
    for (const WorkspaceFolder& folder : folders) {
      const std::vector<std::string> uris =
          searchFolder(getRootFolder(folder), kNoCancel);
      std::vector<std::size_t> unheld;
      for (std::size_t i = 0; i < uris.size(); ++i)
        if (store.getDocument(uris[i]) == nullptr) unheld.push_back(i);
      std::vector<std::shared_ptr<Document>> loaded(uris.size());
      std::vector<std::exception_ptr> failures(uris.size());
      shared.taskScheduler->parallelFor(kNoCancel, unheld, [&](std::size_t i) {
        try {
          loaded[i] = factory.fromUri(uris[i], kNoCancel);
        } catch (...) {
          failures[i] = std::current_exception();
        }
      });
      for (std::size_t i = 0; i < uris.size(); ++i) {
        const std::string& uri = uris[i];
        if (const auto held = store.getDocument(uri)) {
          gone.erase(held->uri);
          continue;
        }
        try {
          if (failures[i] != nullptr) std::rethrow_exception(failures[i]);
          store.addDocument(std::move(loaded[i]));
        } catch (const FileSystemError&) {
          if (shared.readErrors == SharedCoreServices::ReadErrors::Throw) throw;
          shared.observabilitySink->publish(
              {.severity = ObservationSeverity::Warning,
               .code = ObservationCode::WorkspaceDocumentReadFailed,
               .message = "failure to read a workspace document",
               .uri = uri,
               .languageId = {}});
        } catch (const ServiceRegistryError&) {
          // no language claims this file: skip it
        }
      }
    }
  } catch (...) {
    failure = std::current_exception();
  }
  markReady();

  // (3) One build over the whole store, after a failed scan too: a document
  // already there and still broken links against what just arrived, and every
  // waiter is answered. A later scan builds as an update does, from the texts
  // just loaded. The scan's own failure is rethrown last.
  try {
    if (first) {
      const std::vector<std::shared_ptr<Document>> held = store.all();
      std::vector<Document*> all;
      all.reserve(held.size());
      for (const std::shared_ptr<Document>& document : held) {
        if (document->state.load() >= DocumentState::IndexedReferences &&
            document->hasLinkingErrors())
          shared.documentBuilder->resetToState(*document,
                                               DocumentState::ComputedScopes);
        all.push_back(document.get());
      }
      shared.documentBuilder->build(all, cancelToken, _initialBuildOptions);
    } else {
      const std::vector<std::string_view> deleted(gone.begin(), gone.end());
      shared.documentBuilder->update({}, deleted, cancelToken);
    }
  } catch (...) {
    if (failure == nullptr) throw;
  }
  if (failure != nullptr) std::rethrow_exception(failure);
}

}  // namespace cursiv
