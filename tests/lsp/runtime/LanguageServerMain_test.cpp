// The server binary's `main`, driven with `--mcp`. It reads the process's own
// input and output, which WASI cannot redirect.

#include "cursiv/runtime/LanguageServerMain.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/McpServer.hpp"
#include "cursiv/mcp/LspMcpService.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "support/WorkspaceWorld.hpp"

namespace {

void register_workspace(cursiv::SharedLspServices& shared) {
  (void)support::add_workspace<cursiv::LspServices>(
      shared, [](cursiv::LspServices& language) {
        language.validationRegistry->registerAfterDocument(
            [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
               const cursiv::CancellationToken&) {
              accept.diagnostic(cursiv::TextRange{0, 0},
                                cursiv::DiagnosticSeverity::Warning,
                                "slow check");
            },
            &cursiv::kSlow);
      });
}

// A folder of two documents, one of them in a folder of its own.
[[nodiscard]] std::filesystem::path scratch() {
  const std::filesystem::path root =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv main # % lane";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "sub");
  std::ofstream(root / "a.ws") << "datatype Alpha\n";
  std::ofstream(root / "sub" / "b.ws") << "datatype Beta\n";
  return root;
}

// How many descriptors a program started now would hold, past the standard
// ones; none is counted on Windows.
[[nodiscard]] int inherited() {
  int count = 0;
#ifndef _WIN32
  for (int fd = 3; fd < 64; ++fd)
    if (const int flags = fcntl(fd, F_GETFD);
        flags != -1 && (flags & FD_CLOEXEC) == 0)
      ++count;
#endif
  return count;
}

// What the binary prints for one command line, reading `input`. A program the
// language starts never holds the client's end of the output.
[[nodiscard]] std::string ran(
    std::vector<std::string> args, int expectedStatus = 0,
    std::string_view input = {},
    const std::function<void(cursiv::SharedLspServices&)>& configure =
        &register_workspace) {
  std::vector<char*> argv;
  argv.push_back(const_cast<char*>("srv"));
  for (std::string& arg : args) argv.push_back(arg.data());
  std::fflush(stdout);
  const int saved = dup(fileno(stdout));
  std::FILE* const capture = std::tmpfile();
  dup2(fileno(capture), fileno(stdout));
  const int savedInput = dup(fileno(stdin));
  std::FILE* const typed = std::tmpfile();
  std::fwrite(input.data(), 1, input.size(), typed);
  std::rewind(typed);
  dup2(fileno(typed), fileno(stdin));
  cursiv::SharedLspServices shared;
  const int before = inherited();
  const int status = cursiv::detail::run_language_server_main_on(
      static_cast<int>(argv.size()), argv.data(), "srv",
      [&](cursiv::SharedLspServices& services) {
        CHECK(inherited() == before);
        configure(services);
      },
      shared);
  std::fflush(stdout);
  std::string printed;
  dup2(saved, fileno(stdout));
  close(saved);
  dup2(savedInput, fileno(stdin));
  close(savedInput);
  std::clearerr(stdin);
  std::fclose(typed);
  std::rewind(capture);
  for (int c; (c = std::getc(capture)) != EOF;)
    printed.push_back(static_cast<char>(c));
  std::fclose(capture);
  CHECK(status == expectedStatus);
  return printed;
}

// What `get-diagnostics` finds, after the handshake.
constexpr std::string_view kDiagnostics =
    R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":)"
    R"({"protocolVersion":"2025-06-18"}})"
    "\n"
    R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":)"
    R"({"name":"get-diagnostics","arguments":{}}})"
    "\n";

void the_folder_given_is_the_workspace_scanned() {
  const std::filesystem::path root = scratch();
  const std::string whole =
      ran({"--mcp", "--folder=" + root.string()}, 0, kDiagnostics);
  CHECK(whole.find("a.ws") != std::string::npos);
  CHECK(whole.find("b.ws") != std::string::npos);

  const std::string part =
      ran({"--mcp", "--folder", (root / "sub").string()}, 0, kDiagnostics);
  CHECK(part.find("a.ws") == std::string::npos);
  CHECK(part.find("b.ws") != std::string::npos);
}

// A folder that cannot be read ends the server at once: serving it would tell
// an assistant that nothing is wrong.
void an_mcp_server_needs_its_folder() {
  const std::filesystem::path root = scratch();
  (void)ran({"--mcp", "--folder", (root / "gone").string()}, 1);
  (void)ran({"--mcp", "--folder", (root / "a.ws").string()}, 1);
  (void)ran({"--mcp", "--folder="}, 1);
  (void)ran({"--mcp", root.string()}, 1);
  (void)ran({"--mcp", "--root", root.string()}, 1);
  (void)ran({"--mcp", "--folder"}, 1);
}

// No one types in an MCP server over stdio: the slow checks run too.
void an_mcp_server_runs_every_check() {
  const std::filesystem::path root = scratch();
  const std::string printed =
      ran({"--mcp", "--folder", root.string()}, 0, kDiagnostics);
  CHECK(printed.find("slow check") != std::string::npos);
}

// The default tools, and `next`, which runs the next of `steps`.
struct SteppedMcpService final : cursiv::LspMcpService {
  SteppedMcpService(cursiv::SharedLspServices& shared,
                    std::vector<std::function<void()>> changes)
      : LspMcpService(shared, {"srv", "0.1.0"}), steps(std::move(changes)) {}

  [[nodiscard]] std::unique_ptr<cursiv::McpServer> createServer()
      const override {
    auto server = LspMcpService::createServer();
    server->registerTool(
        {.name = "next"},
        [this, at = std::size_t{0}](const cursiv::JsonValue&,
                                    const cursiv::CancellationToken&) mutable {
          steps.at(at++)();
          return cursiv::McpToolResult{};
        });
    return server;
  }

