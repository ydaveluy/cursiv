#pragma once

#include <atomic>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/services/DefaultSharedCoreService.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"

// The scan: the additional documents, then the folders, then one build.
// Services are looked up through `shared` at each call. The hook
// `loadAdditionalDocuments` adds documents with no folder.

namespace cursiv {

class DefaultWorkspaceManager : public WorkspaceManager,
                                protected DefaultSharedCoreService {
 public:
  using DefaultSharedCoreService::DefaultSharedCoreService;
  ~DefaultWorkspaceManager() noexcept override;

  void initializeWorkspace(std::span<const WorkspaceFolder> folders,
                           const CancellationToken& cancelToken) override;

  [[nodiscard]] std::span<const WorkspaceFolder> workspaceFolders()
      const noexcept override {
    return _folders;
  }
  [[nodiscard]] bool isReady() const noexcept override {
    return _ready.load(std::memory_order_acquire);
  }

  // The default policy: hidden entries and the usual build directories out, a
  // file in when the registry claims it. The registry is also the build's
  // routing key, so a file the scan keeps is exactly one the build will route.
  [[nodiscard]] bool shouldIncludeEntry(
      const FileSystemNode& entry) const override;

  // Walks up from the entry to each root holding it, asking
  // `shouldIncludeEntry` of every folder met, as the scan would going down.
  [[nodiscard]] bool isIncluded(const FileSystemNode& entry) const override;

  // Lists the folders on the pool. `shared.readErrors` says what an unreadable
  // root does.
  [[nodiscard]] std::vector<std::string> searchFolder(
      std::string_view folderUri,
      const CancellationToken& cancelToken) const override;

  [[nodiscard]] BuildOptions& initialBuildOptions() noexcept override {
    return _initialBuildOptions;
  }
  [[nodiscard]] const BuildOptions& initialBuildOptions()
      const noexcept override {
    return _initialBuildOptions;
  }

 protected:
  // Says the documents are in the store, once the first scan ends, whatever it
  // met.
  void markReady() noexcept { _ready.store(true, std::memory_order_release); }

  // Documents not on disk, such as a builtin library. Runs
  // before any folder, so it wins over a file with the same URI, and runs even
  // with no folder.
  virtual void loadAdditionalDocuments(
      std::span<const WorkspaceFolder> folders,
      cursiv::FunctionRef<void(std::string_view uri, std::string text)> add);

  // Where a folder starts, asked from several threads at once. A language whose
  // sources live under a subdirectory returns it here and keeps the walk.
  [[nodiscard]] virtual std::string getRootFolder(
      const WorkspaceFolder& folder) const;

 private:
  BuildOptions _initialBuildOptions = detail::typing_build_options();
  std::vector<WorkspaceFolder> _folders;
  std::atomic<bool> _ready{false};
};

}  // namespace cursiv
