// The server over a stream: one client session, its messages on the wire and
// the order they are answered in.

#include "cursiv/runtime/LanguageServerRuntime.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/navigation/DeclarationProvider.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/navigation/ImplementationProvider.hpp"
#include "cursiv/navigation/TypeDefinitionProvider.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/DefaultLanguageServer.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/BuildProgress.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/DefaultIndexManager.hpp"
#include "cursiv/workspace/DefaultWorkspaceLock.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileOperationHandler.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"
#include "support/Editor.hpp"
#include "support/Wire.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;
namespace {

using support::HeldBuild;

using namespace std::chrono_literals;
struct StopLock final : cursiv::DefaultWorkspaceLock {
  using DefaultWorkspaceLock::DefaultWorkspaceLock;
  std::atomic<int> cancels{0};
  std::function<void()> beforeCancel;
  void cancelWrite() noexcept override {
    if (beforeCancel) beforeCancel();
    cursiv::DefaultWorkspaceLock::cancelWrite();
    ++cancels;
    cancels.notify_all();
  }
  void awaitCancels(int count) {
    for (int seen = cancels.load(); seen < count; seen = cancels.load())
      cancels.wait(seen);
  }
};
// A server whose documents never change: it blocks, writes or counts instead.
struct Server final : cursiv::DefaultLanguageServer {
  cursiv::SharedLspServices& shared;
  explicit Server(cursiv::SharedLspServices& services)
      : DefaultLanguageServer(services), shared(services) {
    // Reads nothing and takes no lock: it only stands in the queue.
    onRequest("x/probe", [this](const cursiv::JsonValue& value,
                                const cursiv::CancellationToken&) {
      ++probes;
      return value;
    });
  }
  std::latch entered{1};
  std::latch release{1};
  std::promise<void> writeStarted;
  bool writeOnOpen = false;
  std::atomic<bool> openCancelled{false};
  std::atomic<unsigned> probes{0};
  std::promise<std::string> foldersAdded;
  bool refuseFirstInitialize = false;
  lsp::InitializeResult initialize(const lsp::InitializeParams&) override {
    if (std::exchange(refuseFirstInitialize, false))
      throw std::runtime_error("not now");
    return {};
  }
  void didChangeWorkspaceFolders(
      const lsp::DidChangeWorkspaceFoldersParams& params) override {
    foldersAdded.set_value(params.event.added.front().name);
  }
  void didOpen(const lsp::DidOpenTextDocumentParams&) override {
    if (writeOnOpen) {
      shared.workspaceLock->write([&](const cursiv::CancellationToken& token) {
        shared.workspaceLock->runBuild(
            false,
            [](cursiv::BuildProgress& progress) { progress.allowReads(); });
        entered.count_down();
        writeStarted.set_value();
        release.wait();
        openCancelled = token.stop_requested();
      });
      return;
    }
    entered.count_down();
    release.wait();
  }
};

// The providers of a language, each with one answer whatever the document.
struct FixedAnswers final : cursiv::DocumentSymbolProvider,
                            cursiv::CodeActionProvider,
                            cursiv::DefinitionProvider,
                            cursiv::DeclarationProvider,
                            cursiv::TypeDefinitionProvider,
                            cursiv::ImplementationProvider {
  using Document = cursiv::Document;
  using Token = cursiv::CancellationToken;
  using Links = std::vector<lsp::LocationLink>;

  // When set, the outline runs it before answering.
  std::function<void()> beforeOutline;

  // `Outer` holds `Inner`, which holds `Deep`; `Next` stands beside `Outer`.
  [[nodiscard]] std::vector<lsp::DocumentSymbol> getSymbols(
      const Document&, const Token&) const override {
    if (beforeOutline) beforeOutline();
    const auto symbol = [](std::string name, cursiv::Range range) {
      lsp::DocumentSymbol out;
      out.name = std::move(name);
      out.kind = lsp::SymbolKind::Class;
      out.range = range;
      out.selectionRange = {range.start, range.start};
      return out;
    };
    lsp::DocumentSymbol inner = symbol("Inner", {{1, 2}, {2, 3}});
    inner.children.emplace().push_back(symbol("Deep", {{2, 4}, {2, 8}}));
    lsp::DocumentSymbol outer = symbol("Outer", {{0, 0}, {3, 1}});
    outer.children.emplace().push_back(std::move(inner));
    std::vector<lsp::DocumentSymbol> top;
    top.push_back(std::move(outer));
    top.push_back(symbol("Next", {{4, 0}, {4, 9}}));
    return top;
  }
  // A quick fix with an edit, a bare command, and a disabled command. Asked
  // on line 1, only the quick fix.
  [[nodiscard]] std::vector<lsp::CodeAction> getCodeActions(
      const Document&, const lsp::CodeActionParams& params,
      const Token&) const override {
    lsp::CodeAction fix;
    fix.title = "Fix";
    fix.kind = lsp::CodeActionKind::QuickFix;
    fix.edit = lsp::WorkspaceEdit{};
    if (params.range.start.line == 1) return {fix};
    lsp::CodeAction run;
    run.title = "Run";
    run.command = lsp::Command{.title = "Run it", .command = "cursiv.run"};
    lsp::CodeAction disabled = run;
    disabled.title = "Not now";
    disabled.disabled = lsp::CodeActionDisabled{.reason = "busy"};
    return {fix, run, disabled};
  }
  static Links navigation() {
    return {{.targetUri = "file:///target.ws",
             .targetRange = {{3, 0}, {3, 20}},
             .targetSelectionRange = {{3, 5}, {3, 9}},
             .originSelectionRange = cursiv::Range{{1, 2}, {1, 4}}}};
  }
  [[nodiscard]] Links getDefinition(const Document&, cursiv::Position,
                                    const Token&) const override {
    return navigation();
  }
  [[nodiscard]] Links getDeclaration(const Document&, cursiv::Position,
                                     const Token&) const override {
    return navigation();
  }
  [[nodiscard]] Links getTypeDefinition(const Document&, cursiv::Position,
                                        const Token&) const override {
    return navigation();
  }
  [[nodiscard]] Links getImplementation(const Document&, cursiv::Position,
                                        const Token&) const override {
    return navigation();
  }
};

// Gives the server `file:///source.ws`, whose language has those answers.
void serve_fixed_answers(Server& server,
                         const std::function<void()>& beforeOutline = {}) {
  (void)support::add_workspace<cursiv::LspServices>(
      server.shared, [&](cursiv::LspServices& language) {
        auto outline = std::make_unique<FixedAnswers>();
        outline->beforeOutline = beforeOutline;
        language.documentSymbolProvider = std::move(outline);
        language.codeActionProvider = std::make_unique<FixedAnswers>();
        language.definitionProvider = std::make_unique<FixedAnswers>();
        language.declarationProvider = std::make_unique<FixedAnswers>();
        language.typeDefinitionProvider = std::make_unique<FixedAnswers>();
        language.implementationProvider = std::make_unique<FixedAnswers>();
      });
  (void)support::built(server.shared, "file:///source.ws", "datatype T\n");
}

// A message of the server's: a request, a notification or a response.
struct Message {
  std::optional<cursiv::JsonValue> id, params, result, error;
  std::string method;

