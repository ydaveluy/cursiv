#include "cursiv/runtime/LanguageServerMain.hpp"

#include <lsp/types.h>

#include <charconv>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include "cursiv/McpServer.hpp"
#include "cursiv/McpService.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/mcp/LspMcpService.hpp"
#include "cursiv/runtime/LanguageServerRuntime.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/utils/Utf8Path.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/LocalFileSystemProvider.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"

namespace cursiv::detail {

namespace {

// `FILE:LINE:CHARACTER`, LSP's own zero-based numbering.
struct CompletionQuery {
  std::string path;
  unsigned line = 0;
  unsigned character = 0;
};

// Writes `text` whole: unlike `fputs`, it keeps a NUL byte.
void put(std::string_view text, std::FILE* out) {
  std::fwrite(text.data(), 1, text.size(), out);
}

std::optional<CompletionQuery> parse_complete_at(std::string_view spec) {
  const std::size_t c = spec.rfind(':');
  if (c == std::string_view::npos || c == 0) return std::nullopt;
  const std::size_t l = spec.rfind(':', c - 1);
  if (l == std::string_view::npos || l == 0) return std::nullopt;
  CompletionQuery query;
  query.path = std::string(spec.substr(0, l));
  const auto number = [](std::string_view t, unsigned& out) {
    if (t.empty()) return false;
    const auto [end, error] =
        std::from_chars(t.data(), t.data() + t.size(), out);
    return error == std::errc{} && end == t.data() + t.size();
  };
  if (!number(spec.substr(l + 1, c - l - 1), query.line)) return std::nullopt;
  if (!number(spec.substr(c + 1), query.character)) return std::nullopt;
  return query;
}

// Drives content assist by hand through an editor's container: a folder is
// scanned for the index, the one given or else the file's own.
int run_completion(const CompletionQuery& query,
                   std::optional<std::string_view> folderPath,
                   SharedLspServices& shared) {
  const std::filesystem::path file =
      std::filesystem::absolute(std::filesystem::path(query.path));
  const std::filesystem::path folder =
      folderPath.has_value()
          ? std::filesystem::absolute(std::filesystem::path(*folderPath))
          : file.parent_path();
  const std::vector<WorkspaceFolder> folders{
      {pathToFileUri(detail::utf8_text(folder.u8string())), {}}};
  shared.workspaceManager->initializeWorkspace(folders, kNoCancel);

  const std::string uri = pathToFileUri(detail::utf8_text(file.u8string()));
  const std::shared_ptr<Document> document = shared.documents->getDocument(uri);
  if (document == nullptr) {
    put("no such document in the workspace: " + uri + '\n', stderr);
    return 1;
  }
  const auto* services = dynamic_cast<const LspServices*>(document->language);
  const CompletionProvider* const provider =
      services == nullptr ? nullptr : services->completionProvider.get();
  if (provider == nullptr) {
    std::fputs("this language installs no completion provider\n", stderr);
    return 1;
  }

  lsp::CompletionParams params;
  params.textDocument.uri = lsp::Uri::parse(uri);
  params.position.line = query.line;
  params.position.character = query.character;
  const lsp::CompletionList list =
      provider->getCompletion(*document, params, cursiv::kNoCancel);
  std::string out = file.filename().string() + ':' +
                    std::to_string(query.line) + ':' +
                    std::to_string(query.character) + "  " +
                    std::to_string(list.items.size()) + " item(s)" +
                    (list.isIncomplete ? " (incomplete)" : "") + '\n';
  for (const lsp::CompletionItem& item : list.items) {
    out += "  " + item.label;
    if (item.detail.has_value()) out += "  [" + *item.detail + ']';
    if (item.documentation.has_value())
      if (const auto* markup =
              std::get_if<lsp::MarkupContent>(&*item.documentation))
        out += "  -- " + markup->value;
    out += '\n';
  }
  put(out, stdout);
  return 0;
}

// The MCP session over stdio: one JSON message per line in, one per
// answer out. Saved files only -- the workspace is scanned from the
// folder, with no editor buffer involved.
int run_mcp(std::string_view folderPath, SharedLspServices& shared) {
  const McpService* const service = shared.mcpService.get();
  if (service == nullptr) {
    std::fputs("no MCP service is installed\n", stderr);
    return 1;
  }
  const std::filesystem::path folder =
      std::filesystem::absolute(std::filesystem::path(folderPath));
  const std::vector<WorkspaceFolder> folders{
      {pathToFileUri(detail::utf8_text(folder.u8string())), {}}};
  shared.workspaceManager->initializeWorkspace(folders, kNoCancel);
  const std::unique_ptr<const McpServer> server = service->createServer();
  if (!server->serveStdio(stdin, stdout)) {
    std::fputs("cannot write the MCP answer\n", stderr);
    return 1;
  }
  // Only the end of the input ends cleanly.
  if (std::ferror(stdin) != 0 || std::feof(stdin) == 0) {
    std::fputs("cannot read the MCP input\n", stderr);
    return 1;
  }
  return 0;
}

}  // namespace

int run_language_server_main_on(
    int argc, char** argv, std::string_view serverName,
    const std::function<void(SharedLspServices&)>& registerLanguageServices,
    SharedLspServices& sharedServices) {
  // A language server reads the disk, and says so: without this, the shared
  // default would be the empty provider.
  if (sharedServices.fileSystemProvider == nullptr)
    sharedServices.fileSystemProvider =
        std::make_unique<LocalFileSystemProvider>();
  installDefaultSharedLspServices(sharedServices);
  try {
    if (registerLanguageServices) registerLanguageServices(sharedServices);
  } catch (const std::exception& error) {
    put(std::string(serverName) + ": " + error.what() + '\n', stderr);
    return 1;
  }
  if (sharedServices.mcpService == nullptr)
    sharedServices.mcpService = std::make_unique<LspMcpService>(
        sharedServices, McpServiceOptions{std::string(serverName), "0.1.0"});

  bool mcp = false;
  std::optional<std::string_view> folder;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--mcp")
      mcp = true;
    else if (arg == "--folder" && i + 1 < argc)
      folder = argv[++i];
    else if (arg.starts_with("--folder="))
      folder = arg.substr(9);
  }
  if (mcp) return run_mcp(folder.value_or("."), sharedServices);

  constexpr std::string_view kFlag = "--complete-at";
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    std::string_view spec;
    if (arg == kFlag && i + 1 < argc)
      spec = argv[++i];
    else if (arg.starts_with(kFlag) && arg.size() > kFlag.size() &&
             arg[kFlag.size()] == '=')
      spec = arg.substr(kFlag.size() + 1);
    else
      continue;
    const std::optional<CompletionQuery> query = parse_complete_at(spec);
    if (!query.has_value()) {
      put(std::string(serverName) + ' ' + std::string(kFlag) +
              " FILE:LINE:CHARACTER   (line and character are 0-based)\n",
          stderr);
      return 2;
    }
    return run_completion(*query, folder, sharedServices);
  }
  return run_language_server_stdio(sharedServices);
}

}  // namespace cursiv::detail
