#include "cursiv/runtime/LanguageServerRuntime.hpp"

#include <lsp/error.h>
#include <lsp/io/standard_io.h>
#include <lsp/io/stream.h>
#include <lsp/json/json.h>
#include <lsp/request_result.h>
#include <lsp/server_endpoint.h>
#include <lsp/task_function.h>
#include <signal.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <exception>
#include <functional>
#include <future>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/McpServer.hpp"
#include "cursiv/McpService.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/runtime/ServerEndpointLanguageClient.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/FileOperationHandler.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "cursiv/workspace/WorkspaceManager.hpp"
#include "lsp/types.h"

namespace cursiv {

namespace {

[[noreturn]] void throw_request_cancelled() {
  throw lsp::RequestError(lsp::MessageError::RequestCancelled,
                          "Request cancelled");
}

// A write to a closed pipe must fail with an io error, not kill the process by
// SIGPIPE. WASI has no signals and already returns the error.
void ignore_sigpipe_process_wide() {
#if defined(SIGPIPE) && !defined(__wasi__)
  static const bool ignored = []() {
    std::signal(SIGPIPE, SIG_IGN);
    return true;
  }();
  (void)ignored;
#endif
}

// A queued task has no reply to carry its failure: the observability sink is
// told, and the session goes on.
void say_notification_threw(SharedCoreServices& shared, std::string_view method,
                            const std::exception_ptr& failure) noexcept {
  try {
    std::string what = "unknown exception";
    try {
      std::rethrow_exception(failure);
    } catch (const std::exception& thrown) {
      what = thrown.what();
    } catch (...) {  // NOLINT(bugprone-empty-catch): `what` already says it
    }
    shared.observabilitySink->publish(
        {.severity = ObservationSeverity::Warning,
         .code = ObservationCode::NotificationThrew,
         .message = std::string(method) + " threw: " + what,
         .uri = {},
         .languageId = {}});
  } catch (...) {  // NOLINT(bugprone-empty-catch): nothing left to tell it to
  }
}

// Declared before the endpoint and installed after it: the pool's threads
// write through this client, so it is removed only once they are joined.
class LanguageClientGuard {
 public:
  explicit LanguageClientGuard(SharedLspServices& shared) noexcept
      : _shared(shared) {}
  LanguageClientGuard(const LanguageClientGuard&) = delete;
  LanguageClientGuard& operator=(const LanguageClientGuard&) = delete;
  ~LanguageClientGuard() {
    try {
      if (_shared.configurationProvider != nullptr)
        _shared.configurationProvider->initialized(nullptr);
    } catch (...) {  // NOLINT(bugprone-empty-catch): the session is over
      // A provider that fails to detach has nobody left to tell; the client
      // goes all the same.
    }
    _shared.languageClient = {};
  }

  void install(lsp::ServerEndpoint& endpoint,
               ServerEndpointLanguageClient::Defer defer) {
    _shared.languageClient = std::make_unique<ServerEndpointLanguageClient>(
        endpoint, std::move(defer));
  }

 private:
  SharedLspServices& _shared;
};

// The workspace writer: notifications and the client's replies run here in
// order, off the read loop. Past the scan, a newer update supersedes an older
// one's build but not its change.
class NotificationQueue {
 public:
  explicit NotificationQueue(SharedCoreServices& shared)
      : _shared(shared),
        _lock(*shared.workspaceLock),
        _manager(shared.workspaceManager.get()) {
    _worker = std::jthread([this] { run(); });
  }
  NotificationQueue(const NotificationQueue&) = delete;
  NotificationQueue& operator=(const NotificationQueue&) = delete;
  ~NotificationQueue() { stop(); }

  // What has been posted and applied: a request records the first on the read
  // loop, in the client's order, and waits for the second before it reads.
  [[nodiscard]] std::uint64_t posted() const {
    const std::scoped_lock lock(_m);
    return _posted;
  }

  void wait_applied(std::uint64_t upTo, const CancellationToken& token) {
    std::unique_lock lock(_m);
    // Requests normally find their predecessors applied. Only a pending wait
    // needs to register with the cancellation token.
    if (!_stopped && _applied < upTo)
      _cv.wait(lock, token, [&]() { return _stopped || _applied >= upTo; });
    if (_stopped || token.stop_requested()) throw_request_cancelled();
  }

  // A build phase was announced: the running task counts as applied if it is an
  // update and the build is its own, on this queue's thread.
  void mark_running_applied() {
    {
      const std::scoped_lock lock(_m);
      if (std::this_thread::get_id() != _workerId || !_running ||
          !_runningUpdate || _applied > _served)
        return;
      _applied = _served + 1;
    }
    _cv.notify_all();
  }

  // The running update's write has announced it: with another update queued
  // behind, it cancels its own write, past its change.
  void supersede_running() {
    {
      const std::scoped_lock lock(_m);
      if (std::this_thread::get_id() != _workerId || !_running ||
          !_runningUpdate || std::ranges::none_of(_tasks, [](const Task& t) {
            return t.kind == Kind::Update;
          }))
        return;
    }
    if (scanned()) _lock.cancelWrite();
  }