  explicit Message(cursiv::JsonValue message) {
    const cursiv::JsonValue* const version = message.field("jsonrpc");
    CHECK(version != nullptr && *version == "2.0");
    for (auto& [key, value] : message.object()) {
      if (key == "id") id = std::move(value);
      if (key == "params") params = std::move(value);
      if (key == "result") result = std::move(value);
      if (key == "error") error = std::move(value);
      if (key == "method") method = std::move(value.string());
    }
  }
  [[nodiscard]] bool isResponse() const { return method.empty(); }
};

// The code of the error a response holds, 0 without one.
[[nodiscard]] std::int64_t error_code(const Message& response) {
  return response.error ? response.error->object().at("code").integer() : 0;
}

struct Session {
  cursiv::SharedLspServices shared;
  support::Wire wire;
  Server* server;
  StopLock* lock;
  // Heard before the server's own listeners, so it stops the build before they
  // know of that state.
  std::optional<HeldBuild> held;
  std::future<int> running;
  explicit Session(const std::function<void(Server&)>& before = {},
                   std::optional<cursiv::DocumentState> hold = {}) {
    cursiv::installDefaultSharedLspServices(shared);
    auto heldLock = std::make_unique<StopLock>(shared);
    lock = heldLock.get();
    shared.workspaceLock = std::move(heldLock);
    auto made = std::make_unique<Server>(shared);
    server = made.get();
    if (before) before(*server);
    if (hold) held.emplace(*shared.documentBuilder, *hold);
    shared.languageServer = std::move(made);
    running = std::async(std::launch::async, [&] {
      return cursiv::startLanguageServer(shared, wire.server);
    });
  }
  void request(int id, std::string_view method,
               std::string_view params = "{}") {
    wire.send(cursiv::JsonValue::Object{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"method", method},
        {"params", cursiv::JsonValue::parse(params)}});
  }
  void notify(std::string_view method, std::string_view params = "{}") {
    wire.send(cursiv::JsonValue::Object{
        {"jsonrpc", "2.0"},
        {"method", method},
        {"params", cursiv::JsonValue::parse(params)}});
  }
  // Gives the only document that text.
  void edit(int version, std::string_view text) {
    notify("textDocument/didChange",
           R"({"textDocument":{"uri":"untitled:one","version":)" +
               std::to_string(version) + R"(},"contentChanges":[{"text":")" +
               std::string(text) + R"("}]})");
  }
  void askAt(int id, cursiv::DocumentState state) {
    request(id, "x/state", "[" + std::to_string(static_cast<int>(state)) + "]");
  }
  // The next message, whatever it is.
  [[nodiscard]] Message next() { return Message(wire.read().value()); }
  auto answer() {
    return std::async(std::launch::async, [&] {
      auto message = next();
      CHECK(message.isResponse());
      return message;
    });
  }
  // The next message, a request or a notification of the server's.
  Message sent() {
    auto message = next();
    CHECK(!message.isResponse());
    return message;
  }
  void reply(const Message& to, std::string_view value) {
    CHECK(to.id.has_value());
    if (!to.id.has_value()) return;
    wire.send(cursiv::JsonValue::Object{
        {"jsonrpc", "2.0"}, {"id", *to.id}, {"result", value}});
  }
  void askInitialize(int id, std::string_view capabilities = "{}") {
    request(id, "initialize",
            R"({"processId":null,"rootUri":null,"capabilities":)" +
                std::string(capabilities) + "}");
  }
  void initialize(std::string_view capabilities = "{}") {
    askInitialize(1, capabilities);
    CHECK(!answer().get().error.has_value());
  }
  // The status the session ends with.
  [[nodiscard]] int exit() {
    notify("exit");
    return running.get();
  }
  [[nodiscard]] int shutDown() {
    request(100, "shutdown");
    CHECK(!answer().get().error.has_value());
    return exit();
  }
  void open() {
    notify(
        "textDocument/didOpen",
        R"({"textDocument":{"uri":"untitled:one","languageId":"test","version":1,"text":"x"}})");
    server->entered.wait();
  }
  void prepareEditWorkspace(bool neighbour) {
    shared.workspaceLock->write([&](const cursiv::CancellationToken& token) {
      const auto open = shared.documentFactory->create(
          cursiv::TextDocument::create("untitled:one", "workspace", 1, "x"));
      open->isOpen = true;
      shared.documents->addDocument(open);
      if (!neighbour) return;
      const auto built =
          shared.documentFactory->create(cursiv::TextDocument::create(
              "untitled:two", "workspace", 1, "datatype T\n"));
      shared.documents->addDocument(built);
      cursiv::Document* const documents[] = {built.get()};
      shared.documentBuilder->build(documents, token);
    });
  }
  ~Session() {
    wire.requests.close();
    if (running.valid()) running.wait();
    wire.responses.close();
  }
};

// A document's text need not be UTF-8, but a message must be: quoted text is
// sent with invalid bytes replaced, and the header counts the bytes sent.
void a_message_on_the_wire_is_well_formed() {
  Session s([](Server& server) {
    server.onRequest("x/echo",
                     [](const cursiv::JsonValue& value,
                        const cursiv::CancellationToken&) { return value; });
  });
  s.initialize();
  int id = 2;
  for (const auto& [sent, read] :
       {std::pair<std::string_view, std::string_view>{"[\"Mod\xE8le\"]",
                                                      "\"Mod\xEF\xBF\xBDle\""},
        {"[\"\xE2\x82 x\"]", "\"\xEF\xBF\xBD x\""},
        {"[\"caf\xC3\xA9\"]", "\"caf\xC3\xA9\""}}) {
    s.request(id++, "x/echo", sent);
    const auto reply = s.answer().get();
    CHECK(reply.result.value_or(nullptr).toJsonString() == read);
  }
}

// A handler may settle its options from the client's capabilities: what the
// handshake announces is what the session answers.
void file_operations_announced_at_the_handshake_are_routed() {
  struct Files final : cursiv::FileOperationHandler {
    lsp::FileOperationOptions options;
    [[nodiscard]] const lsp::FileOperationOptions& fileOperationOptions()
        const noexcept override {
      return options;
    }
  };
  Files* files = nullptr;
  Session s([&](Server& server) {
    auto held = std::make_unique<Files>();
    files = held.get();
    server.shared.fileOperationHandler = std::move(held);
    server.onInitialize([&](const lsp::InitializeParams&) {
      files->options.willRename = lsp::FileOperationRegistrationOptions{};
    });
  });
  s.initialize();
  s.notify("initialized");
  s.request(2, "workspace/willRenameFiles", R"({"files":[]})");
  const auto reply = s.answer().get();
  CHECK(!reply.error.has_value());
}

