#include "cursiv/runtime/LanguageServerMain.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/protocol/Types.hpp"

#if !defined(__wasi__)
#include <csignal>
#endif

#include "cursiv/McpServer.hpp"
#include "cursiv/McpService.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/mcp/LspMcpService.hpp"
#include "cursiv/rpc/ByteStream.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/runtime/LanguageServerRuntime.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/utils/Utf8Path.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/LocalFileSystemProvider.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"

namespace cursiv::detail {

namespace {

// The files of the workspace's languages in `folder`, sorted. A folder that
// cannot be read is an error here, where the scan only reports it.
std::vector<std::string> files_in(const SharedLspServices& shared,
                                  const std::string& folder) {
  std::vector<std::string> files =
      shared.workspaceManager->searchFolder(folder, kNoCancel);
  if (files.empty()) (void)shared.fileSystemProvider->readDirectory(folder);
  std::ranges::sort(files);
  return files;
}

// Tells the server what changed in `folder` since `known` was listed, as an
// editor's file watcher would.
void follow_disk(const SharedLspServices& shared, const std::string& folder,
                 std::vector<std::string>& known) {
  std::vector<std::string> files = files_in(shared, folder);
  std::vector<std::string> gone;
  std::ranges::set_difference(known, files, std::back_inserter(gone));
  // What became of each file, read on the pool as the scan reads them.
  std::vector<std::optional<lsp::FileChangeType>> now(files.size());
  shared.taskScheduler->parallelFor(
      kNoCancel, std::views::iota(std::size_t{0}, files.size()),
      [&](std::size_t i) {
        const std::string& uri = files[i];
        const std::shared_ptr<Document> held =
            shared.documents->getDocument(uri);
        // A language may scan only a part of the folder.
        if (held == nullptr &&
            !shared.workspaceManager->isIncluded({true, false, uri}))
          return;
        try {
          const std::string text = shared.fileSystemProvider->readFile(uri);
          if (held == nullptr)
            now[i] = lsp::FileChangeType::Created;
          else if (text != held->textDocument().getText())
            now[i] = lsp::FileChangeType::Changed;
        } catch (const FileSystemError&) {  // NOLINT(bugprone-empty-catch)
          // A file that cannot be read changes nothing.
        }
      });
  lsp::DidChangeWatchedFilesParams changed;
  for (const std::string& uri : gone)
    changed.changes.push_back({uri, lsp::FileChangeType::Deleted});
  for (std::size_t i = 0; i < files.size(); ++i)
    if (now[i].has_value()) changed.changes.push_back({files[i], *now[i]});
  known = std::move(files);
  if (!changed.changes.empty())
    shared.languageServer->didChangeWatchedFiles(changed);
}

// The MCP session over stdio: one JSON message per line in, one per answer out.
// The workspace is the saved files of the folder, as they are at each call.
int run_mcp(std::string_view folderPath, SharedLspServices& shared,
            StdioStream& stream) {
  const std::filesystem::path folder =
      std::filesystem::absolute(std::filesystem::path(folderPath));
  const std::vector<WorkspaceFolder> folders{
      {pathToFileUri(detail::utf8_text(folder.u8string())), {}}};
  std::vector<std::string> known = files_in(shared, folders.front().uri);
  // No one is typing: the slow checks run too, as `validate` runs them.
  shared.workspaceManager->initialBuildOptions().validationCategories.clear();
  shared.documentBuilder->updateBuildOptions().validationCategories.clear();
  shared.workspaceManager->initializeWorkspace(folders, kNoCancel);
  const std::unique_ptr<McpServer> server = shared.mcpService->createServer();
  if (server->serve(stream,
                    [&] { follow_disk(shared, folders.front().uri, known); }))
    return 0;
  std::fputs("cannot write the MCP answer\n", stderr);
  return 1;
}

}  // namespace

int run_language_server_main_on(
    int argc, char** argv, std::string_view serverName,
    const std::function<void(SharedLspServices&)>& registerLanguageServices,
    SharedLspServices& sharedServices) {
#if defined(SIGPIPE)
  // Writing to a pipe the client closed, its log for instance, only fails.
  (void)std::signal(SIGPIPE, SIG_IGN);
#endif
  // A language server reads the disk, and says so: without this, the shared
  // default would be the empty provider.
  if (sharedServices.fileSystemProvider == nullptr)
    sharedServices.fileSystemProvider =
        std::make_unique<LocalFileSystemProvider>();
  installDefaultSharedLspServices(sharedServices);
  try {
    StdioStream stream;
    if (registerLanguageServices) registerLanguageServices(sharedServices);
    if (sharedServices.mcpService == nullptr)
      sharedServices.mcpService = std::make_unique<LspMcpService>(
          sharedServices, McpServiceOptions{std::string(serverName), "0.1.0"});

    bool mcp = false;
    const char* unknown = nullptr;
    std::string_view folder = ".";
    for (int i = 1; i < argc; ++i) {
      const std::string_view arg = argv[i];
      if (arg == "--mcp")
        mcp = true;
      else if (arg == "--folder" && i + 1 < argc)
        folder = argv[++i];
      else if (arg.starts_with("--folder="))
        folder = arg.substr(9);
      else
        unknown = argv[i];
    }
    // An editor adds arguments of its own to the server it starts.
    if (mcp && unknown != nullptr)
      throw std::invalid_argument(std::string("unknown argument '") + unknown +
                                  "', expected --mcp [--folder <dir>]");
    if (mcp) return run_mcp(folder, sharedServices, stream);
    return startLanguageServer(sharedServices, stream);
  } catch (const std::exception& error) {
    std::fputs((std::string(serverName) + ": " + error.what() + '\n').c_str(),
               stderr);
    return 1;
  }
}

}  // namespace cursiv::detail
