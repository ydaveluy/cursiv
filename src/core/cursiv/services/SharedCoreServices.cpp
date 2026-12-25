#include "cursiv/services/SharedCoreServices.hpp"

#include <memory>
#include <string_view>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/observability/StderrObservabilitySink.hpp"
#include "cursiv/services/DefaultServiceRegistry.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/DefaultIndexManager.hpp"
#include "cursiv/workspace/DefaultWorkspaceLock.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"
#include "cursiv/workspace/EmptyFileSystemProvider.hpp"

namespace cursiv {

SharedCoreServices::SharedCoreServices() noexcept = default;
SharedCoreServices::~SharedCoreServices() noexcept = default;

std::string_view SharedCoreServices::firstMissingService() const {
  if (observabilitySink == nullptr) return "observabilitySink";
  if (taskScheduler == nullptr) return "taskScheduler";
  if (documents == nullptr) return "documents";
  if (documentFactory == nullptr) return "documentFactory";
  if (indexManager == nullptr) return "indexManager";
  if (documentBuilder == nullptr) return "documentBuilder";
  if (serviceRegistry == nullptr) return "serviceRegistry";
  if (fileSystemProvider == nullptr) return "fileSystemProvider";
  if (workspaceLock == nullptr) return "workspaceLock";
  if (workspaceManager == nullptr) return "workspaceManager";
  return {};
}

void installDefaultSharedCoreServices(SharedCoreServices& shared) {
  if (shared.documents == nullptr)
    shared.documents = std::make_unique<DefaultDocuments>(shared);
  if (shared.serviceRegistry == nullptr)
    shared.serviceRegistry = std::make_unique<DefaultServiceRegistry>(shared);
  if (shared.documentFactory == nullptr)
    shared.documentFactory = std::make_unique<DefaultDocumentFactory>(shared);
  if (shared.taskScheduler == nullptr)
    shared.taskScheduler = std::make_unique<TaskScheduler>();
  if (shared.indexManager == nullptr)
    shared.indexManager = std::make_unique<DefaultIndexManager>(shared);
  if (shared.documentBuilder == nullptr)
    shared.documentBuilder = std::make_unique<DefaultDocumentBuilder>(shared);
  // The default is the empty provider: a host reads the disk only by
  // installing the local one.
  if (shared.fileSystemProvider == nullptr)
    shared.fileSystemProvider = std::make_unique<EmptyFileSystemProvider>();
  if (shared.workspaceLock == nullptr)
    shared.workspaceLock = std::make_unique<DefaultWorkspaceLock>(shared);
  if (shared.workspaceManager == nullptr)
    shared.workspaceManager = std::make_unique<DefaultWorkspaceManager>(shared);
  // stderr and not stdout: stdout is the protocol's.
  if (shared.observabilitySink == nullptr)
    shared.observabilitySink = std::make_unique<StderrObservabilitySink>();
}

}  // namespace cursiv