// A language's own handlers, for a method of the protocol or any other: refused
// or dropped outside the session, including after a failed `initialize`, and
// given the value the client sent.
void custom_methods_reach_the_language() {
  // A throwing notification is reported to the sink; the session goes on.
  struct FailedNotes final : cursiv::ObservabilitySink {
    std::mutex m;
    std::condition_variable told;
    std::vector<std::string> said;
    void publish(const cursiv::Observation& observation) noexcept override {
      if (observation.code != cursiv::ObservationCode::NotificationThrew)
        return;
      try {
        const std::scoped_lock lock(m);
        said.push_back(observation.message);
        told.notify_all();
      } catch (...) {  // NOLINT(bugprone-empty-catch): the check reads `said`
      }
    }
  };
  FailedNotes* failed = nullptr;
  std::promise<std::string> received;
  std::promise<std::string> traced;
  Session s([&](Server& server) {
    auto sink = std::make_unique<FailedNotes>();
    failed = sink.get();
    server.shared.observabilitySink = std::move(sink);
    server.refuseFirstInitialize = true;
    server.onRequest("x/echo",
                     [](const cursiv::JsonValue& value,
                        const cursiv::CancellationToken&) { return value; });
    server.onNotification("x/note", [&](const cursiv::JsonValue& value) {
      received.set_value(value.toJsonString());
    });
    server.onNotification("x/fail", [](const cursiv::JsonValue&) {
      throw std::runtime_error("note failed");
    });
    // In place of the framework's.
    server.onRequest<lsp::HoverRequest>(
        [](const lsp::HoverParams& params, const cursiv::CancellationToken&) {
          return lsp::Hover{.contents = params.textDocument.uri};
        });
    server.onNotification<lsp::SetTraceNotification>(
        [&](const lsp::SetTraceParams& params) {
          traced.set_value(params.value);
        });
  });
  s.request(2, "x/echo", "[1]");
  CHECK(error_code(s.answer().get()) == -32002);
  s.notify("x/note", "[0]");
  s.askInitialize(1);
  CHECK(s.answer().get().error.has_value());
  s.notify("x/note", "[1]");
  s.request(2, "x/echo", "[1]");
  CHECK(error_code(s.answer().get()) == -32002);
  s.initialize();

  const auto read = [&] {
    const auto reply = s.answer().get();
    CHECK(!reply.error.has_value());
    return reply.result.value_or(nullptr).toJsonString();
  };
  s.request(
      9, "textDocument/hover",
      R"({"textDocument":{"uri":"u"},"position":{"line":0,"character":0}})");
  CHECK(read() == R"({"contents":"u"})");
  s.notify("$/setTrace", R"({"value":"verbose"})");
  CHECK(traced.get_future().get() == lsp::TraceValue::Verbose);
  s.request(3, "x/echo", R"(["a"])");
  CHECK(read() == R"("a")");
  s.request(4, "x/echo", R"([["a"]])");
  CHECK(read() == R"(["a"])");
  s.request(5, "x/echo", R"([1,2])");
  CHECK(read() == R"([1,2])");
  s.request(6, "x/echo", R"({"k":1})");
  CHECK(read() == R"({"k":1})");
  s.wire.send(cursiv::JsonValue::Object{
      {"jsonrpc", "2.0"}, {"id", 7}, {"method", "x/echo"}});
  CHECK(read() == "null");
  s.request(8, "x/unknown");
  CHECK(error_code(s.answer().get()) == -32601);

  s.notify("x/fail", "[0]");
  s.notify("x/note", R"(["b"])");
  CHECK(received.get_future().get() == R"("b")");
  {
    const std::scoped_lock lock(failed->m);
    CHECK(failed->said ==
          std::vector<std::string>{"x/fail threw: note failed"});
  }
  s.notify(
      "workspace/didChangeWorkspaceFolders",
      R"({"event":{"added":[{"uri":"file:///a","name":"a"}],"removed":[]}})");
  CHECK(s.server->foldersAdded.get_future().get() == "a");
  // A second one finds its promise set and throws: the sink names the method.
  s.notify(
      "workspace/didChangeWorkspaceFolders",
      R"({"event":{"added":[{"uri":"file:///b","name":"b"}],"removed":[]}})");
  {
    std::unique_lock lock(failed->m);
    failed->told.wait_for(lock, std::chrono::seconds(30),
                          [&] { return failed->said.size() == 2; });
    CHECK(failed->said.size() == 2 &&
          failed->said.back().starts_with(
              "workspace/didChangeWorkspaceFolders threw: "));
  }
  // So does what cannot be read.
  s.notify("textDocument/didChange");
  {
    std::unique_lock lock(failed->m);
    failed->told.wait_for(lock, std::chrono::seconds(30),
                          [&] { return failed->said.size() == 3; });
    CHECK(failed->said.size() == 3 &&
          failed->said.back().starts_with("textDocument/didChange threw: "));
  }

  // What the language sends is what a client of its own reads.
  s.shared.languageClient->sendNotification("x/out", std::string("v"));
  const auto out = s.sent();
  CHECK(out.method == "x/out" && out.params.has_value() &&
        out.params->toJsonString() == R"(["v"])");
  s.shared.languageClient->sendNotification("x/none");
  const auto none = s.sent();
  CHECK(none.method == "x/none" && !none.params.has_value());

  std::promise<std::string> replied;
  s.shared.languageClient->sendRequest(
      "x/ask", cursiv::JsonValue::Object{}, [&](cursiv::JsonValue value) {
        replied.set_value(value.toJsonString());
      });
  const auto asked = s.sent();
  CHECK(asked.method == "x/ask");
  s.reply(asked, "yes");
  CHECK(replied.get_future().get() == R"("yes")");

  // A throwing reply handler is reported to the sink, as a notification is.
  s.shared.languageClient->sendRequest(
      "x/ask", cursiv::JsonValue::Object{},
      [](cursiv::JsonValue) { throw std::runtime_error("reply failed"); });
  s.reply(s.sent(), "no");
  // Its handler runs on the writer: the sink is waited on.
  {
    std::unique_lock lock(failed->m);
    const auto reported = [&] {
      return std::ranges::find(failed->said,
                               "the client's reply threw: reply failed") !=
             failed->said.end();
    };
    failed->told.wait_for(lock, std::chrono::seconds(30), reported);
    CHECK(reported());
  }
}

// A message the language sends on its own waits for the session, like the
// protocol's own: it is dropped before `initialize` is answered and after
// `shutdown`.
void custom_messages_wait_for_the_session() {
  Session s;
  // How many messages come before the next response.
  const auto messages_before_a_response = [&] {
    for (int messages = 0;; ++messages)
      if (s.next().isResponse()) return messages;
  };
  // Refused, but read: the client is installed by then.
  s.request(2, "x/echo");
  CHECK(messages_before_a_response() == 0);
  s.shared.languageClient->sendNotification("x/early");
  s.shared.languageClient->sendRequest("x/early", cursiv::JsonValue::Object{},
                                       {});
  s.askInitialize(1);
  CHECK(messages_before_a_response() == 0);
  s.request(3, "shutdown");
  CHECK(messages_before_a_response() == 0);
  s.shared.languageClient->sendNotification("x/late");
  s.request(4, "x/echo");
  CHECK(messages_before_a_response() == 0);
  CHECK(s.exit() == 0);
}

// A handler's failure of any kind is answered, and the session goes on.
void a_failure_of_any_kind_is_answered() {
  Session s([](Server& server) {
    server.onRequest("x/odd",
                     [](const cursiv::JsonValue&,
                        const cursiv::CancellationToken&) -> cursiv::JsonValue {
                       throw 42;  // NOLINT(hicpp-exception-baseclass)
                     });
    // Cut by something other than the client.
    server.onRequest("x/cut",
                     [](const cursiv::JsonValue&,
                        const cursiv::CancellationToken&) -> cursiv::JsonValue {
                       cursiv::OperationCancelled::raise();
                     });
  });
  s.initialize();
  s.request(2, "x/odd");
  CHECK(error_code(s.answer().get()) == -32603);
  s.request(3, "x/cut");
  CHECK(error_code(s.answer().get()) == -32800);
  // Its parameters lack what they must hold.
  s.request(4, "textDocument/hover");
  CHECK(error_code(s.answer().get()) == -32602);
  CHECK(s.shutDown() == 0);
}

// Answer shapes follow the accepted `initialize`: a failed attempt that asked
// for a symbol tree does not affect a retry that did not.
void a_retried_initialize_keeps_only_its_own_shapes() {
  Session s([](Server& server) {
    server.refuseFirstInitialize = true;
    serve_fixed_answers(server);
  });
  s.askInitialize(
      1,
      R"({"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":true}}})");
  CHECK(s.answer().get().error.has_value());
  s.initialize();
  s.request(2, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":"file:///source.ws"}})");
  const auto outline = s.answer().get();
  CHECK(outline.result.has_value() && outline.result->isArray() &&
        outline.result->array().size() == 4);
  CHECK(s.shutDown() == 0);
}

void an_answer_computing_as_the_stream_dies_reads_a_live_session() {
  std::latch held{1};
  int outlines = 0;
  Session s([&](Server& server) {
    // Answered once the session is coming down: its writer stopped, the
    // session's threads not joined yet.
    serve_fixed_answers(server, [&] {
      held.count_down();
      static_cast<StopLock&>(*server.shared.workspaceLock).awaitCancels(1);
      std::this_thread::sleep_for(50ms);
      ++outlines;
    });
  });
  s.initialize(
      R"({"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":true}}})");
  s.request(2, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":"file:///source.ws"}})");
  held.wait();
  s.wire.requests.close();
  CHECK(s.running.get() == 1);
  CHECK(outlines == 1);
}

void shutdown_obeys_the_handshake() {
  for (unsigned mode = 0; mode != 4; ++mode) {
    Session s([](Server& server) { serve_fixed_answers(server); });
    s.request(1, "shutdown");
    CHECK(error_code(s.answer().get()) == -32002);
    const std::string_view capabilities[] = {
        "{}",
        R"({"textDocument":{"definition":{"linkSupport":false},"declaration":{"linkSupport":false},"typeDefinition":{"linkSupport":false},"implementation":{"linkSupport":false}}})",
        R"({"textDocument":{"definition":{"linkSupport":true},"declaration":{"linkSupport":false},"typeDefinition":{"linkSupport":false},"implementation":{"linkSupport":true}}})",
        R"({"textDocument":{"definition":{"linkSupport":false},"declaration":{"linkSupport":true},"typeDefinition":{"linkSupport":true},"implementation":{"linkSupport":false}}})"};
    s.initialize(capabilities[mode]);
    const std::string_view methods[] = {
        "textDocument/definition", "textDocument/declaration",
        "textDocument/typeDefinition", "textDocument/implementation"};
    for (unsigned method = 0; method != 4; ++method) {
      s.request(
          10 + method, methods[method],
          R"({"textDocument":{"uri":"file:///source.ws"},"position":{"line":1,"character":2}})");
      const auto answer = s.answer().get();
      CHECK(answer.result.has_value() && answer.result->isArray() &&
            answer.result->array().size() == 1);
      if (!answer.result.has_value() || !answer.result->isArray() ||
          answer.result->array().size() != 1)
        continue;
      const auto& target = answer.result->array().front().object();
      const bool links = (mode == 2 && (method == 0 || method == 3)) ||
                         (mode == 3 && (method == 1 || method == 2));
      CHECK(target.contains(links ? "targetUri" : "uri"));
      CHECK(target.contains("originSelectionRange") == links);
      const auto range = target.find(links ? "targetSelectionRange" : "range");
      CHECK(range != nullptr);
      if (range != nullptr)
        CHECK(range->object().at("start").object().at("character").integer() ==
              5);
    }
    s.request(2, "shutdown");
    CHECK(!s.answer().get().error.has_value());
    s.request(3, "shutdown");
    CHECK(error_code(s.answer().get()) == -32600);
    CHECK(s.exit() == 0);
  }
}

// The outline and code actions take the shapes the client reads: the symbol
// tree and action literals, or the flat list with parent names and bare
// commands.
void answers_take_the_shapes_the_client_reads() {
  const std::string_view capabilities[] = {
      "{}",
      R"({"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":false},"codeAction":{"dynamicRegistration":true}}})",
      R"({"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":true},"codeAction":{"codeActionLiteralSupport":{"codeActionKind":{"valueSet":["quickfix"]}}}}})"};
  for (unsigned mode = 0; mode != 3; ++mode) {
    const bool rich = mode == 2;
    Session s([](Server& server) { serve_fixed_answers(server); });
    s.initialize(capabilities[mode]);

    s.request(2, "textDocument/documentSymbol",
              R"({"textDocument":{"uri":"file:///source.ws"}})");
    const auto outline = s.answer().get();
    CHECK(outline.result.has_value() && outline.result->isArray());
    if (outline.result.has_value() && outline.result->isArray()) {
      const auto& symbols = outline.result->array();
      const auto name = [&](std::size_t i) {
        return symbols[i].object().at("name").string();
      };
      if (rich) {
        CHECK(symbols.size() == 2 && name(0) == "Outer" && name(1) == "Next");
        CHECK(symbols.front().object().contains("children"));
      } else {
        CHECK(symbols.size() == 4);
        const char* const names[] = {"Outer", "Inner", "Deep", "Next"};
        const char* const containers[] = {nullptr, "Outer", "Inner", nullptr};
        for (std::size_t i = 0; i != symbols.size() && i != 4; ++i) {
          const auto& symbol = symbols[i].object();
          CHECK(name(i) == names[i]);
          CHECK(!symbol.contains("children"));
          const auto* container = symbol.find("containerName");
          CHECK((container != nullptr) == (containers[i] != nullptr));
          if (container != nullptr && containers[i] != nullptr)
            CHECK(container->string() == containers[i]);
          const auto* location = symbol.find("location");
          CHECK(location != nullptr);
          if (location == nullptr || i != 2) continue;
          CHECK(location->object().at("uri").string() == "file:///source.ws");
          const auto& range = location->object().at("range").object();
          CHECK(range.at("end").object().at("character").integer() == 8);
        }
      }
    }

    s.request(
        3, "textDocument/codeAction",
        R"({"textDocument":{"uri":"file:///source.ws"},"range":{"start":{"line":0,"character":0},"end":{"line":0,"character":0}},"context":{"diagnostics":[]}})");
    const auto actions = s.answer().get();
    CHECK(actions.result.has_value() && actions.result->isArray());
    if (actions.result.has_value() && actions.result->isArray()) {
      const auto& offered = actions.result->array();
      if (rich) {
        CHECK(offered.size() == 3 && offered.front().object().contains("edit"));
        for (const auto& action : offered) {
          const auto* command = action.object().find("command");
          CHECK(command == nullptr || command->isObject());
        }
      } else {
        CHECK(offered.size() == 1);
        if (offered.size() == 1) {
          CHECK(offered.front().object().at("title").string() == "Run it");
          CHECK(offered.front().object().at("command").string() ==
                "cursiv.run");
        }
      }
    }

    // Line 1 offers only the quick fix with an edit, which a bare command
    // cannot carry: such a client gets null.
    s.request(
        4, "textDocument/codeAction",
        R"({"textDocument":{"uri":"file:///source.ws"},"range":{"start":{"line":1,"character":0},"end":{"line":1,"character":0}},"context":{"diagnostics":[]}})");
    const auto editsOnly = s.answer().get();
    CHECK(editsOnly.result.has_value());
    if (editsOnly.result.has_value())
      CHECK(rich ? editsOnly.result->isArray() &&
                       editsOnly.result->array().size() == 1
                 : editsOnly.result->isNull());

    // Both resolves are routed; an item no provider deferred comes back as
    // it went.
    s.request(5, "codeAction/resolve", R"({"title":"Fix"})");
    const auto action = s.answer().get();
    CHECK(action.result.has_value() && action.result->isObject() &&
          action.result->object().at("title").string() == "Fix");
    s.request(
        6, "codeLens/resolve",
        R"({"range":{"start":{"line":2,"character":0},"end":{"line":2,"character":1}}})");
    const auto lens = s.answer().get();
    CHECK(lens.result.has_value() && lens.result->isObject() &&
          lens.result->object().contains("range") &&
          !lens.result->object().contains("command"));

    CHECK(s.shutDown() == 0);
  }
}

// Sets `CURSIV_WORKERS` for the sessions started in its scope, then gives the
// host's value back.
class WorkersSetting {
 public:
  explicit WorkersSetting(const char* value) {
    if (const char* const host = std::getenv(kName); host != nullptr)
      _host = host;
    set(value);
  }
  WorkersSetting(const WorkersSetting&) = delete;
  WorkersSetting& operator=(const WorkersSetting&) = delete;
  ~WorkersSetting() { set(_host ? _host->c_str() : nullptr); }

 private:
  static constexpr const char* kName = "CURSIV_WORKERS";
  static void set(const char* value) {
#ifdef _WIN32
    (void)_putenv_s(kName, value != nullptr ? value : "");
#else
    if (value != nullptr)
      (void)setenv(kName, value, 1);
    else
      (void)unsetenv(kName);
#endif
  }
  std::optional<std::string> _host;
};

// With no worker thread too, the read loop still reads the cancellation of a
// request that waits behind an earlier notification.
void cancellation_does_not_wait_for_an_earlier_notification() {
  for (const char* workers : {"1", "0"}) {
    const WorkersSetting setting(workers);
    Session s;
    s.initialize();
    s.open();
    s.request(2, "x/probe");
    s.notify("$/cancelRequest", R"({"id":2})");
    auto pending = s.answer();
    CHECK(pending.wait_for(2s) == std::future_status::ready);
    // Release even on failure, so a broken server reports instead of hanging
    // the test.
    s.server->release.count_down();
    CHECK(error_code(pending.get()) == -32800);
    CHECK(s.server->probes == 0);
    CHECK(s.exit() == 1);
  }
}

void exit_cancels_a_request_behind_a_dropped_notification() {
  Session s;
  s.initialize();
  s.open();
  s.request(2, "x/probe");
  s.notify("exit");
  // After the opening's cancel, stop's: it has marked the notification queue
  // before the held notification finishes. Its waiter must leave as cancelled,
  // without calling a provider.
  s.lock->awaitCancels(2);
  s.server->release.count_down();
  CHECK(s.running.get() == 1);
  CHECK(s.server->probes == 0);
  CHECK(s.shared.languageClient == nullptr);
}

// A session that ends cancels a request that reads the workspace and that a
// write waits for, whether the client says `exit` or is gone.
void a_session_ends_while_a_write_waits_for_a_read() {
  for (const bool says : {true, false}) {
    std::latch reading{1};
    std::latch writing{1};
    Session s([&](Server& server) {
      cursiv::WorkspaceLock& lock = *server.shared.workspaceLock;
      server.onRequest("x/read", [&](const cursiv::JsonValue& value,
                                     const cursiv::CancellationToken& token) {
        lock.read(
            [&] {
              std::latch cancelled{1};
              const std::stop_callback listening(
                  token, [&] { cancelled.count_down(); });
              reading.count_down();
              cancelled.wait();
            },
            token);
        return value;
      });
      server.onNotification("x/write", [&](const cursiv::JsonValue&) {
        writing.count_down();
        lock.write([](const cursiv::CancellationToken&) {});
      });
    });
    s.initialize();
    s.request(2, "x/read");
    reading.wait();
    s.notify("x/write");
    writing.wait();
    if (says)
      s.notify("exit");
    else
      s.wire.requests.close();
    CHECK(error_code(s.answer().get()) == -32800);
    CHECK(s.running.get() == 1);
  }
}

// Answers still in flight when the client goes away fail to write; the
// session ends on the read side, without answering them twice.
void a_client_gone_mid_request_ends_the_session() {
  Session s;
  s.initialize();
  s.open();
  for (int id = 2; id < 10; ++id) s.request(id, "x/probe");
  s.wire.responses.close();
  s.wire.requests.close();
  s.server->release.count_down();
  CHECK(s.running.get() == 1);
}

void a_notification_does_not_cancel_its_own_write() {
  Session s;
  s.initialize();
  s.server->writeOnOpen = true;
  auto started = s.server->writeStarted.get_future();
  std::atomic<bool> first{true};
  s.lock->beforeCancel = [&] {
    // Give a wrongly published task time to begin its write before
    // cancellation. With the correct order the task is still unpublished and
    // cannot begin.
    if (first.exchange(false)) (void)started.wait_for(100ms);
  };
  s.open();
  s.lock->awaitCancels(1);
  s.server->release.count_down();
  s.request(2, "x/probe");
  CHECK(!s.answer().get().error.has_value());
  CHECK(!s.server->openCancelled);
  CHECK(s.exit() == 1);
}

// `x/state` answers once the workspace has reached the state it names.
void answer_at_a_state(Server& server) {
  server.onRequest("x/state", [&shared = server.shared](
                                  const cursiv::JsonValue& state,
                                  const cursiv::CancellationToken& token) {
    (void)support::reaches(
        shared, static_cast<cursiv::DocumentState>(state.integer()), token);
    return state;
  });
}

// A request waits for the change sent before it, not for its build: it is
// answered while the validation of an edit, or of the scan's
// initial build, is still running.
void a_request_does_not_wait_for_the_validation_before_it() {
  for (const bool edited : {true, false}) {
    Session s({}, cursiv::DocumentState::Validated);
    s.initialize();
    if (edited)
      s.edit(2, "y");
    else
      s.notify("initialized");
    s.request(2, "x/probe");
    s.held->reached.wait();
    auto pending = s.answer();
    CHECK(pending.wait_for(2s) == std::future_status::ready);
    s.held->release.count_down();
    CHECK(!pending.get().error.has_value());
    CHECK(s.server->probes == 1);
    CHECK(s.exit() == 1);
  }
}

// A request does not wait for a client's reply or settings read before it:
// both are handled behind the edit's validation, the request before it ends.
void a_request_does_not_wait_for_a_client_reply_before_it() {
  Session s(
      [&](Server& server) {
        server.onNotification("x/last", [](const cursiv::JsonValue&) {});
      },
      cursiv::DocumentState::Validated);
  s.initialize();
  s.edit(2, "y");
  s.held->reached.wait();
  std::atomic<bool> replied{false};
  s.shared.languageClient->sendRequest(
      "x/ask", cursiv::JsonValue::Object{},
      [&replied](cursiv::JsonValue) { replied = true; });
  s.reply(s.sent(), "yes");
  s.notify("workspace/didChangeConfiguration",
           R"({"settings":{"test":{"state":"changed"}}})");
  s.request(2, "x/probe");
  auto pending = s.answer();
  CHECK(pending.wait_for(2s) == std::future_status::ready);
  CHECK(!replied);
  s.held->release.count_down();
  CHECK(!pending.get().error.has_value());
  // `shutdown` is answered once the language's last notification has run, with
  // all that came before it.
  s.notify("x/last");
  s.request(3, "shutdown");
  CHECK(!s.answer().get().error.has_value());
  CHECK(replied);
  CHECK(s.shared.configurationProvider->getConfiguration("test", "state")
            .has_value());
  CHECK(s.exit() == 0);
}

// A request sent during the scan waits for it. An edit sent during the scan
// cuts the initial build, as one sent after it does: a request behind the edit
// does not wait for the initial validation.
void an_edit_during_the_scan_cuts_the_initial_build() {
  struct HeldScan final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
    std::latch scanning{1};
    std::latch release{1};
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder>,
        cursiv::FunctionRef<void(std::string_view, std::string)>) override {
      scanning.count_down();
      release.wait();
    }
  };
  HeldScan* scan = nullptr;
  Session s(
      [&](Server& server) {
        auto manager = std::make_unique<HeldScan>(server.shared);
        scan = manager.get();
        server.shared.workspaceManager = std::move(manager);
      },
      cursiv::DocumentState::Validated);
  s.server->release.count_down();
  s.initialize();
  s.notify("initialized");
  scan->scanning.wait();
  s.request(4, "x/probe");
  s.notify(
      "textDocument/didOpen",
      R"({"textDocument":{"uri":"untitled:one","languageId":"test","version":1,"text":"x"}})");
  // The read loop refuses a second `initialize` itself: once refused, the
  // request and the edit before it are queued, during the scan.
  s.askInitialize(3);
  CHECK(s.answer().get().error.has_value());
  s.request(2, "x/probe");
  auto first = s.answer();
  CHECK(first.wait_for(100ms) == std::future_status::timeout);
  scan->release.count_down();
  CHECK(first.wait_for(2s) == std::future_status::ready);
  auto second = s.answer();
  CHECK(second.wait_for(2s) == std::future_status::ready);
  s.held->release.count_down();
  CHECK(!first.get().error.has_value());
  CHECK(!second.get().error.has_value());
  CHECK(s.exit() == 1);
}

// Any other notification may write more than once: a request behind it waits
// for all of it, even once its first build lets reads in.
void a_custom_notification_holds_the_requests_behind_it() {
  std::latch building{1};
  std::latch release{1};
  Session s([&](Server& server) {
    server.onNotification("x/rebuild", [&](const cursiv::JsonValue&) {
      server.shared.workspaceLock->write(
          [&](const cursiv::CancellationToken& token) {
            server.shared.documentBuilder->build({}, token);
          });
      building.count_down();
      release.wait();
    });
  });
  s.initialize();
  s.notify("x/rebuild", "[0]");
  s.request(2, "x/probe");
  building.wait();
  auto pending = s.answer();
  CHECK(pending.wait_for(200ms) == std::future_status::timeout);
  release.count_down();
  CHECK(!pending.get().error.has_value());
  CHECK(s.exit() == 1);
}

// An edit cut short by the next one before its build announced anything
// releases the requests behind it when it ends, not at the next edit's build.
void a_cut_edit_releases_the_requests_behind_it() {
  Session s;
  s.initialize();
  std::latch first{1};
  std::latch second{1};
  std::latch releaseFirst{1};
  std::latch releaseSecond{1};
  int updates = 0;
  const support::Listening listening(*s.shared.documentBuilder,
                                     {.update = [&](auto, auto) {
                                       ++updates;
                                       if (updates == 1) {
                                         first.count_down();
                                         releaseFirst.wait();
                                       } else if (updates == 2) {
                                         second.count_down();
                                         releaseSecond.wait();
                                       }
                                     }});
  s.edit(2, "y");
  first.wait();
  s.request(2, "x/probe");
  s.edit(3, "z");
  // Each edit cancels the write in flight as it is queued: the second one
  // cancels the first, which stops after its changes, before any build phase.
  s.lock->awaitCancels(2);
  releaseFirst.count_down();
  second.wait();
  auto pending = s.answer();
  CHECK(pending.wait_for(2s) == std::future_status::ready);
  releaseSecond.count_down();
  CHECK(!pending.get().error.has_value());
  CHECK(s.exit() == 1);
}

// Requests that wait for a late state do not hold back one whose state is
// reached, even with no worker thread.
void a_ready_answer_passes_the_ones_that_wait() {
  using cursiv::DocumentState;
  const WorkersSetting setting("0");
  Session s([](Server& server) { answer_at_a_state(server); },
            DocumentState::Validated);
  s.initialize();
  s.edit(2, "y");
  s.held->reached.wait();
  for (int id = 2; id != 8; ++id) s.askAt(id, DocumentState::Validated);
  s.askAt(8, DocumentState::Linked);
  auto first = s.answer();
  CHECK(first.wait_for(2s) == std::future_status::ready);
  s.held->release.count_down();
  CHECK(first.get().id == 8);
  for (int id = 2; id != 8; ++id) CHECK(!s.answer().get().error.has_value());
  CHECK(s.exit() == 1);
}

// Edits queued behind a build leave their builds to the last of them, as a
// newer write supersedes an older one: each text is installed, then one parse
// and one build follow them all, whatever else the workspace holds.
void queued_edits_leave_their_builds_to_the_last() {
  for (const bool neighbour : {false, true}) {
    Session s([](Server& server) {
      (void)support::add_workspace<cursiv::LspServices>(server.shared);
    });
    s.initialize();
    s.prepareEditWorkspace(neighbour);
    std::latch held{1};
    std::latch release{1};
    std::atomic<int> updates{0};
    std::atomic<int> parsed{0};
    std::atomic<int> validated{0};
    const support::Listening listening(
        *s.shared.documentBuilder,
        {.documentPhase =
             [&](const cursiv::Document&, cursiv::DocumentState reached) {
               if (reached == cursiv::DocumentState::Parsed) ++parsed;
             },
         .buildPhase =
             [&](cursiv::DocumentState reached, auto) {
               if (reached != cursiv::DocumentState::Validated) return;
               ++validated;
               validated.notify_all();
             },
         .update =
             [&](auto, auto) {
               if (updates++ != 0) return;
               held.count_down();
               release.wait();
             }});
    s.edit(2, "e2");
    held.wait();
    for (int version = 3; version != 8; ++version)
      s.edit(version, "e" + std::to_string(version));
    // Every edit queued, each cancelling the write in flight as it came.
    s.lock->awaitCancels(6);
    release.count_down();
    validated.wait(0);
    CHECK(parsed == 1);
    const auto document = s.shared.documents->getDocument("untitled:one");
    CHECK(document != nullptr && document->textDocument().getText() == "e7" &&
          document->state.load() == cursiv::DocumentState::Validated &&
          !document->diagnostics.empty());
    CHECK(s.shutDown() == 0);
    CHECK(validated == 1);
  }
}

// A save between two edits runs on what the first one built. The second edit
// cuts what a reply builds before it.
void a_save_between_two_edits_sees_the_first_one_built() {
  auto built = cursiv::DocumentState::Changed;
  std::string seen;
  Session s([&](Server& server) {
    (void)support::add_workspace<cursiv::LspServices>(server.shared);
    const cursiv::SharedLspServices& shared = server.shared;
    server.onNotification("x/saved", [&](const cursiv::JsonValue&) {
      built = shared.workspaceLock->publishedState();
      seen = shared.documents->getDocument("untitled:one")
                 ->textDocument()
                 .getText();
    });
  });
  s.initialize();
  s.prepareEditWorkspace(false);
  std::latch updating{1};
  std::latch release{1};
  std::atomic<int> updates{0};
  std::atomic<int> validated{0};
  const support::Listening listening(
      *s.shared.documentBuilder,
      {.buildPhase =
           [&](cursiv::DocumentState reached, auto) {
             if (reached == cursiv::DocumentState::Validated) ++validated;
           },
       .update =
           [&](auto, auto) {
             if (updates++ != 0) return;
             updating.count_down();
             release.wait();
           }});
  s.edit(2, "e2");
  updating.wait();
  s.notify("x/saved");
  s.edit(3, "e3");
  // Rebuilds everything, between two edits.
  s.shared.languageClient->sendRequest(
      "x/ask", cursiv::JsonValue::Object{}, [&](cursiv::JsonValue) {
        s.shared.workspaceLock->write(
            [&](const cursiv::CancellationToken& token) {
              s.shared.documentBuilder->resetToState(
                  *s.shared.documents->getDocument("untitled:one"),
                  cursiv::DocumentState::Changed);
              s.shared.documentBuilder->update({}, {}, token);
            });
      });
  s.reply(s.sent(), "yes");
  s.edit(4, "e4");
  // Refused once the server has read all of it.
  s.request(2, "initialize");
  CHECK(error_code(s.answer().get()) == -32600);
  s.request(3, "x/probe");
  release.count_down();
  CHECK(!s.answer().get().error.has_value());
  CHECK(support::reaches(s.shared, cursiv::DocumentState::Validated));
  CHECK(s.shutDown() == 0);
  CHECK(built == cursiv::DocumentState::Validated && seen == "e2");
  CHECK(s.shared.documents->getDocument("untitled:one")
            ->textDocument()
            .getText() == "e4");
  // The first edit, for the save, and the last one: what is between them is
  // cut.
  CHECK(updates == 4 && validated == 2);
}

// A message that is no request, notification or answer is refused, and the
// session goes on.
void a_malformed_message_does_not_end_the_session() {
  struct Failures final : cursiv::ObservabilitySink {
    std::promise<std::string> first;
    void publish(const cursiv::Observation& observation) noexcept override {
      if (observation.code == cursiv::ObservationCode::NotificationThrew)
        first.set_value(observation.message);
    }
  };
  std::future<std::string> failure;
  Session s([&](Server& server) {
    auto sink = std::make_unique<Failures>();
    failure = sink->first.get_future();
    server.shared.observabilitySink = std::move(sink);
  });
  s.initialize();
  const auto refused = [&](std::string_view body, int code,
                           const cursiv::JsonValue& id) {
    s.wire.client.send("Content-Length: " + std::to_string(body.size()) +
                       "\r\n\r\n" + std::string(body));
    const Message reply = s.answer().get();
    CHECK(error_code(reply) == code);
    CHECK(reply.id == id);
  };
  refused("{", -32700, nullptr);
  refused(R"([{"jsonrpc":"2.0","id":5,"method":"x/probe"}])", -32600, nullptr);
  refused(R"({"jsonrpc":"2.0"})", -32600, nullptr);
  refused(R"({"jsonrpc":"2.0","id":1.5,"method":"x/probe"})", -32600, nullptr);
  refused(R"({"jsonrpc":"2.0","id":5,"method":7})", -32600, 5);
  // An error answers a request of the server's without a value: it is
  // reported.
  std::atomic<bool> replied{false};
  s.shared.languageClient->sendRequest(
      "x/ask", cursiv::JsonValue::Object{},
      [&](cursiv::JsonValue) { replied = true; });
  s.wire.send(cursiv::JsonValue::Object{
      {"jsonrpc", "2.0"},
      {"id", *s.sent().id},
      {"error",
       cursiv::JsonValue::Object{{"code", -32603}, {"message", "no"}}}});
  s.request(6, "x/probe");
  CHECK(!s.answer().get().error.has_value());
  CHECK(failure.wait_for(5s) == std::future_status::ready &&
        failure.get() ==
            R"(the client's reply threw: {"code":-32603,"message":"no"})");
  CHECK(s.shutDown() == 0);
  CHECK(!replied);
}

// Once armed, holds a build in its content phase, on one document, until it is
// cut.
struct HeldIndex final : cursiv::DefaultIndexManager {
  using DefaultIndexManager::DefaultIndexManager;
  std::string_view heldUri = "untitled:one";
  std::latch indexing{1};
  std::atomic<bool> armed{false};
  std::atomic<bool> cut{false};
  void updateContent(const cursiv::Document& document,
                     const cursiv::CancellationToken& token) override {
    if (document.uri == heldUri && armed.exchange(false)) {
      indexing.count_down();
      // A build that cannot be cut reports it instead of hanging the test.
      const auto deadline = std::chrono::steady_clock::now() + 2s;
      while (!token.stop_requested() &&
             std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
      cut = token.stop_requested();
    }
    DefaultIndexManager::updateContent(document, token);
  }
  // Installs one on the workspace language.
  static HeldIndex* install(Server& server) {
    (void)support::add_workspace<cursiv::LspServices>(server.shared);
    auto held = std::make_unique<HeldIndex>(server.shared);
    HeldIndex* const index = held.get();
    server.shared.indexManager = std::move(held);
    return index;
  }
};

// An edit cuts the build in flight inside its content phase, whatever else
// the workspace holds, with or without worker threads.
void an_edit_cuts_the_content_phase_in_flight() {
  for (const auto& [workers, neighbour] :
       {std::pair{"1", false}, {"1", true}, {"0", true}}) {
    const WorkersSetting setting(workers);
    HeldIndex* index = nullptr;
    Session s([&](Server& server) { index = HeldIndex::install(server); });
    s.initialize();
    s.prepareEditWorkspace(neighbour);
    index->armed = true;
    s.edit(2, "y");
    index->indexing.wait();
    s.edit(3, "z");
    CHECK(support::reaches(s.shared, cursiv::DocumentState::Validated));
    CHECK(index->cut);
    const auto document = s.shared.documents->getDocument("untitled:one");
    CHECK(document != nullptr && document->textDocument().getText() == "z" &&
          document->state.load() == cursiv::DocumentState::Validated &&
          !document->diagnostics.empty());
    if (neighbour) {
      const auto other = s.shared.documents->getDocument("untitled:two");
      CHECK(other != nullptr &&
            other->state.load() == cursiv::DocumentState::Validated &&
            other->diagnostics.empty());
    }
    CHECK(s.shutDown() == 0);
  }
}

// An update that ends before its write, or throws, still has the build it cut
// brought to its end.
void a_build_cut_for_nothing_is_finished() {
  for (const bool throws : {false, true}) {
    HeldIndex* index = nullptr;
    Session s([&](Server& server) { index = HeldIndex::install(server); });
    s.initialize();
    s.prepareEditWorkspace(false);
    // The server reads one folder, writes nothing, and throws at the next.
    if (throws) s.server->foldersAdded.set_value("read");
    index->armed = true;
    s.edit(2, "y");
    index->indexing.wait();
    s.notify(
        "workspace/didChangeWorkspaceFolders",
        R"({"event":{"added":[{"uri":"file:///a","name":"a"}],"removed":[]}})");
    CHECK(support::reaches(s.shared, cursiv::DocumentState::Validated));
    CHECK(index->cut);
    const auto document = s.shared.documents->getDocument("untitled:one");
    CHECK(document != nullptr && document->textDocument().getText() == "y" &&
          document->state.load() == cursiv::DocumentState::Validated);
    CHECK(s.shutDown() == 0);
  }
}

// An outline needs its own document only: it is answered while the same build
// still analyses another one.
void an_outline_does_not_wait_for_the_other_documents() {
  HeldIndex* index = nullptr;
  Session s([&](Server& server) { index = HeldIndex::install(server); });
  s.initialize();
  s.prepareEditWorkspace(true);
  s.shared.workspaceLock->write([&](const cursiv::CancellationToken&) {
    s.shared.documentBuilder->resetToState(
        *s.shared.documents->getDocument("untitled:two"),
        cursiv::DocumentState::Changed);
  });
  index->heldUri = "untitled:two";
  index->armed = true;
  s.edit(2, "datatype One");
  s.request(2, "textDocument/documentSymbol",
            R"({"textDocument":{"uri":"untitled:one"}})");
  index->indexing.wait();
  auto pending = s.answer();
  CHECK(pending.wait_for(1s) == std::future_status::ready);
  CHECK(s.exit() == 1);
  CHECK(index->cut);
  const auto response = pending.get();
  CHECK(response.result.has_value() && response.result->isArray() &&
        response.result->array().size() == 1);
}

// An edit that cannot be read leaves the build before it run to its end.
void an_unreadable_edit_does_not_cut_the_build_before_it() {
  Session s(
      [](Server& server) {
        (void)HeldIndex::install(server);
        answer_at_a_state(server);
      },
      cursiv::DocumentState::Parsed);
  s.initialize();
  s.prepareEditWorkspace(false);
  s.edit(2, "datatype One");
  s.held->reached.wait();
  const int cancels = s.lock->cancels;
  s.notify("textDocument/didChange",
           R"({"textDocument":{"uri":"untitled:one","version":3}})");
  // Refused once the server has read the edit.
  s.request(2, "initialize");
  CHECK(error_code(s.answer().get()) == -32600);
  CHECK(s.lock->cancels == cancels);
  s.held->release.count_down();
  s.askAt(3, cursiv::DocumentState::Validated);
  auto pending = s.answer();
  CHECK(pending.wait_for(10s) == std::future_status::ready);
  CHECK(s.exit() == 1);
  CHECK(!pending.get().error.has_value());
}

// `shutdown` cuts the build in flight, drops the settings queued behind it and
// cancels the request that waits for it.
void shutdown_cuts_the_build_in_flight() {
  HeldIndex* index = nullptr;
  Session s([&](Server& server) {
    index = HeldIndex::install(server);
    answer_at_a_state(server);
  });
  s.initialize();
  s.prepareEditWorkspace(true);
  index->armed = true;
  s.edit(2, "y");
  index->indexing.wait();
  s.askAt(2, cursiv::DocumentState::Validated);
  s.notify("workspace/didChangeConfiguration",
           R"({"settings":{"test":{"state":"changed"}}})");
  const int cancels = s.lock->cancels;
  s.request(3, "shutdown");
  for (int i = 0; i != 2; ++i) {
    const auto reply = s.answer().get();
    const bool ofShutdown = reply.id == 3;
    CHECK(error_code(reply) == (ofShutdown ? 0 : -32800));
  }
  // Before `exit`, which would cut it too.
  CHECK(s.lock->cancels == cancels + 1);
  CHECK(s.exit() == 0);
  CHECK(index->cut);
  const auto document = s.shared.documents->getDocument("untitled:one");
  CHECK(document != nullptr && document->textDocument().getText() == "y" &&
        document->state.load() < cursiv::DocumentState::Validated);
  CHECK(!s.shared.configurationProvider->getConfiguration("test", "state")
             .has_value());
}

// A task already running at `shutdown` starts its write after it: that write is
// cut too.
void shutdown_cuts_a_write_that_starts_after_it() {
  std::latch replying{1};
  std::latch release{1};
  std::latch written{1};
  Session s([](Server& server) {
    (void)support::add_workspace<cursiv::LspServices>(server.shared);
  });
  s.initialize();
  s.prepareEditWorkspace(false);
  s.shared.languageClient->sendRequest(
      "x/ask", cursiv::JsonValue::Object{}, [&](cursiv::JsonValue) {
        replying.count_down();
        release.wait();
        s.shared.workspaceLock->write(
            [&](const cursiv::CancellationToken& token) {
              const std::string_view uri = "untitled:one";
              s.shared.documentBuilder->update({&uri, 1}, {}, token);
            });
        written.count_down();
      });
  s.reply(s.sent(), "yes");
  replying.wait();
  s.request(2, "shutdown");
  CHECK(!s.answer().get().error.has_value());
  release.count_down();
  written.wait();
  const auto document = s.shared.documents->getDocument("untitled:one");
  CHECK(document != nullptr &&
        document->state.load() < cursiv::DocumentState::Validated);
  CHECK(s.exit() == 0);
}

// Work that cannot be cut does not hold back the answer to `shutdown`.
void shutdown_does_not_wait_for_a_build() {
  Session s({}, cursiv::DocumentState::Validated);
  s.initialize();
  s.edit(2, "y");
  s.held->reached.wait();
  s.request(2, "shutdown");
  auto pending = s.answer();
  CHECK(pending.wait_for(2s) == std::future_status::ready);
  s.held->release.count_down();
  CHECK(!pending.get().error.has_value());
  CHECK(s.exit() == 0);
}

// The language's own notifications still run before `shutdown` is answered, on
// the workspace the edits before them built.
void shutdown_finishes_the_languages_notifications() {
  std::string seen;
  Session s([&](Server& server) {
    (void)support::add_workspace<cursiv::LspServices>(server.shared);
    answer_at_a_state(server);
    server.onNotification("x/saved", [&](const cursiv::JsonValue&) {
      const auto document =
          server.shared.documents->getDocument("untitled:one");
      if (document->state.load() == cursiv::DocumentState::Validated)
        seen = document->textDocument().getText();
    });
  });
  s.initialize();
  s.prepareEditWorkspace(false);
  std::latch updating{1};
  std::latch release{1};
  const support::Listening listening(*s.shared.documentBuilder,
                                     {.update = [&](auto, auto) {
                                       updating.count_down();
                                       release.wait();
                                     }});
  s.edit(2, "y");
  updating.wait();
  s.notify("x/saved");
  s.askAt(2, cursiv::DocumentState::Validated);
  s.request(3, "shutdown");
  // `shutdown` cancels the request, then waits for the notification.
  auto pending = s.answer();
  CHECK(pending.wait_for(2s) == std::future_status::ready);
  release.count_down();
  const auto reply = pending.get();
  CHECK(reply.id == 2 && error_code(reply) == -32800);
  CHECK(!s.answer().get().error.has_value());
  CHECK(seen == "y");
  CHECK(s.exit() == 0);
}

// A save that runs is not cut by the edit that follows, nor is what it builds.
void an_edit_leaves_a_running_save_alone() {
  std::latch saving{1};
  std::latch release{1};
  bool cut = true;
  auto built = cursiv::DocumentState::Changed;
  Session s([&](Server& server) {
    (void)support::add_workspace<cursiv::LspServices>(server.shared);
    const cursiv::SharedLspServices& shared = server.shared;
    server.onNotification("x/saved", [&](const cursiv::JsonValue&) {
      shared.workspaceLock->write([&](const cursiv::CancellationToken& token) {
        saving.count_down();
        release.wait();
        cut = token.stop_requested();
        const auto document = shared.documents->getDocument("untitled:one");
        shared.documentBuilder->resetToState(*document,
                                             cursiv::DocumentState::Changed);
        shared.documentBuilder->update({}, {}, token);
        built = document->state.load();
      });
    });
  });
  s.initialize();
  s.prepareEditWorkspace(false);
  s.notify("x/saved");
  saving.wait();
  s.edit(2, "datatype Y");
  // Refused once the edit before it has been read.
  s.request(2, "initialize");
  CHECK(error_code(s.answer().get()) == -32600);
  release.count_down();
  CHECK(s.shutDown() == 0);
  CHECK(!cut);
  CHECK(built == cursiv::DocumentState::Validated);
}

void shutdown_waits_for_a_running_save() {
  std::latch saving{1};
  std::latch release{1};
  std::atomic<bool> saved{false};
  Session s([&](Server& server) {
    server.onNotification("x/saved", [&](const cursiv::JsonValue&) {
      saving.count_down();
      release.wait();
      std::this_thread::sleep_for(50ms);
      saved = true;
    });
  });
  s.initialize();
  s.notify("x/saved");
  saving.wait();
  s.request(2, "shutdown");
  auto pending = s.answer();
  CHECK(pending.wait_for(100ms) == std::future_status::timeout);
  release.count_down();
  CHECK(!pending.get().error.has_value());
  CHECK(saved);
  CHECK(s.exit() == 0);
}

void shutdown_cancels_a_running_request() {
  std::latch computing{1};
  Session s([&](Server& server) {
    server.onRequest("x/long", [&](const cursiv::JsonValue& value,
                                   const cursiv::CancellationToken& token) {
      computing.count_down();
      for (int i = 0; i < 1500 && !token.stop_requested(); ++i)
        std::this_thread::sleep_for(1ms);
      return value;
    });
  });
  s.initialize();
  s.request(2, "x/long");
  computing.wait();
  s.request(3, "shutdown");
  for (int i = 0; i < 2; ++i) {
    const auto reply = s.answer().get();
    CHECK(reply.id == 2 ? error_code(reply) == -32800
                        : !reply.error.has_value());
  }
  CHECK(s.exit() == 0);
}

void a_request_id_in_use_is_refused() {
  std::latch release{1};
  Session s([&](Server& server) {
    server.onRequest("x/hold", [&](const cursiv::JsonValue& value,
                                   const cursiv::CancellationToken&) {
      release.wait();
      return value;
    });
  });
  s.initialize();
  s.request(2, "x/hold");
  s.request(2, "x/hold");
  auto pending = s.answer();
  const bool refused = pending.wait_for(2s) == std::future_status::ready;
  release.count_down();
  CHECK(refused && error_code(pending.get()) == -32600);
  if (refused) CHECK(!s.answer().get().error.has_value());
  CHECK(s.shutDown() == 0);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  custom_methods_reach_the_language();
  custom_messages_wait_for_the_session();
  queued_edits_leave_their_builds_to_the_last();
  a_save_between_two_edits_sees_the_first_one_built();
  a_malformed_message_does_not_end_the_session();
  an_edit_cuts_the_content_phase_in_flight();
  a_build_cut_for_nothing_is_finished();
  an_outline_does_not_wait_for_the_other_documents();
  a_ready_answer_passes_the_ones_that_wait();
  a_failure_of_any_kind_is_answered();
  a_retried_initialize_keeps_only_its_own_shapes();
  an_answer_computing_as_the_stream_dies_reads_a_live_session();
  a_message_on_the_wire_is_well_formed();
  file_operations_announced_at_the_handshake_are_routed();
  shutdown_obeys_the_handshake();
  shutdown_cuts_the_build_in_flight();
  shutdown_cuts_a_write_that_starts_after_it();
  shutdown_does_not_wait_for_a_build();
  shutdown_finishes_the_languages_notifications();
  answers_take_the_shapes_the_client_reads();
  cancellation_does_not_wait_for_an_earlier_notification();
  exit_cancels_a_request_behind_a_dropped_notification();
  a_client_gone_mid_request_ends_the_session();
  a_session_ends_while_a_write_waits_for_a_read();
  a_notification_does_not_cancel_its_own_write();
  a_request_does_not_wait_for_the_validation_before_it();
  a_request_does_not_wait_for_a_client_reply_before_it();
  an_edit_during_the_scan_cuts_the_initial_build();
  a_custom_notification_holds_the_requests_behind_it();
  a_cut_edit_releases_the_requests_behind_it();
  an_unreadable_edit_does_not_cut_the_build_before_it();
  an_edit_leaves_a_running_save_alone();
  shutdown_waits_for_a_running_save();
  shutdown_cancels_a_running_request();
  a_request_id_in_use_is_refused();
  return cursiv::test::report("LanguageServerRuntime_test");
}