  std::vector<std::function<void()>> steps;
};

// Each call sees the files as they are then: one added, one rewritten, a
// folder removed. A document with no file stays, and nothing is built when
// nothing moved.
void an_mcp_server_follows_the_disk() {
  const std::filesystem::path root = scratch();
  std::ofstream(root / "c.ws") << "entity C { x : Text  y : Beta }\n";
  // A file the scan cannot read is no change afterwards.
  std::ofstream(root / "locked.ws") << "datatype Locked\n";
  std::filesystem::permissions(root / "locked.ws",
                               std::filesystem::perms::none);
  const std::vector<std::function<void()>> steps{
      [&] { std::ofstream(root / "d.ws") << "entity D { z : Gamma }\n"; },
      [&] {
        std::ofstream(root / "a.ws") << "datatype Alpha\ndatatype Gamma\n";
      },
      [&] { std::filesystem::remove_all(root / "sub"); }, [] {},
      [&] {
        // Windows removes no read-only file.
        std::filesystem::permissions(root / "locked.ws",
                                     std::filesystem::perms::owner_all);
        std::filesystem::remove_all(root);
      }};

  struct WithLibrary final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
    std::string uri;

   protected:
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder>,
        cursiv::FunctionRef<void(std::string_view, std::string)> add) override {
      add(uri, "datatype Text\n");
    }
  };
  int builds = 0;
  cursiv::Subscription counting;
  std::string input(kDiagnostics);
  int id = 2;
  for (std::size_t i = 0; i < steps.size(); ++i)
    for (const std::string tool : {"next", "get-diagnostics"})
      input += R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) +
               R"(,"method":"tools/call","params":{"name":")" + tool + "\"}}\n";
  const std::string printed = ran(
      {"--mcp", "--folder", root.string()}, 0, input,
      [&](cursiv::SharedLspServices& shared) {
        (void)support::add_workspace<cursiv::LspServices>(
            shared, [](cursiv::LspServices&) {});
        auto workspace = std::make_unique<WithLibrary>(shared);
        workspace->uri = cursiv::pathToFileUri((root / "library.ws").string());
        shared.workspaceManager = std::move(workspace);
        shared.mcpService = std::make_unique<SteppedMcpService>(shared, steps);
        counting = shared.documentBuilder->onBuildPhase(
            cursiv::DocumentState::Validated,
            [&](std::span<cursiv::Document* const>,
                const cursiv::CancellationToken&) { ++builds; });
      });

  std::vector<std::string> answers;
  std::istringstream lines(printed);
  for (std::string line; std::getline(lines, line);) answers.push_back(line);
  CHECK(answers.size() == 2 + 2 * steps.size());
  if (answers.size() != 2 + 2 * steps.size()) return;
  const auto found = [&](std::size_t step, std::string_view text) {
    return answers[1 + 2 * step].find(text) != std::string::npos;
  };
  CHECK(found(0, "No diagnostics found"));
  CHECK(found(1, "Gamma") && !found(1, "Beta"));
  CHECK(found(2, "No diagnostics found"));
  CHECK(found(3, "Beta") && !found(3, "Text"));
  CHECK(found(4, "Beta"));
  CHECK(builds == 4);
  // A folder that is gone is a failure, never a clean workspace.
  CHECK(found(5, "\"isError\":true"));
}

// The output is the protocol's alone, whatever the language prints.
void what_a_language_prints_stays_out_of_the_protocol() {
  const auto noisy = [](cursiv::SharedLspServices& shared) {
    std::puts("registering");
    (void)support::add_workspace<cursiv::LspServices>(
        shared, [](cursiv::LspServices& language) {
          language.validationRegistry->registerAfterDocument(
              [](const cursiv::Document&, cursiv::ValidationAcceptor&,
                 const cursiv::CancellationToken&) { std::puts("checking"); });
        });
  };
  const std::string answers =
      ran({"--mcp", "--folder", scratch().string()}, 0, kDiagnostics, noisy);
  CHECK(answers.starts_with("{") && answers.find("\n{") != std::string::npos);
  CHECK(answers.find("ing\n") == std::string::npos);

  std::string session;
  for (
      const std::string_view message :
      {R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}})",
       R"({"jsonrpc":"2.0","id":2,"method":"shutdown"})",
       R"({"jsonrpc":"2.0","method":"exit"})"})
    session += "Content-Length: " + std::to_string(message.size()) +
               "\r\n\r\n" + std::string(message);
  // An editor adds arguments of its own.
  const std::string framed = ran({"--stdio"}, 0, session, noisy);
  CHECK(framed.starts_with("Content-Length: "));
  CHECK(framed.find("ing\n") == std::string::npos);
}

// A client that no longer reads the log does not kill the server. Windows has
// no such signal.
void a_closed_pipe_does_not_kill_the_server() {
#ifndef _WIN32
  (void)std::signal(SIGPIPE, SIG_DFL);
  CHECK(ran({"--mcp", "--folder=" + scratch().string()}).empty());
  CHECK(std::signal(SIGPIPE, SIG_DFL) == SIG_IGN);
#endif
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_folder_given_is_the_workspace_scanned();
  an_mcp_server_needs_its_folder();
  an_mcp_server_runs_every_check();
  an_mcp_server_follows_the_disk();
  what_a_language_prints_stays_out_of_the_protocol();
  a_closed_pipe_does_not_kill_the_server();
  return cursiv::test::report("LanguageServerMain_test");
}