  // What a task is to the requests behind it: a `Write` is waited for to its
  // end, an `Update` (a document update, or the scan) to its build's first
  // phase, and a client's `Reply` not at all.
  enum class Kind : std::uint8_t { Write, Update, Reply };

  // Past the scan, an update cancels the write in flight. `method` names the
  // task to the sink and outlives the session.
  void post(std::string_view method, std::function<void()> task, Kind kind) {
    // The task's place is made first and moved in without allocating: an
    // update refused for want of memory cancels nothing.
    std::list<Task> place;
    place.emplace_back(std::move(task), method, kind);
    // Cancel before publishing: once queued, this task may already be the
    // latest writer, even before notify_all. Cancellation runs callbacks, so
    // it must also stay outside the queue mutex.
    if (kind == Kind::Update && scanned()) _lock.cancelWrite();
    {
      const std::scoped_lock lock(_m);
      if (_stopped) return;
      _tasks.splice(_tasks.end(), place);
      if (kind != Kind::Reply) ++_posted;
    }
    _cv.notify_all();
  }

  // Returns once every posted task has run.
  void drain() {
    std::unique_lock lock(_m);
    _cv.wait(lock, [this]() { return _tasks.empty() && !_running; });
  }

  // Cuts the task in flight at its next check and drops the rest.
  void stop() {
    {
      const std::scoped_lock lock(_m);
      if (_stopped) return;
      _stopped = true;
      _tasks.clear();
    }
    _cv.notify_all();
    _lock.cancelWrite();
    if (_worker.joinable()) _worker.join();
  }

 private:
  [[nodiscard]] bool scanned() const {
    if (_manager == nullptr) return true;
    return _manager->isReady();
  }

  void run() {
    {
      const std::scoped_lock lock(_m);
      _workerId = std::this_thread::get_id();
    }
    for (;;) {
      std::function<void()> task;
      std::string_view method;
      bool counted = true;
      {
        std::unique_lock lock(_m);
        // `_stopped` is published under the mutex: a stop told only by a flag
        // set outside it could notify between this test and the wait, and the
        // worker would sleep through it while `stop` joins.
        _cv.wait(lock, [&]() { return _stopped || !_tasks.empty(); });
        if (_tasks.empty()) return;
        task = std::move(_tasks.front().run);
        method = _tasks.front().method;
        _runningUpdate = _tasks.front().kind == Kind::Update;
        counted = _tasks.front().kind != Kind::Reply;
        _tasks.pop_front();
        _running = true;
      }
      try {
        task();
      } catch (const OperationCancelled&) {  // NOLINT(bugprone-empty-catch)
      } catch (...) {
        say_notification_threw(_shared, method, std::current_exception());
      }
      {
        const std::scoped_lock lock(_m);
        _running = false;
        // A task with no build phase -- one with no write, or one cut short
        // before its build announced anything -- counts as applied here.
        if (counted) _applied = std::max(_applied, ++_served);
      }
      _cv.notify_all();
    }
  }

  SharedCoreServices& _shared;
  WorkspaceLock& _lock;
  const WorkspaceManager* _manager;
  mutable std::mutex _m;
  struct Task {
    std::function<void()> run;
    std::string_view method;
    Kind kind;
  };
  // Counted without the client's replies. `_served <= _applied <= _posted`:
  // the running task may already be applied.
  std::uint64_t _posted = 0;
  std::uint64_t _served = 0;
  std::uint64_t _applied = 0;
  std::condition_variable_any _cv;
  std::list<Task> _tasks;
  bool _running = false;
  bool _runningUpdate = false;
  std::thread::id _workerId;
  bool _stopped = false;
  std::jthread _worker;
};

// Tells the queue what the running task's build announces on the writing
// thread: its update, which may leave its build to a queued one, and each
// phase, which marks it applied. Registered before any notification runs.
class QueueBuildListener final : public DocumentUpdateListener,
                                 public BuildPhaseListener {
 public:
  QueueBuildListener(DocumentBuilder& builder, NotificationQueue& queue)
      : _builder(builder), _queue(queue) {
    _builder.addBuildPhaseListener(*this);
    try {
      _builder.addDocumentUpdateListener(*this);
    } catch (...) {
      _builder.removeBuildPhaseListener(*this);
      throw;
    }
  }
  QueueBuildListener(const QueueBuildListener&) = delete;
  QueueBuildListener& operator=(const QueueBuildListener&) = delete;
  ~QueueBuildListener() override {
    _builder.removeDocumentUpdateListener(*this);
    _builder.removeBuildPhaseListener(*this);
  }

  void onUpdate(std::span<const std::string_view>,
                std::span<const std::string_view>) override {
    _queue.supersede_running();
  }
  void onBuildPhase(DocumentState, std::span<Document* const>,
                    const CancellationToken&) override {
    _queue.mark_running_applied();
  }

 private:
  DocumentBuilder& _builder;
  NotificationQueue& _queue;
};

// The requests handed to the endpoint's pool and not yet over: a clean
// shutdown waits for them instead of letting the endpoint stop them.
class PendingRequests {
 public:
  void enter() {
    const std::scoped_lock lock(_m);
    ++_count;
  }

