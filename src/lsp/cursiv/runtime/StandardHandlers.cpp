#include "cursiv/runtime/StandardHandlers.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/McpServer.hpp"
#include "cursiv/McpService.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/actions/CodeLensProvider.hpp"
#include "cursiv/actions/DocumentColorProvider.hpp"
#include "cursiv/actions/DocumentLinkProvider.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/content/TextDocumentContentProvider.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/hierarchy/CallHierarchyProvider.hpp"
#include "cursiv/hierarchy/TypeHierarchyProvider.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/navigation/DeclarationProvider.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/navigation/DocumentHighlightProvider.hpp"
#include "cursiv/navigation/ImplementationProvider.hpp"
#include "cursiv/navigation/LinkedEditingRangeProvider.hpp"
#include "cursiv/navigation/ReferencesProvider.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/navigation/TypeDefinitionProvider.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/ranges/SelectionRangeProvider.hpp"
#include "cursiv/runtime/ClientSupport.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/runtime/MessageHandlers.hpp"
#include "cursiv/runtime/RequestStates.hpp"
#include "cursiv/semantic/InlayHintProvider.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/semantic/SignatureHelpProvider.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/symbols/WorkspaceSymbolProvider.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentSaveHandler.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileOperationHandler.hpp"
#include "cursiv/workspace/NotebookDocuments.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv::detail {
namespace {

// What the handlers read. A host replaces a service before the session.
struct Context {
  SharedLspServices& shared;
  const ClientSupport& client;
};

// The document a request is about: the one it names, or the one its hierarchy
// item was made from.
template <class Params>
[[nodiscard]] const std::string& uri_of(const Params& params) {
  if constexpr (requires { params.item; })
    return params.item.uri;
  else
    return params.textDocument.uri;
}

// What `read` answers with a provider of the document's language and the
// document. A language without the provider, an unknown document or a failed
// build answers `none`, never an error.
template <class Result, class Service, class Read>
Result with_provider(const Context& context, std::string_view uri,
                     ServiceRequirement requirement,
                     const CancellationToken& token,
                     std::unique_ptr<const Service> LspServices::* provider,
                     const Read& read, Result none = {}) {
  const auto answer = [&](const Document& document) -> Result {
    const auto* const services =
        dynamic_cast<const LspServices*>(document.language);
    const Service* const service =
        services != nullptr ? (services->*provider).get() : nullptr;
    return service != nullptr ? read(*service, document) : std::move(none);
  };
  return context.shared.workspaceLock->readAt(uri, requirement, answer, token)
      .value_or(std::move(none));
}

// What a provider's `method` answers on the document of `params`, called with
// what each of `taken` reads in them. Empty for a language without the
// provider.
template <class Params, class Service, class Result, class... Arguments,
          class... Taken>
Result ask(const Context& context, const Params& params,
           const CancellationToken& token, ServiceRequirement requirement,
           std::unique_ptr<const Service> LspServices::* provider,
           Result (Service::*method)(Arguments...) const, Taken... taken) {
  return with_provider<Result>(
      context, uri_of(params), requirement, token, provider,
      [&](const Service& service, const Document& document) {
        if constexpr (sizeof...(Arguments) == sizeof...(Taken) + 2)
          return (service.*method)(document, std::invoke(taken, params)...,
                                   token);
        else
          return (service.*method)(std::invoke(taken, params)..., token);
      });
}

// Registers a request that one provider answers as it is.
template <class M, class Provider, class Method, class... Taken>
void provide(MessageHandlers& handlers, const Context& context,
             ServiceRequirement requirement, Provider provider, Method method,
             Taken... taken) {
  handlers.onRequest<M>([=](const typename M::Params& params,
                            const CancellationToken& token) {
    return ask(context, params, token, requirement, provider, method, taken...);
  });
}

lsp::DefinitionRequest::Result navigation_result(
    std::vector<lsp::LocationLink> links, bool linkSupport,
    const CancellationToken& token) {
  if (linkSupport) return links;
  std::vector<lsp::Location> locations;
  locations.reserve(links.size());
  for (auto& link : links) {
    throwIfCancelled(token);
    locations.push_back({std::move(link.targetUri), link.targetSelectionRange});
  }
  return locations;
}

// The outline as a flat list, each parent before its children. A symbol keeps
// its whole range and names its parent in `containerName`. A stack, not
// recursion: an outline is as deep as the document nests.
std::vector<lsp::SymbolInformation> flat_symbols(
    const std::string& uri, std::vector<lsp::DocumentSymbol> symbols,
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

// Registers a request answered by links, for a client that reads them, or by
// locations.
template <class M, class Provider, class Method>
void navigate(MessageHandlers& handlers, const Context& context,
              ServiceRequirement requirement, Provider provider, Method method,
              bool ClientSupport::* links) {
  handlers.onRequest<M>(
      [=](const typename M::Params& params, const CancellationToken& token) {
        return navigation_result(ask(context, params, token, requirement,
                                     provider, method, &M::Params::position),
                                 context.client.*links, token);
      });
}

// Gives each document of an edit the version it has in the client, for a client
// that reads versions. Called under the read lock the edit was computed in.
void add_document_versions(const Context& context,
                           std::optional<lsp::WorkspaceEdit>& edit,
                           const CancellationToken& token) {
  if (!context.client.versionedEdits || !edit || !edit->changes ||
      edit->documentChanges)
    return;
  auto& edits = edit->documentChanges.emplace();
  edits.reserve(edit->changes->size());
  for (auto& [uri, rows] : *edit->changes) {
    throwIfCancelled(token);
    lsp::TextDocumentEdit one;
    one.textDocument.uri = uri;
    if (const auto target = context.shared.documents->getDocument(uri);
        target && target->isOpen)
      one.textDocument.version = target->textDocument().version();
    one.edits.reserve(rows.size());
    for (TextEdit& row : rows) {
      throwIfCancelled(token);
      one.edits.emplace_back(std::move(row));
    }
    edits.emplace_back(std::move(one));
  }
  edit->changes.reset();
}

// A deferred item's `data` travels in an envelope naming the document and the
// build revision it was made from: its resolve goes back to the same provider,
// which sees its own `data` again.
constexpr std::string_view kDeferredKey = "cursivResolve";

struct Deferred {
  std::string uri;
  std::uint64_t revision = 0;
  std::optional<JsonValue> data;
};

[[nodiscard]] JsonValue defer(const Document& document,
                              std::optional<JsonValue> data) {
  JsonValue::Object origin{{"uri", document.uri},
                           {"revision", document.buildRevision}};
  JsonValue::Object envelope;
  envelope.append(std::string(kDeferredKey), std::move(origin));
  if (data.has_value()) envelope.append("data", std::move(*data));
  return envelope;
}

// Empty for data no envelope holds: the item was not deferred here.
[[nodiscard]] std::optional<Deferred> deferred_origin(
    const std::optional<JsonValue>& data) {
  const JsonValue* const origin = data ? data->field(kDeferredKey) : nullptr;
  if (origin == nullptr) return std::nullopt;
  const JsonValue* const uri = origin->field("uri");
  const JsonValue* const revision = origin->field("revision");
  if (uri == nullptr || !uri->isString() || revision == nullptr ||
      !revision->isInteger())
    return std::nullopt;
  Deferred deferred{.uri = uri->string(),
                    .revision = static_cast<std::uint64_t>(revision->integer()),
                    .data = {}};
  if (const JsonValue* const own = data->field("data")) deferred.data = *own;
  return deferred;
}

// Registers the resolve of a deferred item. The item goes back to the provider
// of the document it was made from, with its own data, unless that document was
// parsed again since. Any other item comes back as it came.
template <class M, class Provider, class Method>
void resolve(MessageHandlers& handlers, const Context& context,
             ServiceRequirement requirement, Provider provider, Method method) {
  handlers.onRequest<M>(
      [=](const typename M::Params& item, const CancellationToken& token) {
        using Result = typename M::Result;
        const std::optional<Deferred> origin = deferred_origin(item.data);
        if (!origin.has_value()) return Result(item);
        return with_provider<Result>(
            context, origin->uri, requirement, token, provider,
            [&](const auto& service, const Document& document) -> Result {
              if (document.buildRevision != origin->revision) return item;
              typename M::Params asked = item;
              asked.data = origin->data;
              Result resolved =
                  (service.*method)(document, std::move(asked), token);
              if constexpr (requires { resolved.edit; })
                add_document_versions(context, resolved.edit, token);
              return resolved;
            },
            item);
      });
}

// Labels a provider's markdown as plain text, for a client that does not read
// markdown.
void as_plain_text(auto& documentation) {
  auto* const content = std::get_if<lsp::MarkupContent>(&documentation);
  if (content != nullptr && content->kind == lsp::MarkupKind::Markdown)
    content->kind = lsp::MarkupKind::PlainText;
}

[[nodiscard]] bool formats_on(const Formatter& formatter, std::string_view ch) {
  const std::optional<lsp::DocumentOnTypeFormattingOptions> options =
      formatter.formatOnTypeOptions();
  if (!options.has_value()) return false;
  if (options->firstTriggerCharacter == ch) return true;
  return options->moreTriggerCharacter.has_value() &&
         std::ranges::find(*options->moreTriggerCharacter, ch) !=
             options->moreTriggerCharacter->end();
}

// Registers a notification received by a method of one shared service, if it is
// installed.
template <class M, class Service>
void tell(MessageHandlers& handlers, const Context& context,
          NotificationKind kind,
          std::unique_ptr<Service> SharedLspServices::* installed,
          void (Service::*method)(const typename M::Params&)) {
  Service* const service = (context.shared.*installed).get();
  if (service == nullptr) return;
  handlers.onNotification<M>(
      kind, [service, method](const typename M::Params& params) {
        (service->*method)(params);
      });
}

// Registers a notification that changes what is built, received by a method of
// the server.
template <class M>
void update(MessageHandlers& handlers, const Context& context,
            void (LanguageServer::*method)(const typename M::Params&)) {
  tell<M>(handlers, context, NotificationKind::Update,
          &SharedLspServices::languageServer, method);
}

void add_notifications(MessageHandlers& handlers, const Context& context) {
  using enum NotificationKind;
  // The scan is an update: a request behind it waits for the scan, not for the
  // initial build.
  handlers.onNotification<lsp::InitializedNotification>(
      Update, [&shared = context.shared](const lsp::InitializedParams&) {
        shared.languageServer->initialized();
      });
  update<lsp::DidOpenTextDocumentNotification>(handlers, context,
                                               &LanguageServer::didOpen);
  update<lsp::DidChangeTextDocumentNotification>(handlers, context,
                                                 &LanguageServer::didChange);
  update<lsp::DidCloseTextDocumentNotification>(handlers, context,
                                                &LanguageServer::didClose);
  // The cells of a notebook are documents.
  update<lsp::DidOpenNotebookDocumentNotification>(
      handlers, context, &LanguageServer::didOpenNotebookDocument);
  update<lsp::DidChangeNotebookDocumentNotification>(
      handlers, context, &LanguageServer::didChangeNotebookDocument);
  update<lsp::DidCloseNotebookDocumentNotification>(
      handlers, context, &LanguageServer::didCloseNotebookDocument);
  update<lsp::DidChangeWatchedFilesNotification>(
      handlers, context, &LanguageServer::didChangeWatchedFiles);
  update<lsp::DidChangeWorkspaceFoldersNotification>(
      handlers, context, &LanguageServer::didChangeWorkspaceFolders);

  tell<lsp::WillSaveTextDocumentNotification>(
      handlers, context, Write, &SharedLspServices::documentSaveHandler,
      &DocumentSaveHandler::willSaveDocument);
  tell<lsp::DidSaveTextDocumentNotification>(
      handlers, context, Write, &SharedLspServices::documentSaveHandler,
      &DocumentSaveHandler::didSaveDocument);
  tell<lsp::DidSaveNotebookDocumentNotification>(
      handlers, context, Write, &SharedLspServices::notebookDocuments,
      &NotebookDocuments::didSave);
  tell<lsp::DidChangeConfigurationNotification>(
      handlers, context, Answer, &SharedLspServices::configurationProvider,
      &ConfigurationProvider::updateConfiguration);
  tell<lsp::DidCreateFilesNotification>(
      handlers, context, Write, &SharedLspServices::fileOperationHandler,
      &FileOperationHandler::didCreateFiles);
  tell<lsp::DidRenameFilesNotification>(
      handlers, context, Write, &SharedLspServices::fileOperationHandler,
      &FileOperationHandler::didRenameFiles);
  tell<lsp::DidDeleteFilesNotification>(
      handlers, context, Write, &SharedLspServices::fileOperationHandler,
      &FileOperationHandler::didDeleteFiles);
}

// The requests on a document. A list is answered empty and not null: null
// reads as "the server could not answer".
void add_document_requests(MessageHandlers& handlers, const Context& context) {
  const RequestStates& states = context.shared.requestStates;

  // The tree for a client that reads it; any other client gets the flat list.
  handlers.onRequest<lsp::DocumentSymbolRequest>(
      [context, state = states.documentSymbol](
          const lsp::DocumentSymbolParams& params,
          const CancellationToken& token) {
        lsp::DocumentSymbolRequest::Result result;
        std::vector<lsp::DocumentSymbol> symbols = ask(
            context, params, token, state, &LspServices::documentSymbolProvider,
            &DocumentSymbolProvider::getSymbols);
        if (context.client.hierarchicalSymbols)
          result = std::move(symbols);
        else
          result =
              flat_symbols(params.textDocument.uri, std::move(symbols), token);
        return result;
      });

  navigate<lsp::DefinitionRequest>(
      handlers, context, states.definition, &LspServices::definitionProvider,
      &DefinitionProvider::getDefinition, &ClientSupport::definitionLinks);
  navigate<lsp::DeclarationRequest>(
      handlers, context, states.declaration, &LspServices::declarationProvider,
      &DeclarationProvider::getDeclaration, &ClientSupport::declarationLinks);
  navigate<lsp::TypeDefinitionRequest>(
      handlers, context, states.typeDefinition,
      &LspServices::typeDefinitionProvider,
      &TypeDefinitionProvider::getTypeDefinition,
      &ClientSupport::typeDefinitionLinks);
  navigate<lsp::ImplementationRequest>(
      handlers, context, states.implementation,
      &LspServices::implementationProvider,
      &ImplementationProvider::getImplementation,
      &ClientSupport::implementationLinks);
  provide<lsp::ReferencesRequest>(
      handlers, context, states.references, &LspServices::referencesProvider,
      &ReferencesProvider::findReferences, &lsp::ReferenceParams::position,
      [](const lsp::ReferenceParams& params) {
        return params.context.includeDeclaration;
      });
  provide<lsp::DocumentHighlightRequest>(
      handlers, context, states.documentHighlight,
      &LspServices::documentHighlightProvider,
      &DocumentHighlightProvider::getDocumentHighlight,
      &lsp::DocumentHighlightParams::position);

  // Null where nothing renames; a refused name is an error, whose message the
  // editor shows.
  provide<lsp::PrepareRenameRequest>(
      handlers, context, states.rename, &LspServices::renameProvider,
      &RenameProvider::prepareRename, &lsp::PrepareRenameParams::position);
  handlers.onRequest<lsp::RenameRequest>([context, state = states.rename](
                                             const lsp::RenameParams& params,
                                             const CancellationToken& token) {
    return with_provider<std::optional<lsp::WorkspaceEdit>>(
        context, uri_of(params), state, token, &LspServices::renameProvider,
        [&](const RenameProvider& provider, const Document& document) {
          auto edit =
              provider.rename(document, params.position, params.newName, token);
          add_document_versions(context, edit, token);
          return edit;
        });
  });

  // A document nothing colours answers no token whole, for a delta too.
  provide<lsp::SemanticTokensRequest>(handlers, context, states.semanticTokens,
                                      &LspServices::semanticTokenProvider,
                                      &SemanticTokenProvider::semanticHighlight,
                                      std::identity{});
  provide<lsp::SemanticTokensRangeRequest>(
      handlers, context, states.semanticTokens,
      &LspServices::semanticTokenProvider,
      &SemanticTokenProvider::semanticHighlightRange, std::identity{});
  provide<lsp::SemanticTokensDeltaRequest>(
      handlers, context, states.semanticTokens,
      &LspServices::semanticTokenProvider,
      &SemanticTokenProvider::semanticHighlightDelta, std::identity{});

  provide<lsp::InlayHintRequest>(
      handlers, context, states.inlayHint, &LspServices::inlayHintProvider,
      &InlayHintProvider::getInlayHints, &lsp::InlayHintParams::range);
  provide<lsp::FoldingRangeRequest>(handlers, context, states.foldingRange,
                                    &LspServices::foldingRangeProvider,
                                    &FoldingRangeProvider::getFoldingRanges);
  provide<lsp::SelectionRangeRequest>(
      handlers, context, states.selectionRange,
      &LspServices::selectionRangeProvider,
      &SelectionRangeProvider::getSelectionRanges,
      &lsp::SelectionRangeParams::positions);

  // Null when there is nothing to show, as for a signature: the popup closes
  // rather than showing an empty frame.
  handlers.onRequest<lsp::HoverRequest>(
      [context, state = states.hover](const lsp::HoverParams& params,
                                      const CancellationToken& token) {
        std::optional<lsp::Hover> hover =
            ask(context, params, token, state, &LspServices::hoverProvider,
                &HoverProvider::getHoverContent, &lsp::HoverParams::position);
        if (hover.has_value() && !context.client.markdownHover)
          as_plain_text(hover->contents);
        return hover;
      });
  provide<lsp::SignatureHelpRequest>(
      handlers, context, states.signatureHelp,
      &LspServices::signatureHelpProvider,
      &SignatureHelpProvider::provideSignatureHelp, std::identity{});

  // Incomplete where no provider answers: the next keystroke asks again.
  handlers.onRequest<lsp::CompletionRequest>(
      [context, state = states.completion](const lsp::CompletionParams& params,
                                           const CancellationToken& token) {
        auto list = with_provider<lsp::CompletionList>(
            context, uri_of(params), state, token,
            &LspServices::completionProvider,
            [&](const CompletionProvider& provider, const Document& document) {
              return provider.getCompletion(document, params, token);
            },
            {.isIncomplete = true});
        if (!context.client.markdownCompletion)
          for (lsp::CompletionItem& item : list.items) {
            throwIfCancelled(token);
            if (item.documentation.has_value())
              as_plain_text(*item.documentation);
          }
        return list;
      });

  // Null when there is nothing to offer: an empty array still draws a lightbulb
  // on some clients. A client without code action literals gets the actions
  // that are a bare command, as commands.
  handlers.onRequest<lsp::CodeActionRequest>(
      [context, state = states.codeAction](const lsp::CodeActionParams& params,
                                           const CancellationToken& token) {
        auto actions = with_provider<std::vector<lsp::CodeAction>>(
            context, uri_of(params), state, token,
            &LspServices::codeActionProvider,
            [&](const CodeActionProvider& provider, const Document& document) {
              auto actions = provider.getCodeActions(document, params, token);
              const bool resolves = provider.resolvesCodeActions();
              for (lsp::CodeAction& action : actions) {
                throwIfCancelled(token);
                if (resolves && !action.edit.has_value() &&
                    !action.disabled.has_value()) {
                  if (context.client.resolvesActionEdits)
                    action.data = defer(document, std::move(action.data));
                  else
                    action = provider.resolveCodeAction(
                        document, std::move(action), token);
                }
                add_document_versions(context, action.edit, token);
              }
              return actions;
            });
        lsp::CodeActionRequest::Result result;
        std::vector<std::variant<lsp::Command, lsp::CodeAction>> encoded;
        encoded.reserve(actions.size());
        for (lsp::CodeAction& action : actions) {
          throwIfCancelled(token);
          if (context.client.codeActionLiterals)
            encoded.emplace_back(std::move(action));
          else if (action.command && !action.edit && !action.disabled)
            encoded.emplace_back(std::move(*action.command));
        }
        if (!encoded.empty()) result = std::move(encoded);
        return result;
      });
  resolve<lsp::CodeActionResolveRequest>(
      handlers, context, states.codeAction, &LspServices::codeActionProvider,
      &CodeActionProvider::resolveCodeAction);

  // As for code actions, with a lens's command in place of an action's edit.
  handlers.onRequest<lsp::CodeLensRequest>(
      [context, state = states.codeLens](const lsp::CodeLensParams& params,
                                         const CancellationToken& token) {
        return with_provider<std::vector<lsp::CodeLens>>(
            context, uri_of(params), state, token,
            &LspServices::codeLensProvider,
            [&](const CodeLensProvider& provider, const Document& document) {
              auto lenses = provider.provideCodeLens(document, token);
              if (!provider.resolvesCodeLenses()) return lenses;
              for (lsp::CodeLens& lens : lenses) {
                throwIfCancelled(token);
                if (lens.command.has_value()) continue;
                if (context.client.resolvesLensCommands)
                  lens.data = defer(document, std::move(lens.data));
                else
                  lens = provider.resolveCodeLens(document, std::move(lens),
                                                  token);
              }
              return lenses;
            });
      });
  resolve<lsp::CodeLensResolveRequest>(handlers, context, states.codeLens,
                                       &LspServices::codeLensProvider,
                                       &CodeLensProvider::resolveCodeLens);

  provide<lsp::DocumentLinkRequest>(handlers, context, states.documentLink,
                                    &LspServices::documentLinkProvider,
                                    &DocumentLinkProvider::getDocumentLinks);
  provide<lsp::DocumentColorRequest>(handlers, context, states.documentColor,
                                     &LspServices::documentColorProvider,
                                     &DocumentColorProvider::getDocumentColors);
  provide<lsp::ColorPresentationRequest>(
      handlers, context, states.documentColor,
      &LspServices::documentColorProvider,
      &DocumentColorProvider::getColorPresentations,
      &lsp::ColorPresentationParams::color,
      &lsp::ColorPresentationParams::range);
  provide<lsp::LinkedEditingRangeRequest>(
      handlers, context, states.linkedEditingRange,
      &LspServices::linkedEditingRangeProvider,
      &LinkedEditingRangeProvider::getLinkedEditingRanges,
      &lsp::LinkedEditingRangeParams::position);

  provide<lsp::DocumentFormattingRequest>(
      handlers, context, states.formatting, &LspServices::formatter,
      &Formatter::formatDocument, std::identity{});
  provide<lsp::DocumentRangeFormattingRequest>(
      handlers, context, states.formatting, &LspServices::formatter,
      &Formatter::formatDocumentRange, std::identity{});
  // The characters are announced for the whole session, so a request may carry
  // another language's: a formatter answers only the ones it named.
  handlers.onRequest<lsp::DocumentOnTypeFormattingRequest>(
      [context, state = states.formatting](
          const lsp::DocumentOnTypeFormattingParams& params,
          const CancellationToken& token) {
        return with_provider<std::vector<TextEdit>>(
            context, uri_of(params), state, token, &LspServices::formatter,
            [&](const Formatter& formatter, const Document& document) {
              return formats_on(formatter, params.ch)
                         ? formatter.formatDocumentOnType(document, params,
                                                          token)
                         : std::vector<TextEdit>{};
            });
      });

  // The client walks a hierarchy one level at a time: an expansion carries the
  // item it expands.
  provide<lsp::CallHierarchyPrepareRequest>(
      handlers, context, states.callHierarchy,
      &LspServices::callHierarchyProvider,
      &CallHierarchyProvider::prepareCallHierarchy,
      &lsp::CallHierarchyPrepareParams::position);
  provide<lsp::CallHierarchyIncomingCallsRequest>(
      handlers, context, states.callHierarchy,
      &LspServices::callHierarchyProvider,
      &CallHierarchyProvider::incomingCalls,
      &lsp::CallHierarchyIncomingCallsParams::item);
  provide<lsp::CallHierarchyOutgoingCallsRequest>(
      handlers, context, states.callHierarchy,
      &LspServices::callHierarchyProvider,
      &CallHierarchyProvider::outgoingCalls,
      &lsp::CallHierarchyOutgoingCallsParams::item);
  provide<lsp::TypeHierarchyPrepareRequest>(
      handlers, context, states.typeHierarchy,
      &LspServices::typeHierarchyProvider,
      &TypeHierarchyProvider::prepareTypeHierarchy,
      &lsp::TypeHierarchyPrepareParams::position);
  provide<lsp::TypeHierarchySupertypesRequest>(
      handlers, context, states.typeHierarchy,
      &LspServices::typeHierarchyProvider, &TypeHierarchyProvider::supertypes,
      &lsp::TypeHierarchySupertypesParams::item);
  provide<lsp::TypeHierarchySubtypesRequest>(
      handlers, context, states.typeHierarchy,
      &LspServices::typeHierarchyProvider, &TypeHierarchyProvider::subtypes,
      &lsp::TypeHierarchySubtypesParams::item);

  // The edits to make before a save, on an open document.
  handlers.onRequest<lsp::WillSaveTextDocumentWaitUntilRequest>(
      [&shared = context.shared, state = states.willSave](
          const lsp::WillSaveTextDocumentParams& params,
          const CancellationToken& token) {
        std::vector<TextEdit> none;
        const DocumentSaveHandler* saves = shared.documentSaveHandler.get();
        if (saves == nullptr) return none;
        const auto edits = [&](const Document& document) {
          return document.isOpen
                     ? saves->willSaveDocumentWaitUntil(document, params, token)
                     : none;
        };
        return shared.workspaceLock->readAt(uri_of(params), state, edits, token)
            .value_or(none);
      });
}

// The requests on the whole workspace.
void add_workspace_requests(MessageHandlers& handlers, const Context& context) {
  const RequestStates& states = context.shared.requestStates;

  // Half an index would silently answer half a query, so the whole workspace is
  // waited for.
  handlers.onRequest<lsp::WorkspaceSymbolRequest>(
      [context, state = states.workspaceSymbol](
          const lsp::WorkspaceSymbolParams& params,
          const CancellationToken& token) {
        const auto search = [&] {
          const auto& provider = *context.shared.workspaceSymbolProvider;
          auto symbols = provider.getSymbols(params.query, token);
          if (!provider.resolvesSymbols() ||
              context.client.resolvesSymbolRanges)
            return symbols;
          for (auto& symbol : symbols) {
            throwIfCancelled(token);
            if (std::holds_alternative<lsp::LocationUriOnly>(symbol.location))
              symbol = provider.resolveSymbol(std::move(symbol), token);
          }
          std::erase_if(symbols, [](const auto& symbol) {
            return std::holds_alternative<lsp::LocationUriOnly>(
                symbol.location);
          });
          return symbols;
        };
        return context.shared.workspaceLock->readAt(state, search, token)
            .value_or(std::vector<lsp::WorkspaceSymbol>{});
      });
  // A provider that does not resolve gives the symbol back as it came.
  handlers.onRequest<lsp::WorkspaceSymbolResolveRequest>(
      [context, state = states.workspaceSymbol](
          const lsp::WorkspaceSymbol& symbol, const CancellationToken& token) {
        const auto resolve = [&] {
          return context.shared.workspaceSymbolProvider->resolveSymbol(symbol,
                                                                       token);
        };
        return context.shared.workspaceLock->readAt(state, resolve, token)
            .value_or(symbol);
      });

  // No wait and no lock: a command is the workspace's own code, and takes what
  // it needs itself. Null is "no result", also for an unknown name.
  handlers.onRequest<lsp::ExecuteCommandRequest>(
      [&shared = context.shared](const lsp::ExecuteCommandParams& params,
                                 const CancellationToken& token) {
        JsonValue result;
        if (const auto* commands = shared.executeCommandHandler.get())
          result = commands->executeCommand(
              params.command, params.arguments.value_or(JsonValue::Array{}),
              token);
        return result;
      });

  // An unknown URI answers empty text rather than an error: the request has no
  // null arm, and "no such document" is not a protocol fault.
  handlers.onRequest<lsp::TextDocumentContentRequest>(
      [&shared = context.shared, state = states.textDocumentContent](
          const lsp::TextDocumentContentParams& params,
          const CancellationToken& token) {
        const auto text = [&] {
          const auto* provider = shared.textDocumentContentProvider.get();
          auto content =
              provider != nullptr
                  ? provider->provideTextDocumentContent(params, token)
                  : std::nullopt;
          return std::move(content).value_or(lsp::TextDocumentContentResult{});
        };
        return shared.workspaceLock->readAt(state, text, token)
            .value_or(lsp::TextDocumentContentResult{});
      });
}

// Registers a question asked before the explorer moves files; the client
// applies the edit first. Null is "nothing to change".
template <class M>
void ask_before_moving(
    MessageHandlers& handlers, const Context& context,
    std::optional<lsp::WorkspaceEdit> (FileOperationHandler::*method)(
        const typename M::Params&, const CancellationToken&) const) {
  handlers.onRequest<M>(
      [context, method, state = context.shared.requestStates.fileOperations](
          const typename M::Params& params, const CancellationToken& token) {
        const auto edits = [&] {
          auto edit =
              ((*context.shared.fileOperationHandler).*method)(params, token);
          add_document_versions(context, edit, token);
          return edit;
        };
        return context.shared.workspaceLock->readAt(state, edits, token)
            .value_or(std::nullopt);
      });
}

// Registered with a handler whatever its options: the handshake announces them,
// and a client sends only what it announced.
void add_file_operation_requests(MessageHandlers& handlers,
                                 const Context& context) {
  if (context.shared.fileOperationHandler == nullptr) return;
  ask_before_moving<lsp::WillCreateFilesRequest>(
      handlers, context, &FileOperationHandler::willCreateFiles);
  ask_before_moving<lsp::WillRenameFilesRequest>(
      handlers, context, &FileOperationHandler::willRenameFiles);
  ask_before_moving<lsp::WillDeleteFilesRequest>(
      handlers, context, &FileOperationHandler::willDeleteFiles);
}

// MCP over the LSP wire as one request: the params carry an MCP message, the
// result its response, null for a notification.
void add_mcp_tunnel(MessageHandlers& handlers, const McpService& service) {
  handlers.add(
      "cursiv/mcp",
      [server = std::shared_ptr<const McpServer>(service.createServer())](
          JsonValue&& params, const CancellationToken& token,
          JsonWriter& result) {
        // HTTP carries the negotiated version separately for each client.
        std::string_view version;
        const JsonValue* message = &params;
        if (params.field("jsonrpc") == nullptr) {
          const JsonValue* const header = params.field("protocolVersion");
          const JsonValue* const body = params.field("message");
          if (header && header->isString() && body) {
            version = header->string();
            message = body;
          }
        }
        if (const auto answer = server->handle(*message, token, version))
          result.write(*answer);
        else
          result.write(nullptr);
      });
}

}  // namespace

MessageHandlers standard_handlers(SharedLspServices& shared,
                                  const ClientSupport& client) {
  MessageHandlers handlers;
  const Context context{shared, client};
  add_notifications(handlers, context);
  add_document_requests(handlers, context);
  add_workspace_requests(handlers, context);
  add_file_operation_requests(handlers, context);
  if (shared.mcpService != nullptr)
    add_mcp_tunnel(handlers, *shared.mcpService);
  return handlers;
}

}  // namespace cursiv::detail