  void leave() {
    {
      const std::scoped_lock lock(_m);
      --_count;
    }
    _cv.notify_all();
  }

  void drain() {
    std::unique_lock lock(_m);
    _cv.wait(lock, [this]() { return _count == 0; });
  }

 private:
  std::mutex _m;
  std::condition_variable _cv;
  std::size_t _count = 0;
};

// A request's place among the pending ones, held by the task that answers it:
// given back however the task ends, run or dropped unrun by the endpoint.
class PendingGuard {
 public:
  explicit PendingGuard(PendingRequests& requests) : _requests(&requests) {
    requests.enter();
  }
  PendingGuard(PendingGuard&& other) noexcept
      : _requests(std::exchange(other._requests, nullptr)) {}
  PendingGuard(const PendingGuard&) = delete;
  PendingGuard& operator=(const PendingGuard&) = delete;
  PendingGuard& operator=(PendingGuard&&) = delete;
  ~PendingGuard() {
    if (_requests != nullptr) _requests->leave();
  }

 private:
  PendingRequests* _requests;
};

// The shapes of the answers a client reads, as its `initialize` says.
struct ClientShapes {
  bool definitionLinks = false;
  bool declarationLinks = false;
  bool typeDefinitionLinks = false;
  bool implementationLinks = false;
  bool hierarchicalSymbols = false;
  bool codeActionLiterals = false;
};

ClientShapes client_shapes(const lsp::InitializeParams& params) {
  ClientShapes shapes;
  if (!params.capabilities.textDocument.has_value()) return shapes;
  const auto& text = *params.capabilities.textDocument;
  shapes.definitionLinks =
      text.definition && text.definition->linkSupport.value_or(false);
  shapes.declarationLinks =
      text.declaration && text.declaration->linkSupport.value_or(false);
  shapes.typeDefinitionLinks =
      text.typeDefinition && text.typeDefinition->linkSupport.value_or(false);
  shapes.implementationLinks =
      text.implementation && text.implementation->linkSupport.value_or(false);
  shapes.hierarchicalSymbols =
      text.documentSymbol &&
      text.documentSymbol->hierarchicalDocumentSymbolSupport.value_or(false);
  shapes.codeActionLiterals =
      text.codeAction && text.codeAction->codeActionLiteralSupport.has_value();
  return shapes;
}

struct Session {
  lsp::ServerEndpoint& endpoint;
  LanguageServer& server;
  NotificationQueue& queue;
  PendingRequests& pending;
  // Read at each failure, never kept: a host may install another sink.
  SharedCoreServices& shared;
  ClientShapes& shapes;
  bool shutdownRequested = false;
};

// Stop the producer before destroying the endpoint: its builds publish
// through the client, which writes through the endpoint.
struct StopNotifications {
  NotificationQueue& queue;
  ~StopNotifications() { queue.stop(); }
};

// The prologue runs on the read loop; the body is queued, as an update when
// `update` is set. `method` names it to the sink and outlives the session: a
// protocol name, or a custom handler's key.
template <class Call>
auto notification(Session& session, std::string_view method, bool update,
                  Call call) {
  return [&queue = session.queue, &shared = session.shared, method, update,
          call = std::move(call)](auto&& params) {
    // Posted here, on the read loop, where the client's order is known: a
    // request sent behind it must wait for its change.
    try {
      queue.post(
          method,
          [call, params = std::forward<decltype(params)>(params)]() mutable {
            call(params);
          },
          update ? NotificationQueue::Kind::Update
                 : NotificationQueue::Kind::Write);
    } catch (...) {
      // Never queued, so never run: the sink is told of it as of a body that
      // failed.
      say_notification_threw(shared, method, std::current_exception());
    }
  };
}

// The endpoint answers a `std::exception` as an error and lets anything else
// end the process: a failure of another kind is answered as an internal error.
[[noreturn]] void throw_unknown_failure() {
  throw lsp::RequestError(lsp::MessageError::InternalError,
                          "unknown exception");
}

// A cancelled request answers `RequestCancelled` however the cancellation
// surfaced: a half-computed result is never sent as an answer.
template <class Result, class Call, class Params>
Result serve(NotificationQueue& queue, std::uint64_t behind,
             const CancellationToken& token, Call& call, Params&& params) {
  queue.wait_applied(behind, token);
  try {
    Result result = call(std::forward<Params>(params), token);
    if (token.stop_requested()) throw_request_cancelled();
    return result;
  } catch (const OperationCancelled&) {
    throw_request_cancelled();
  } catch (const std::exception&) {
    throw;
  } catch (...) {
    throw_unknown_failure();
  }
}

// Every request leaves the read loop -- lifecycle refusals are the endpoint's
// hook, before this -- for the endpoint's pool, so the loop goes read the next
// message, which may be the `$/cancelRequest` that stops this one's token.
template <class Call>
auto request(Session& session, Call call) {
  return [&session, call = std::move(call)](auto&& params) {
    using Params = std::remove_cvref_t<decltype(params)>;
    using Result =
        std::invoke_result_t<Call&, Params&&, const CancellationToken&>;
    // The notifications this request stands behind, counted here because
    // here is where the client's order still is: the body runs later, and
    // a document update served after it would answer the reading before.
    const std::uint64_t behind = session.queue.posted();
    auto task = lsp::TaskFunction<Result>(
        [&queue = session.queue, guard = PendingGuard(session.pending), call,
         behind, token = lsp::RequestContext::get().stopToken(),
         params = std::forward<decltype(params)>(params)]() mutable {
          return serve<Result>(queue, behind, token, call, std::move(params));
        });
    return lsp::RequestResult<Result>(std::move(task));
  };
}

// Forward a service result into the nullable result type defined by the
// protocol.
template <class Result, auto method>
auto request(Session& session) {
  return request(session,
                 [&server = session.server](const auto& params,
                                            const CancellationToken& token) {
                   auto value = (server.*method)(params, token);
                   Result result;
                   if constexpr (requires { value.has_value(); }) {
                     if (value) result.emplace(std::move(*value));
                   } else {
                     result.emplace(std::move(value));
                   }
                   return result;
                 });
}

template <auto method>
auto notification(Session& session, std::string_view name, bool update) {
  return notification(session, name, update,
                      [&server = session.server](const auto& params) {
                        (server.*method)(params);
                      });
}

void add_lifecycle_handlers(Session& session, SharedCoreServices& shared) {
  lsp::ServerEndpoint& endpoint = session.endpoint;
  LanguageServer& server = session.server;
  // The shapes are the accepted attempt's: a refused `initialize` may be
  // tried again, and leaves nothing of its own behind.
  endpoint.onInitialize(
      [&session, &server](const lsp::InitializeParams& params) {
        const ClientShapes shapes = client_shapes(params);
        try {
          lsp::InitializeResult result = server.initialize(params);
          session.shapes = shapes;
          return result;
        } catch (const std::exception&) {
          throw;
        } catch (...) {
          throw_unknown_failure();
        }
      });

  // The workspace scan is an update: a request behind it waits for the scan,
  // not for the initial build's later phases.
  endpoint.onInitialized(notification(
      session, lsp::notifications::Initialized::Method, true,
      [&server](const lsp::InitializedParams&) { server.initialized(); }));

  // Every queued notification runs, then an empty build publishes every state
  // a cut build did not, so each waiter learns its answer.
  endpoint.onShutdown([&session, &shared]() {
    session.shutdownRequested = true;
    session.queue.post(
        lsp::requests::Shutdown::Method,
        [&shared]() {
          shared.workspaceLock->write(
              [&](const CancellationToken& token) {
                shared.documentBuilder->build({}, token);
              },
              WorkspaceLock::WriteMode::Protected);
        },
        NotificationQueue::Kind::Write);
    session.queue.drain();
    return nullptr;
  });

  endpoint.onExit([] { /* the hook alone ends the loop */ });
}

lsp::TextDocumentDefinitionResult navigation_result(
    std::vector<lsp::LocationLink> links, bool linkSupport,
    const CancellationToken& token) {
  lsp::TextDocumentDefinitionResult result;
  if (linkSupport) {
    result = std::move(links);
  } else {
    std::vector<lsp::Location> locations;
    locations.reserve(links.size());
    for (auto& link : links) {
      throwIfCancelled(token);
      locations.emplace_back(std::move(link.targetUri),
                             link.targetSelectionRange);
    }
    result = std::move(locations);
  }
  return result;
}

// The outline as a flat list, each parent before its children. A symbol keeps
// its whole range and names its parent in `containerName`. A stack, not
// recursion: an outline is as deep as the document nests.
std::vector<lsp::SymbolInformation> flat_symbols(
    const lsp::DocumentUri& uri, std::vector<lsp::DocumentSymbol> symbols,
    const CancellationToken& token) {
  constexpr auto kTopLevel = static_cast<std::size_t>(-1);
  struct Pending {
    lsp::DocumentSymbol* symbol;
    std::size_t parent;
  };
  std::vector<Pending> pending;
  pending.reserve(symbols.size());
  for (auto it = symbols.rbegin(); it != symbols.rend(); ++it) {
    throwIfCancelled(token);
    pending.push_back({std::to_address(it), kTopLevel});
  }
  std::vector<lsp::SymbolInformation> flat;
  flat.reserve(symbols.size());
  while (!pending.empty()) {
    throwIfCancelled(token);
    const Pending next = pending.back();
    pending.pop_back();
    lsp::DocumentSymbol& symbol = *next.symbol;
    lsp::SymbolInformation info;
    info.name = std::move(symbol.name);
    info.kind = symbol.kind;
    info.tags = std::move(symbol.tags);
    info.deprecated = symbol.deprecated;
    if (next.parent != kTopLevel) info.containerName = flat[next.parent].name;
    info.location = {uri, symbol.range};
    flat.push_back(std::move(info));
    if (symbol.children.has_value())
      for (auto it = symbol.children->rbegin(); it != symbol.children->rend();
           ++it) {
        throwIfCancelled(token);
        pending.push_back({std::to_address(it), flat.size() - 1});
      }
  }
  return flat;
}

void add_text_document_handlers(Session& session) {
  lsp::ServerEndpoint& endpoint = session.endpoint;
  LanguageServer& server = session.server;
  endpoint.onTextDocumentDidOpen(notification<&LanguageServer::didOpen>(
      session, lsp::notifications::TextDocumentDidOpen::Method, true));

  endpoint.onTextDocumentDidChange(notification<&LanguageServer::didChange>(
      session, lsp::notifications::TextDocumentDidChange::Method, true));

  endpoint.onTextDocumentDidClose(notification<&LanguageServer::didClose>(
      session, lsp::notifications::TextDocumentDidClose::Method, true));

  // A save moves no text: the two notifications are not document updates.
  endpoint.onTextDocumentWillSave(notification<&LanguageServer::willSave>(
      session, lsp::notifications::TextDocumentWillSave::Method, false));

  endpoint.onTextDocumentDidSave(notification<&LanguageServer::didSave>(
      session, lsp::notifications::TextDocumentDidSave::Method, false));

  // The array arm, empty and not null: the client saves either way.
  endpoint.onTextDocumentWillSaveWaitUntil(
      request<lsp::TextDocumentWillSaveWaitUntilResult,
              &LanguageServer::willSaveWaitUntil>(session));

  // A notebook's cells are documents, so the three notifications that move
  // them are document updates.
  endpoint.onNotebookDocumentDidOpen(
      notification<&LanguageServer::didOpenNotebookDocument>(
          session, lsp::notifications::NotebookDocumentDidOpen::Method, true));

  endpoint.onNotebookDocumentDidChange(
      notification<&LanguageServer::didChangeNotebookDocument>(
          session, lsp::notifications::NotebookDocumentDidChange::Method,
          true));

  endpoint.onNotebookDocumentDidSave(
      notification<&LanguageServer::didSaveNotebookDocument>(
          session, lsp::notifications::NotebookDocumentDidSave::Method, false));

  endpoint.onNotebookDocumentDidClose(
      notification<&LanguageServer::didCloseNotebookDocument>(
          session, lsp::notifications::NotebookDocumentDidClose::Method, true));

  // The hierarchical answer for a client that reads it; any other client gets
  // the flat `SymbolInformation` list.
  endpoint.onTextDocumentDocumentSymbol(
      request(session, [&server, &shapes = session.shapes](
                           const lsp::DocumentSymbolParams& params,
                           const CancellationToken& token) {
        lsp::TextDocumentDocumentSymbolResult result;
        std::vector<lsp::DocumentSymbol> symbols =
            server.documentSymbol(params, token);
        if (shapes.hierarchicalSymbols)
          result = std::move(symbols);
        else
          result =
              flat_symbols(params.textDocument.uri, std::move(symbols), token);
        return result;
      }));

  // Keep the richer links only when the client supports them.
  endpoint.onTextDocumentDefinition(request(
      session,
      [&server, &shapes = session.shapes](const lsp::DefinitionParams& params,
                                          const CancellationToken& token) {
        return navigation_result(server.definition(params, token),
                                 shapes.definitionLinks, token);
      }));

  endpoint.onTextDocumentDeclaration(request(
      session,
      [&server, &shapes = session.shapes](const lsp::DeclarationParams& params,
                                          const CancellationToken& token) {
        return navigation_result(server.declaration(params, token),
                                 shapes.declarationLinks, token);
      }));

  endpoint.onTextDocumentTypeDefinition(
      request(session, [&server, &shapes = session.shapes](
                           const lsp::TypeDefinitionParams& params,
                           const CancellationToken& token) {
        return navigation_result(server.typeDefinition(params, token),
                                 shapes.typeDefinitionLinks, token);
      }));

  endpoint.onTextDocumentImplementation(
      request(session, [&server, &shapes = session.shapes](
                           const lsp::ImplementationParams& params,
                           const CancellationToken& token) {
        return navigation_result(server.implementation(params, token),
                                 shapes.implementationLinks, token);
      }));

  // The array arm, empty and not null: an empty list is "nothing names
  // this", while null reads as "the server could not answer".
  endpoint.onTextDocumentReferences(
      request<lsp::TextDocumentReferencesResult, &LanguageServer::references>(
          session));

  endpoint.onTextDocumentDocumentHighlight(
      request<lsp::TextDocumentDocumentHighlightResult,
              &LanguageServer::documentHighlight>(session));

  // Null is the protocol's "this cannot be renamed": the editor shows
  // its own message. The other two arms -- a placeholder, a default --
  // would both promise a rename this server may refuse.
  endpoint.onTextDocumentPrepareRename(
      request<lsp::TextDocumentPrepareRenameResult,
              &LanguageServer::prepareRename>(session));

  // Null again for a refused rename: a client with no edit applies
  // nothing, with no message worth an error's interruption.
  endpoint.onTextDocumentRename(
      request<lsp::TextDocumentRenameResult, &LanguageServer::rename>(session));

  endpoint.onTextDocumentSemanticTokensFull(
      request<lsp::TextDocumentSemanticTokensFullResult,
              &LanguageServer::semanticTokensFull>(session));

  endpoint.onTextDocumentSemanticTokensRange(
      request<lsp::TextDocumentSemanticTokensRangeResult,
              &LanguageServer::semanticTokensRange>(session));

  endpoint.onTextDocumentSemanticTokensFullDelta(
      request<lsp::TextDocumentSemanticTokensFullDeltaResult,
              &LanguageServer::semanticTokensFullDelta>(session));

  endpoint.onTextDocumentInlayHint(
      request<lsp::TextDocumentInlayHintResult, &LanguageServer::inlayHint>(
          session));

  endpoint.onTextDocumentFoldingRange(
      request<lsp::TextDocumentFoldingRangeResult,
              &LanguageServer::foldingRange>(session));

  endpoint.onTextDocumentSelectionRange(
      request<lsp::TextDocumentSelectionRangeResult,
              &LanguageServer::selectionRange>(session));

  // Null is the protocol's "nothing to show", and the default of the
  // result: a position on no documented word leaves it untouched.
  endpoint.onTextDocumentHover(
      request<lsp::TextDocumentHoverResult, &LanguageServer::hover>(session));

  // The list form: `isIncomplete` makes the next keystroke ask again rather
  // than filter what it already has.
  endpoint.onTextDocumentCompletion(
      request<lsp::TextDocumentCompletionResult, &LanguageServer::completion>(
          session));

  // Null when there is no signature under the caret: the popup closes rather
  // than showing an empty frame.
  endpoint.onTextDocumentSignatureHelp(
      request<lsp::TextDocumentSignatureHelpResult,
              &LanguageServer::signatureHelp>(session));

  // Null when there is nothing to offer: an empty array still draws a lightbulb
  // on some clients. A client without code action literals gets the actions
  // that are a bare command, as commands.
  endpoint.onTextDocumentCodeAction(request(
      session,
      [&server, &shapes = session.shapes](const lsp::CodeActionParams& params,
                                          const CancellationToken& token) {
        lsp::TextDocumentCodeActionResult result;
        std::vector<lsp::CodeAction> actions = server.codeAction(params, token);
        lsp::Array<lsp::OneOf<lsp::Command, lsp::CodeAction>> encoded;
        encoded.reserve(actions.size());
        for (lsp::CodeAction& action : actions) {
          throwIfCancelled(token);
          if (shapes.codeActionLiterals)
            encoded.emplace_back(std::move(action));
          else if (action.command && !action.edit && !action.disabled)
            encoded.emplace_back(std::move(*action.command));
        }
        if (!encoded.empty()) result = std::move(encoded);
        return result;
      }));

  // Registered whether or not a provider resolves, as for symbols: an item
  // nobody deferred goes back as it came.
  endpoint.onCodeActionResolve(
      request(session, [&server](const lsp::CodeAction& params,
                                 const CancellationToken& token) {
        return server.codeActionResolve(params, token);
      }));

  // The three formatting arms answer empty as the array, not null: "no
  // edits" and "cannot format this" are the same thing to an editor,
  // and the empty list leaves the document alone.
  endpoint.onTextDocumentFormatting(
      request<lsp::TextDocumentFormattingResult, &LanguageServer::formatting>(
          session));

  endpoint.onTextDocumentRangeFormatting(
      request<lsp::TextDocumentRangeFormattingResult,
              &LanguageServer::rangeFormatting>(session));

  endpoint.onTextDocumentOnTypeFormatting(
      request<lsp::TextDocumentOnTypeFormattingResult,
              &LanguageServer::onTypeFormatting>(session));

  endpoint.onTextDocumentDocumentLink(
      request<lsp::TextDocumentDocumentLinkResult,
              &LanguageServer::documentLink>(session));

  endpoint.onTextDocumentCodeLens(
      request<lsp::TextDocumentCodeLensResult, &LanguageServer::codeLens>(
          session));
  endpoint.onCodeLensResolve(
      request(session, [&server](const lsp::CodeLens& params,
                                 const CancellationToken& token) {
        return server.codeLensResolve(params, token);
      }));

  // The two hierarchies, three arms each. The client walks the tree one level
  // at a time, so an expansion is its own request carrying the item it expands.
  endpoint.onTextDocumentPrepareCallHierarchy(
      request<lsp::TextDocumentPrepareCallHierarchyResult,
              &LanguageServer::prepareCallHierarchy>(session));

  endpoint.onCallHierarchyIncomingCalls(
      request<lsp::CallHierarchyIncomingCallsResult,
              &LanguageServer::incomingCalls>(session));

  endpoint.onCallHierarchyOutgoingCalls(
      request<lsp::CallHierarchyOutgoingCallsResult,
              &LanguageServer::outgoingCalls>(session));

  endpoint.onTextDocumentPrepareTypeHierarchy(
      request<lsp::TextDocumentPrepareTypeHierarchyResult,
              &LanguageServer::prepareTypeHierarchy>(session));

  endpoint.onTypeHierarchySupertypes(
      request<lsp::TypeHierarchySupertypesResult, &LanguageServer::supertypes>(
          session));

  endpoint.onTypeHierarchySubtypes(
      request<lsp::TypeHierarchySubtypesResult, &LanguageServer::subtypes>(
          session));

  // An unknown URI answers empty text rather than an error: the request has
  // no null arm, and "no such document" is not a protocol fault.
  endpoint.onWorkspaceTextDocumentContent(
      request(session, [&server](const lsp::TextDocumentContentParams& params,
                                 const CancellationToken& token) {
        return server.textDocumentContent(params, token)
            .value_or(lsp::TextDocumentContentResult{});
      }));
}

// The two workspace notifications. The server asks for both at
// `initialized`, so a client that refused one never sends it.
void add_workspace_handlers(Session& session) {
  lsp::ServerEndpoint& endpoint = session.endpoint;
  LanguageServer& server = session.server;
  endpoint.onWorkspaceDidChangeWatchedFiles(
      notification<&LanguageServer::didChangeWatchedFiles>(
          session, lsp::notifications::WorkspaceDidChangeWatchedFiles::Method,
          true));

  endpoint.onWorkspaceDidChangeConfiguration(
      notification<&LanguageServer::didChangeConfiguration>(
          session, lsp::notifications::WorkspaceDidChangeConfiguration::Method,
          false));

  endpoint.onWorkspaceDidChangeWorkspaceFolders(
      notification<&LanguageServer::didChangeWorkspaceFolders>(
          session,
          lsp::notifications::WorkspaceDidChangeWorkspaceFolders::Method,
          false));

  endpoint.onWorkspaceSymbol(
      request<lsp::WorkspaceSymbolResult, &LanguageServer::workspaceSymbol>(
          session));

  // Registered whether or not the provider resolves: the capability says
  // which, and a symbol nobody resolves goes back as it came.
  endpoint.onWorkspaceSymbolResolve(
      request(session, [&server](const lsp::WorkspaceSymbol& params,
                                 const CancellationToken& token) {
        return server.workspaceSymbolResolve(params, token);
      }));

  // Null is "no result", also the answer for an unknown name: a
  // command nobody registered is not worth an error across the wire.
  endpoint.onWorkspaceExecuteCommand(
      request<lsp::WorkspaceExecuteCommandResult,
              &LanguageServer::executeCommand>(session));
}

// The explorer's six, routed with a handler whatever its options: the
// handshake announces them, and a client sends only what it announced.
void add_file_operation_handlers(Session& session,
                                 const SharedLspServices& shared) {
  lsp::ServerEndpoint& endpoint = session.endpoint;
  if (shared.fileOperationHandler == nullptr) return;

  endpoint.onWorkspaceDidCreateFiles(
      notification<&LanguageServer::didCreateFiles>(
          session, lsp::notifications::WorkspaceDidCreateFiles::Method, false));

  endpoint.onWorkspaceDidRenameFiles(
      notification<&LanguageServer::didRenameFiles>(
          session, lsp::notifications::WorkspaceDidRenameFiles::Method, false));

  endpoint.onWorkspaceDidDeleteFiles(
      notification<&LanguageServer::didDeleteFiles>(
          session, lsp::notifications::WorkspaceDidDeleteFiles::Method, false));

  // Null is "nothing to change": the client moves the files with no edit
  // first.
  endpoint.onWorkspaceWillCreateFiles(
      request<lsp::WorkspaceWillCreateFilesResult,
              &LanguageServer::willCreateFiles>(session));

  endpoint.onWorkspaceWillRenameFiles(
      request<lsp::WorkspaceWillRenameFilesResult,
              &LanguageServer::willRenameFiles>(session));

  endpoint.onWorkspaceWillDeleteFiles(
      request<lsp::WorkspaceWillDeleteFilesResult,
              &LanguageServer::willDeleteFiles>(session));
}

// MCP over the LSP wire as one request: the params carry an MCP message, the
// result its response, null for a notification.
void add_mcp_tunnel(Session& session, const McpService& service) {
  auto answer = request(
      session,
      [server = std::shared_ptr<const McpServer>(service.createServer())](
          lsp::json::Value&& params, const CancellationToken& token) {
        // HTTP carries the negotiated version separately for each client.
        std::string_view version;
        auto* message = &params;
        if (params.isObject() && !params.object().contains("jsonrpc")) {
          const auto* header = params.object().find("protocolVersion");
          auto* body = params.object().find("message");
          if (header && header->isString() && body) {
            version = header->string();
            message = body;
          }
        }
        auto response = server->handle(std::move(*message), token, version);
        return std::move(response).value_or(lsp::json::Value(nullptr));
      });
  session.endpoint.onCustomRequest(
      "cursiv/mcp", [&session, answer = std::move(answer)](
                        lsp::json::Value&& params) mutable {
        // A custom method skips the endpoint's hook; the tunnel asks it the
        // same question the generated handlers do.
        session.endpoint.preMethodCall<lsp::GenericRequest>(params);
        return answer(std::move(params));
      });
}

// The one value a custom method's parameters hold: a client wraps a value that
// is no object in an array.
lsp::LSPAny one_param(lsp::LSPAny&& params) {
  if (params.isArray() && params.array().size() == 1)
    return std::move(params.array().front());
  return std::move(params);
}

// A custom method skips the endpoint's hook, as the MCP tunnel does: outside a
// session a request is refused the way the generated handlers refuse it, and a
// notification is dropped.
void add_custom_handlers(Session& session) {
  const LanguageServer::CustomHandlers& custom =
      session.server.customHandlers();
  for (const auto& [method, handler] : custom.requests) {
    auto answer =
        request(session, [handler = handler](lsp::json::Value&& params,
                                             const CancellationToken& token) {
          return handler(one_param(std::move(params)), token);
        });
    session.endpoint.onCustomRequest(
        method, [&session, answer = std::move(answer)](
                    lsp::json::Value&& params) mutable {
          session.endpoint.preMethodCall<lsp::GenericRequest>(params);
          return answer(std::move(params));
        });
  }
  for (const auto& [method, handler] : custom.notifications) {
    auto post = notification(session, method, false,
                             [handler = handler](lsp::json::Value& params) {
                               handler(one_param(std::move(params)));
                             });
    session.endpoint.onCustomNotification(
        method,
        [&session, post = std::move(post)](lsp::json::Value&& params) mutable {
          if (!session.endpoint.isInitialized() || session.shutdownRequested)
            return;
          post(std::move(params));
        });
  }
}

}  // namespace

// The endpoint's JSON writer sends each ill-formed UTF-8 part of a string as
// U+FFFD.
int startLanguageServer(SharedLspServices& shared, lsp::io::Stream& stream) {
  ignore_sigpipe_process_wide();

  // Declared before the endpoint, whose pool still serves requests as it dies:
  // they wait on the queue, read the client's shapes and leave `pending`.
  LanguageClientGuard clientGuard(shared);
  NotificationQueue queue(shared);
  // Removed after the pool and the queue are joined: no build is left to
  // announce an update or a phase to it.
  const QueueBuildListener builds(*shared.documentBuilder, queue);
  PendingRequests pending;
  ClientShapes shapes;
  lsp::ServerEndpoint endpoint(stream);
  // Requests are answered by half as many threads as the scheduler has
  // workers, rounded up, and at least one: the endpoint cannot tell, as WASI
  // reports one core.
  const std::size_t workers = shared.taskScheduler->workerCount();
  const std::size_t answering =
      std::max<std::size_t>(1, workers / 2 + workers % 2);
  endpoint.messageHandler().setMaxResponseThreads(static_cast<unsigned>(
      std::min<std::size_t>(answering, std::numeric_limits<unsigned>::max())));
  Session session{endpoint, *shared.languageServer, queue, pending, shared,
                  shapes};
  const StopNotifications stopNotifications{queue};
  clientGuard.install(endpoint, [&queue](std::function<void()> reply) {
    queue.post("the client's reply", std::move(reply),
               NotificationQueue::Kind::Reply);
  });

  add_lifecycle_handlers(session, shared);
  add_text_document_handlers(session);
  add_workspace_handlers(session);
  add_file_operation_handlers(session, shared);
  if (shared.mcpService != nullptr) add_mcp_tunnel(session, *shared.mcpService);
  add_custom_handlers(session);

  try {
    endpoint.runMessageLoop();
  } catch (...) {
    // A stream that dies ends the session as `exit` does, minus `shutdown`.
  }

  // A clean shutdown drains: the client is still reading, so answers still
  // computing are waited for. Otherwise the endpoint stops them as it dies.
  if (session.shutdownRequested) pending.drain();

  // The exit code is the protocol's: a session the client shut down first ends
  // at 0, a stream that died under it does not.
  return session.shutdownRequested ? 0 : 1;
}

int detail::run_language_server_stdio(SharedLspServices& shared) {
  return startLanguageServer(shared, lsp::io::standardIO());
}

}  // namespace cursiv
