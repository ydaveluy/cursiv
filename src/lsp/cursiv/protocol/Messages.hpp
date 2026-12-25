// The messages of the Language Server Protocol 3.18.0, written by
// tools/gen_lsp_protocol.py from the specification's meta model: never edited.
//
// The comments are the specification's, Copyright (c) Microsoft Corporation,
// under CC BY 4.0: https://creativecommons.org/licenses/by/4.0/
#pragma once

#include <cstddef>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "cursiv/protocol/Message.hpp"
#include "cursiv/protocol/Serialization.hpp"
#include "cursiv/protocol/Types.hpp"

namespace cursiv::lsp {

// A request to resolve the implementation locations of a symbol at a given text
// document position. The request's parameter is of type {@link
// TextDocumentPositionParams} the response is of type {@link Definition} or a
// Thenable that resolves to such.
struct ImplementationRequest {
  static constexpr std::string_view kMethod = "textDocument/implementation";
  static constexpr Sender kSender = Sender::Client;
  using Params = ImplementationParams;
  using Result =
      std::optional<std::variant<Definition, std::vector<DefinitionLink>>>;
  using PartialResult =
      std::variant<std::vector<Location>, std::vector<DefinitionLink>>;
  using RegistrationOptions = ImplementationRegistrationOptions;
};

// A request to resolve the type definition locations of a symbol at a given
// text document position. The request's parameter is of type {@link
// TextDocumentPositionParams} the response is of type {@link Definition} or a
// Thenable that resolves to such.
struct TypeDefinitionRequest {
  static constexpr std::string_view kMethod = "textDocument/typeDefinition";
  static constexpr Sender kSender = Sender::Client;
  using Params = TypeDefinitionParams;
  using Result =
      std::optional<std::variant<Definition, std::vector<DefinitionLink>>>;
  using PartialResult =
      std::variant<std::vector<Location>, std::vector<DefinitionLink>>;
  using RegistrationOptions = TypeDefinitionRegistrationOptions;
};

// The `workspace/workspaceFolders` is sent from the server to the client to
// fetch the open workspace folders.
struct WorkspaceFoldersRequest {
  static constexpr std::string_view kMethod = "workspace/workspaceFolders";
  static constexpr Sender kSender = Sender::Server;
  using Result = std::optional<std::vector<WorkspaceFolder>>;
};

// The 'workspace/configuration' request is sent from the server to the client
// to fetch a certain configuration setting.
//
// This pull model replaces the old push model were the client signaled
// configuration change via an event. If the server still needs to react to
// configuration changes (since the server caches the result of
// `workspace/configuration` requests) the server should register for an empty
// configuration change event and empty the cache if such an event is received.
struct ConfigurationRequest {
  static constexpr std::string_view kMethod = "workspace/configuration";
  static constexpr Sender kSender = Sender::Server;
  using Params = ConfigurationParams;
  using Result = std::vector<JsonValue>;
};

// A request to list all color symbols found in a given text document. The
// request's parameter is of type {@link DocumentColorParams} the response is of
// type {@link ColorInformation ColorInformation[]} or a Thenable that resolves
// to such.
struct DocumentColorRequest {
  static constexpr std::string_view kMethod = "textDocument/documentColor";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentColorParams;
  using Result = std::vector<ColorInformation>;
  using PartialResult = std::vector<ColorInformation>;
  using RegistrationOptions = DocumentColorRegistrationOptions;
};

// A request to list all presentation for a color. The request's
// parameter is of type {@link ColorPresentationParams} the
// response is of type {@link ColorPresentation ColorPresentation[]} or a
// Thenable that resolves to such.
struct ColorPresentationRequest {
  static constexpr std::string_view kMethod = "textDocument/colorPresentation";
  static constexpr Sender kSender = Sender::Client;
  using Params = ColorPresentationParams;
  using Result = std::vector<ColorPresentation>;
  using PartialResult = std::vector<ColorPresentation>;
  using RegistrationOptions = DocumentColorRegistrationOptions;
};

// A request to provide folding ranges in a document. The request's
// parameter is of type {@link FoldingRangeParams}, the
// response is of type {@link FoldingRangeList} or a Thenable
// that resolves to such.
struct FoldingRangeRequest {
  static constexpr std::string_view kMethod = "textDocument/foldingRange";
  static constexpr Sender kSender = Sender::Client;
  using Params = FoldingRangeParams;
  using Result = std::optional<std::vector<FoldingRange>>;
  using PartialResult = std::vector<FoldingRange>;
  using RegistrationOptions = FoldingRangeRegistrationOptions;
};

// A request to refresh the folding ranges in a document.
//
// @since 3.18.0
struct FoldingRangeRefreshRequest {
  static constexpr std::string_view kMethod = "workspace/foldingRange/refresh";
  static constexpr Sender kSender = Sender::Server;
  using Result = std::nullptr_t;
};

// A request to resolve the type definition locations of a symbol at a given
// text document position. The request's parameter is of type {@link
// TextDocumentPositionParams} the response is of type {@link Declaration} or a
// typed array of {@link DeclarationLink} or a Thenable that resolves to such.
struct DeclarationRequest {
  static constexpr std::string_view kMethod = "textDocument/declaration";
  static constexpr Sender kSender = Sender::Client;
  using Params = DeclarationParams;
  using Result =
      std::optional<std::variant<Declaration, std::vector<DeclarationLink>>>;
  using PartialResult =
      std::variant<std::vector<Location>, std::vector<DeclarationLink>>;
  using RegistrationOptions = DeclarationRegistrationOptions;
};

// A request to provide selection ranges in a document. The request's
// parameter is of type {@link SelectionRangeParams}, the
// response is of type {@link SelectionRange SelectionRange[]} or a Thenable
// that resolves to such.
struct SelectionRangeRequest {
  static constexpr std::string_view kMethod = "textDocument/selectionRange";
  static constexpr Sender kSender = Sender::Client;
  using Params = SelectionRangeParams;
  using Result = std::optional<std::vector<SelectionRange>>;
  using PartialResult = std::vector<SelectionRange>;
  using RegistrationOptions = SelectionRangeRegistrationOptions;
};

// The `window/workDoneProgress/create` request is sent from the server to the
// client to initiate progress reporting from the server.
struct WorkDoneProgressCreateRequest {
  static constexpr std::string_view kMethod = "window/workDoneProgress/create";
  static constexpr Sender kSender = Sender::Server;
  using Params = WorkDoneProgressCreateParams;
  using Result = std::nullptr_t;
};

// A request to result a `CallHierarchyItem` in a document at a given position.
// Can be used as an input to an incoming or outgoing call hierarchy.
//
// @since 3.16.0
struct CallHierarchyPrepareRequest {
  static constexpr std::string_view kMethod =
      "textDocument/prepareCallHierarchy";
  static constexpr Sender kSender = Sender::Client;
  using Params = CallHierarchyPrepareParams;
  using Result = std::optional<std::vector<CallHierarchyItem>>;
  using RegistrationOptions = CallHierarchyRegistrationOptions;
};

// A request to resolve the incoming calls for a given `CallHierarchyItem`.
//
// @since 3.16.0
struct CallHierarchyIncomingCallsRequest {
  static constexpr std::string_view kMethod = "callHierarchy/incomingCalls";
  static constexpr Sender kSender = Sender::Client;
  using Params = CallHierarchyIncomingCallsParams;
  using Result = std::optional<std::vector<CallHierarchyIncomingCall>>;
  using PartialResult = std::vector<CallHierarchyIncomingCall>;
};

// A request to resolve the outgoing calls for a given `CallHierarchyItem`.
//
// @since 3.16.0
struct CallHierarchyOutgoingCallsRequest {
  static constexpr std::string_view kMethod = "callHierarchy/outgoingCalls";
  static constexpr Sender kSender = Sender::Client;
  using Params = CallHierarchyOutgoingCallsParams;
  using Result = std::optional<std::vector<CallHierarchyOutgoingCall>>;
  using PartialResult = std::vector<CallHierarchyOutgoingCall>;
};

// @since 3.16.0
struct SemanticTokensRequest {
  static constexpr std::string_view kMethod =
      "textDocument/semanticTokens/full";
  static constexpr Sender kSender = Sender::Client;
  using Params = SemanticTokensParams;
  using Result = std::optional<SemanticTokens>;
  using PartialResult = SemanticTokensPartialResult;
  using RegistrationOptions = SemanticTokensRegistrationOptions;
};

// @since 3.16.0
struct SemanticTokensDeltaRequest {
  static constexpr std::string_view kMethod =
      "textDocument/semanticTokens/full/delta";
  static constexpr Sender kSender = Sender::Client;
  using Params = SemanticTokensDeltaParams;
  using Result =
      std::optional<std::variant<SemanticTokens, SemanticTokensDelta>>;
  using PartialResult = std::variant<SemanticTokensPartialResult,
                                     SemanticTokensDeltaPartialResult>;
  using RegistrationOptions = SemanticTokensRegistrationOptions;
};

// @since 3.16.0
struct SemanticTokensRangeRequest {
  static constexpr std::string_view kMethod =
      "textDocument/semanticTokens/range";
  static constexpr Sender kSender = Sender::Client;
  using Params = SemanticTokensRangeParams;
  using Result = std::optional<SemanticTokens>;
  using PartialResult = SemanticTokensPartialResult;
};

// @since 3.16.0
struct SemanticTokensRefreshRequest {
  static constexpr std::string_view kMethod =
      "workspace/semanticTokens/refresh";
  static constexpr Sender kSender = Sender::Server;
  using Result = std::nullptr_t;
};

// A request to show a document. This request might open an
// external program depending on the value of the URI to open.
// For example a request to open `https://code.visualstudio.com/`
// will very likely open the URI in a WEB browser.
//
// @since 3.16.0
struct ShowDocumentRequest {
  static constexpr std::string_view kMethod = "window/showDocument";
  static constexpr Sender kSender = Sender::Server;
  using Params = ShowDocumentParams;
  using Result = ShowDocumentResult;
};

// A request to provide ranges that can be edited together.
//
// @since 3.16.0
struct LinkedEditingRangeRequest {
  static constexpr std::string_view kMethod = "textDocument/linkedEditingRange";
  static constexpr Sender kSender = Sender::Client;
  using Params = LinkedEditingRangeParams;
  using Result = std::optional<LinkedEditingRanges>;
  using RegistrationOptions = LinkedEditingRangeRegistrationOptions;
};

// The will create files request is sent from the client to the server before
// files are actually created as long as the creation is triggered from within
// the client.
//
// The request can return a `WorkspaceEdit` which will be applied to workspace
// before the files are created. Hence the `WorkspaceEdit` can not manipulate
// the content of the file to be created.
//
// @since 3.16.0
struct WillCreateFilesRequest {
  static constexpr std::string_view kMethod = "workspace/willCreateFiles";
  static constexpr Sender kSender = Sender::Client;
  using Params = CreateFilesParams;
  using Result = std::optional<WorkspaceEdit>;
  using RegistrationOptions = FileOperationRegistrationOptions;
};

// The will rename files request is sent from the client to the server before
// files are actually renamed as long as the rename is triggered from within the
// client.
//
// @since 3.16.0
struct WillRenameFilesRequest {
  static constexpr std::string_view kMethod = "workspace/willRenameFiles";
  static constexpr Sender kSender = Sender::Client;
  using Params = RenameFilesParams;
  using Result = std::optional<WorkspaceEdit>;
  using RegistrationOptions = FileOperationRegistrationOptions;
};

// The did delete files notification is sent from the client to the server when
// files were deleted from within the client.
//
// @since 3.16.0
struct WillDeleteFilesRequest {
  static constexpr std::string_view kMethod = "workspace/willDeleteFiles";
  static constexpr Sender kSender = Sender::Client;
  using Params = DeleteFilesParams;
  using Result = std::optional<WorkspaceEdit>;
  using RegistrationOptions = FileOperationRegistrationOptions;
};

// A request to get the moniker of a symbol at a given text document position.
// The request parameter is of type {@link TextDocumentPositionParams}.
// The response is of type {@link Moniker Moniker[]} or `null`.
struct MonikerRequest {
  static constexpr std::string_view kMethod = "textDocument/moniker";
  static constexpr Sender kSender = Sender::Client;
  using Params = MonikerParams;
  using Result = std::optional<std::vector<Moniker>>;
  using PartialResult = std::vector<Moniker>;
  using RegistrationOptions = MonikerRegistrationOptions;
};

// A request to result a `TypeHierarchyItem` in a document at a given position.
// Can be used as an input to a subtypes or supertypes type hierarchy.
//
// @since 3.17.0
struct TypeHierarchyPrepareRequest {
  static constexpr std::string_view kMethod =
      "textDocument/prepareTypeHierarchy";
  static constexpr Sender kSender = Sender::Client;
  using Params = TypeHierarchyPrepareParams;
  using Result = std::optional<std::vector<TypeHierarchyItem>>;
  using RegistrationOptions = TypeHierarchyRegistrationOptions;
};

// A request to resolve the supertypes for a given `TypeHierarchyItem`.
//
// @since 3.17.0
struct TypeHierarchySupertypesRequest {
  static constexpr std::string_view kMethod = "typeHierarchy/supertypes";
  static constexpr Sender kSender = Sender::Client;
  using Params = TypeHierarchySupertypesParams;
  using Result = std::optional<std::vector<TypeHierarchyItem>>;
  using PartialResult = std::vector<TypeHierarchyItem>;
};

// A request to resolve the subtypes for a given `TypeHierarchyItem`.
//
// @since 3.17.0
struct TypeHierarchySubtypesRequest {
  static constexpr std::string_view kMethod = "typeHierarchy/subtypes";
  static constexpr Sender kSender = Sender::Client;
  using Params = TypeHierarchySubtypesParams;
  using Result = std::optional<std::vector<TypeHierarchyItem>>;
  using PartialResult = std::vector<TypeHierarchyItem>;
};

// A request to provide inline values in a document. The request's parameter is
// of type {@link InlineValueParams}, the response is of type
// {@link InlineValue InlineValue[]} or a Thenable that resolves to such.
//
// @since 3.17.0
struct InlineValueRequest {
  static constexpr std::string_view kMethod = "textDocument/inlineValue";
  static constexpr Sender kSender = Sender::Client;
  using Params = InlineValueParams;
  using Result = std::optional<std::vector<InlineValue>>;
  using PartialResult = std::vector<InlineValue>;
  using RegistrationOptions = InlineValueRegistrationOptions;
};

// @since 3.17.0
struct InlineValueRefreshRequest {
  static constexpr std::string_view kMethod = "workspace/inlineValue/refresh";
  static constexpr Sender kSender = Sender::Server;
  using Result = std::nullptr_t;
};

// A request to provide inlay hints in a document. The request's parameter is of
// type {@link InlayHintsParams}, the response is of type
// {@link InlayHint InlayHint[]} or a Thenable that resolves to such.
//
// @since 3.17.0
struct InlayHintRequest {
  static constexpr std::string_view kMethod = "textDocument/inlayHint";
  static constexpr Sender kSender = Sender::Client;
  using Params = InlayHintParams;
  using Result = std::optional<std::vector<InlayHint>>;
  using PartialResult = std::vector<InlayHint>;
  using RegistrationOptions = InlayHintRegistrationOptions;
};

// A request to resolve additional properties for an inlay hint.
// The request's parameter is of type {@link InlayHint}, the response is
// of type {@link InlayHint} or a Thenable that resolves to such.
//
// @since 3.17.0
struct InlayHintResolveRequest {
  static constexpr std::string_view kMethod = "inlayHint/resolve";
  static constexpr Sender kSender = Sender::Client;
  using Params = InlayHint;
  using Result = InlayHint;
};

// @since 3.17.0
struct InlayHintRefreshRequest {
  static constexpr std::string_view kMethod = "workspace/inlayHint/refresh";
  static constexpr Sender kSender = Sender::Server;
  using Result = std::nullptr_t;
};

// The document diagnostic request definition.
//
//
// @since 3.17.0
struct DocumentDiagnosticRequest {
  static constexpr std::string_view kMethod = "textDocument/diagnostic";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentDiagnosticParams;
  using Result = DocumentDiagnosticReport;
  using PartialResult = DocumentDiagnosticReportProgress;
  using ErrorData = DiagnosticServerCancellationData;
  using RegistrationOptions = DiagnosticRegistrationOptions;
};

// The workspace diagnostic request definition.
//
// @since 3.17.0
struct WorkspaceDiagnosticRequest {
  static constexpr std::string_view kMethod = "workspace/diagnostic";
  static constexpr Sender kSender = Sender::Client;
  using Params = WorkspaceDiagnosticParams;
  using Result = WorkspaceDiagnosticReport;
  using PartialResult = WorkspaceDiagnosticReportPartialResult;
  using ErrorData = DiagnosticServerCancellationData;
};

// The diagnostic refresh request definition.
//
// @since 3.17.0
struct DiagnosticRefreshRequest {
  static constexpr std::string_view kMethod = "workspace/diagnostic/refresh";
  static constexpr Sender kSender = Sender::Server;
  using Result = std::nullptr_t;
};

// A request to provide inline completions in a document. The request's
// parameter is of type {@link InlineCompletionParams}, the response is of type
// {@link InlineCompletion InlineCompletion[]} or a Thenable that resolves to
// such.
//
// @since 3.18.0
struct InlineCompletionRequest {
  static constexpr std::string_view kMethod = "textDocument/inlineCompletion";
  static constexpr Sender kSender = Sender::Client;
  using Params = InlineCompletionParams;
  using Result = std::optional<
      std::variant<InlineCompletionList, std::vector<InlineCompletionItem>>>;
  using PartialResult = std::vector<InlineCompletionItem>;
  using RegistrationOptions = InlineCompletionRegistrationOptions;
};

// The `workspace/textDocumentContent` request is sent from the client to the
// server to request the content of a text document.
//
// @since 3.18.0
struct TextDocumentContentRequest {
  static constexpr std::string_view kMethod = "workspace/textDocumentContent";
  static constexpr Sender kSender = Sender::Client;
  using Params = TextDocumentContentParams;
  using Result = TextDocumentContentResult;
  using RegistrationOptions = TextDocumentContentRegistrationOptions;
};

// The `workspace/textDocumentContent` request is sent from the server to the
// client to refresh the content of a specific text document.
//
// @since 3.18.0
struct TextDocumentContentRefreshRequest {
  static constexpr std::string_view kMethod =
      "workspace/textDocumentContent/refresh";
  static constexpr Sender kSender = Sender::Server;
  using Params = TextDocumentContentRefreshParams;
  using Result = std::nullptr_t;
};

// The `client/registerCapability` request is sent from the server to the client
// to register a new capability handler on the client side.
struct RegistrationRequest {
  static constexpr std::string_view kMethod = "client/registerCapability";
  static constexpr Sender kSender = Sender::Server;
  using Params = RegistrationParams;
  using Result = std::nullptr_t;
};

// The `client/unregisterCapability` request is sent from the server to the
// client to unregister a previously registered capability handler on the client
// side.
struct UnregistrationRequest {
  static constexpr std::string_view kMethod = "client/unregisterCapability";
  static constexpr Sender kSender = Sender::Server;
  using Params = UnregistrationParams;
  using Result = std::nullptr_t;
};

// The initialize request is sent from the client to the server.
// It is sent once as the request after starting up the server.
// The requests parameter is of type {@link InitializeParams}
// the response if of type {@link InitializeResult} of a Thenable that
// resolves to such.
struct InitializeRequest {
  static constexpr std::string_view kMethod = "initialize";
  static constexpr Sender kSender = Sender::Client;
  using Params = InitializeParams;
  using Result = InitializeResult;
  using ErrorData = InitializeError;
};

// A shutdown request is sent from the client to the server.
// It is sent once when the client decides to shutdown the
// server. The only notification that is sent after a shutdown request
// is the exit event.
struct ShutdownRequest {
  static constexpr std::string_view kMethod = "shutdown";
  static constexpr Sender kSender = Sender::Client;
  using Result = std::nullptr_t;
};

// The show message request is sent from the server to the client to show a
// message and a set of options actions to the user.
struct ShowMessageRequest {
  static constexpr std::string_view kMethod = "window/showMessageRequest";
  static constexpr Sender kSender = Sender::Server;
  using Params = ShowMessageRequestParams;
  using Result = std::optional<MessageActionItem>;
};

// A document will save request is sent from the client to the server before
// the document is actually saved. The request can return an array of TextEdits
// which will be applied to the text document before it is saved. Please note
// that clients might drop results if computing the text edits took too long or
// if a server constantly fails on this request. This is done to keep the save
// fast and reliable.
struct WillSaveTextDocumentWaitUntilRequest {
  static constexpr std::string_view kMethod = "textDocument/willSaveWaitUntil";
  static constexpr Sender kSender = Sender::Client;
  using Params = WillSaveTextDocumentParams;
  using Result = std::optional<std::vector<TextEdit>>;
  using RegistrationOptions = TextDocumentRegistrationOptions;
};

// Request to request completion at a given text document position. The
// request's parameter is of type {@link TextDocumentPosition} the response is
// of type {@link CompletionItem CompletionItem[]} or {@link CompletionList} or
// a Thenable that resolves to such.
//
// The request can delay the computation of the {@link CompletionItem.detail
// `detail`} and {@link CompletionItem.documentation `documentation`} properties
// to the `completionItem/resolve` request. However, properties that are needed
// for the initial sorting and filtering, like `sortText`, `filterText`,
// `insertText`, and `textEdit`, must not be changed during resolve.
struct CompletionRequest {
  static constexpr std::string_view kMethod = "textDocument/completion";
  static constexpr Sender kSender = Sender::Client;
  using Params = CompletionParams;
  using Result =
      std::optional<std::variant<std::vector<CompletionItem>, CompletionList>>;
  using PartialResult = std::vector<CompletionItem>;
  using RegistrationOptions = CompletionRegistrationOptions;
};

// Request to resolve additional information for a given completion item.The
// request's parameter is of type {@link CompletionItem} the response is of type
// {@link CompletionItem} or a Thenable that resolves to such.
struct CompletionResolveRequest {
  static constexpr std::string_view kMethod = "completionItem/resolve";
  static constexpr Sender kSender = Sender::Client;
  using Params = CompletionItem;
  using Result = CompletionItem;
};

// Request to request hover information at a given text document position. The
// request's parameter is of type {@link TextDocumentPosition} the response is
// of type {@link Hover} or a Thenable that resolves to such.
struct HoverRequest {
  static constexpr std::string_view kMethod = "textDocument/hover";
  static constexpr Sender kSender = Sender::Client;
  using Params = HoverParams;
  using Result = std::optional<Hover>;
  using RegistrationOptions = HoverRegistrationOptions;
};

struct SignatureHelpRequest {
  static constexpr std::string_view kMethod = "textDocument/signatureHelp";
  static constexpr Sender kSender = Sender::Client;
  using Params = SignatureHelpParams;
  using Result = std::optional<SignatureHelp>;
  using RegistrationOptions = SignatureHelpRegistrationOptions;
};

// A request to resolve the definition location of a symbol at a given text
// document position. The request's parameter is of type {@link
// TextDocumentPosition} the response is of either type {@link Definition} or a
// typed array of
// {@link DefinitionLink} or a Thenable that resolves to such.
struct DefinitionRequest {
  static constexpr std::string_view kMethod = "textDocument/definition";
  static constexpr Sender kSender = Sender::Client;
  using Params = DefinitionParams;
  using Result =
      std::optional<std::variant<Definition, std::vector<DefinitionLink>>>;
  using PartialResult =
      std::variant<std::vector<Location>, std::vector<DefinitionLink>>;
  using RegistrationOptions = DefinitionRegistrationOptions;
};

// A request to resolve project-wide references for the symbol denoted
// by the given text document position. The request's parameter is of
// type {@link ReferenceParams} the response is of type
// {@link Location Location[]} or a Thenable that resolves to such.
struct ReferencesRequest {
  static constexpr std::string_view kMethod = "textDocument/references";
  static constexpr Sender kSender = Sender::Client;
  using Params = ReferenceParams;
  using Result = std::optional<std::vector<Location>>;
  using PartialResult = std::vector<Location>;
  using RegistrationOptions = ReferenceRegistrationOptions;
};

// Request to resolve a {@link DocumentHighlight} for a given
// text document position. The request's parameter is of type {@link
// TextDocumentPosition} the request response is an array of type {@link
// DocumentHighlight} or a Thenable that resolves to such.
struct DocumentHighlightRequest {
  static constexpr std::string_view kMethod = "textDocument/documentHighlight";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentHighlightParams;
  using Result = std::optional<std::vector<DocumentHighlight>>;
  using PartialResult = std::vector<DocumentHighlight>;
  using RegistrationOptions = DocumentHighlightRegistrationOptions;
};

// A request to list all symbols found in a given text document. The request's
// parameter is of type {@link TextDocumentIdentifier} the
// response is of type {@link SymbolInformation SymbolInformation[]} or a
// Thenable that resolves to such.
struct DocumentSymbolRequest {
  static constexpr std::string_view kMethod = "textDocument/documentSymbol";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentSymbolParams;
  using Result = std::optional<std::variant<std::vector<SymbolInformation>,
                                            std::vector<DocumentSymbol>>>;
  using PartialResult =
      std::variant<std::vector<SymbolInformation>, std::vector<DocumentSymbol>>;
  using RegistrationOptions = DocumentSymbolRegistrationOptions;
};

// A request to provide commands for the given text document and range.
struct CodeActionRequest {
  static constexpr std::string_view kMethod = "textDocument/codeAction";
  static constexpr Sender kSender = Sender::Client;
  using Params = CodeActionParams;
  using Result = std::optional<std::vector<std::variant<Command, CodeAction>>>;
  using PartialResult = std::vector<std::variant<Command, CodeAction>>;
  using RegistrationOptions = CodeActionRegistrationOptions;
};

// Request to resolve additional information for a given code action.The
// request's parameter is of type {@link CodeAction} the response is of type
// {@link CodeAction} or a Thenable that resolves to such.
struct CodeActionResolveRequest {
  static constexpr std::string_view kMethod = "codeAction/resolve";
  static constexpr Sender kSender = Sender::Client;
  using Params = CodeAction;
  using Result = CodeAction;
};

// A request to list project-wide symbols matching the query string given
// by the {@link WorkspaceSymbolParams}. The response is
// of type {@link SymbolInformation SymbolInformation[]} or a Thenable that
// resolves to such.
//
// @since 3.17.0 - support for WorkspaceSymbol in the returned data. Clients
//  need to advertise support for WorkspaceSymbols via the client capability
//  `workspace.symbol.resolveSupport`.
struct WorkspaceSymbolRequest {
  static constexpr std::string_view kMethod = "workspace/symbol";
  static constexpr Sender kSender = Sender::Client;
  using Params = WorkspaceSymbolParams;
  using Result = std::optional<std::variant<std::vector<SymbolInformation>,
                                            std::vector<WorkspaceSymbol>>>;
  using PartialResult = std::variant<std::vector<SymbolInformation>,
                                     std::vector<WorkspaceSymbol>>;
  using RegistrationOptions = WorkspaceSymbolRegistrationOptions;
};

// A request to resolve the range inside the workspace
// symbol's location.
//
// @since 3.17.0
struct WorkspaceSymbolResolveRequest {
  static constexpr std::string_view kMethod = "workspaceSymbol/resolve";
  static constexpr Sender kSender = Sender::Client;
  using Params = WorkspaceSymbol;
  using Result = WorkspaceSymbol;
};

// A request to provide code lens for the given text document.
struct CodeLensRequest {
  static constexpr std::string_view kMethod = "textDocument/codeLens";
  static constexpr Sender kSender = Sender::Client;
  using Params = CodeLensParams;
  using Result = std::optional<std::vector<CodeLens>>;
  using PartialResult = std::vector<CodeLens>;
  using RegistrationOptions = CodeLensRegistrationOptions;
};

// A request to resolve a command for a given code lens.
struct CodeLensResolveRequest {
  static constexpr std::string_view kMethod = "codeLens/resolve";
  static constexpr Sender kSender = Sender::Client;
  using Params = CodeLens;
  using Result = CodeLens;
};

// A request to refresh all code actions
//
// @since 3.16.0
struct CodeLensRefreshRequest {
  static constexpr std::string_view kMethod = "workspace/codeLens/refresh";
  static constexpr Sender kSender = Sender::Server;
  using Result = std::nullptr_t;
};

// A request to provide document links
struct DocumentLinkRequest {
  static constexpr std::string_view kMethod = "textDocument/documentLink";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentLinkParams;
  using Result = std::optional<std::vector<DocumentLink>>;
  using PartialResult = std::vector<DocumentLink>;
  using RegistrationOptions = DocumentLinkRegistrationOptions;
};

// Request to resolve additional information for a given document link. The
// request's parameter is of type {@link DocumentLink} the response is of type
// {@link DocumentLink} or a Thenable that resolves to such.
struct DocumentLinkResolveRequest {
  static constexpr std::string_view kMethod = "documentLink/resolve";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentLink;
  using Result = DocumentLink;
};

// A request to format a whole document.
struct DocumentFormattingRequest {
  static constexpr std::string_view kMethod = "textDocument/formatting";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentFormattingParams;
  using Result = std::optional<std::vector<TextEdit>>;
  using RegistrationOptions = DocumentFormattingRegistrationOptions;
};

// A request to format a range in a document.
struct DocumentRangeFormattingRequest {
  static constexpr std::string_view kMethod = "textDocument/rangeFormatting";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentRangeFormattingParams;
  using Result = std::optional<std::vector<TextEdit>>;
  using RegistrationOptions = DocumentRangeFormattingRegistrationOptions;
};

// A request to format ranges in a document.
//
// @since 3.18.0
struct DocumentRangesFormattingRequest {
  static constexpr std::string_view kMethod = "textDocument/rangesFormatting";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentRangesFormattingParams;
  using Result = std::optional<std::vector<TextEdit>>;
  using RegistrationOptions = DocumentRangeFormattingRegistrationOptions;
};

// A request to format a document on type.
struct DocumentOnTypeFormattingRequest {
  static constexpr std::string_view kMethod = "textDocument/onTypeFormatting";
  static constexpr Sender kSender = Sender::Client;
  using Params = DocumentOnTypeFormattingParams;
  using Result = std::optional<std::vector<TextEdit>>;
  using RegistrationOptions = DocumentOnTypeFormattingRegistrationOptions;
};

// A request to rename a symbol.
struct RenameRequest {
  static constexpr std::string_view kMethod = "textDocument/rename";
  static constexpr Sender kSender = Sender::Client;
  using Params = RenameParams;
  using Result = std::optional<WorkspaceEdit>;
  using RegistrationOptions = RenameRegistrationOptions;
};

// A request to test and perform the setup necessary for a rename.
//
// @since 3.16 - support for default behavior
struct PrepareRenameRequest {
  static constexpr std::string_view kMethod = "textDocument/prepareRename";
  static constexpr Sender kSender = Sender::Client;
  using Params = PrepareRenameParams;
  using Result = std::optional<PrepareRenameResult>;
};

// A request send from the client to the server to execute a command. The
// request might return a workspace edit which the client will apply to the
// workspace.
struct ExecuteCommandRequest {
  static constexpr std::string_view kMethod = "workspace/executeCommand";
  static constexpr Sender kSender = Sender::Client;
  using Params = ExecuteCommandParams;
  using Result = std::optional<JsonValue>;
  using RegistrationOptions = ExecuteCommandRegistrationOptions;
};

// A request sent from the server to the client to modified certain resources.
struct ApplyWorkspaceEditRequest {
  static constexpr std::string_view kMethod = "workspace/applyEdit";
  static constexpr Sender kSender = Sender::Server;
  using Params = ApplyWorkspaceEditParams;
  using Result = ApplyWorkspaceEditResult;
};

// The `workspace/didChangeWorkspaceFolders` notification is sent from the
// client to the server when the workspace folder configuration changes.
struct DidChangeWorkspaceFoldersNotification {
  static constexpr std::string_view kMethod =
      "workspace/didChangeWorkspaceFolders";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidChangeWorkspaceFoldersParams;
};

// The `window/workDoneProgress/cancel` notification is sent from  the client to
// the server to cancel a progress initiated on the server side.
struct WorkDoneProgressCancelNotification {
  static constexpr std::string_view kMethod = "window/workDoneProgress/cancel";
  static constexpr Sender kSender = Sender::Client;
  using Params = WorkDoneProgressCancelParams;
};

// The did create files notification is sent from the client to the server when
// files were created from within the client.
//
// @since 3.16.0
struct DidCreateFilesNotification {
  static constexpr std::string_view kMethod = "workspace/didCreateFiles";
  static constexpr Sender kSender = Sender::Client;
  using Params = CreateFilesParams;
  using RegistrationOptions = FileOperationRegistrationOptions;
};

// The did rename files notification is sent from the client to the server when
// files were renamed from within the client.
//
// @since 3.16.0
struct DidRenameFilesNotification {
  static constexpr std::string_view kMethod = "workspace/didRenameFiles";
  static constexpr Sender kSender = Sender::Client;
  using Params = RenameFilesParams;
  using RegistrationOptions = FileOperationRegistrationOptions;
};

// The will delete files request is sent from the client to the server before
// files are actually deleted as long as the deletion is triggered from within
// the client.
//
// @since 3.16.0
struct DidDeleteFilesNotification {
  static constexpr std::string_view kMethod = "workspace/didDeleteFiles";
  static constexpr Sender kSender = Sender::Client;
  using Params = DeleteFilesParams;
  using RegistrationOptions = FileOperationRegistrationOptions;
};

// A notification sent when a notebook opens.
//
// @since 3.17.0
struct DidOpenNotebookDocumentNotification {
  static constexpr std::string_view kMethod = "notebookDocument/didOpen";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidOpenNotebookDocumentParams;
  using RegistrationOptions = NotebookDocumentSyncRegistrationOptions;
};

struct DidChangeNotebookDocumentNotification {
  static constexpr std::string_view kMethod = "notebookDocument/didChange";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidChangeNotebookDocumentParams;
  using RegistrationOptions = NotebookDocumentSyncRegistrationOptions;
};

// A notification sent when a notebook document is saved.
//
// @since 3.17.0
struct DidSaveNotebookDocumentNotification {
  static constexpr std::string_view kMethod = "notebookDocument/didSave";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidSaveNotebookDocumentParams;
  using RegistrationOptions = NotebookDocumentSyncRegistrationOptions;
};

// A notification sent when a notebook closes.
//
// @since 3.17.0
struct DidCloseNotebookDocumentNotification {
  static constexpr std::string_view kMethod = "notebookDocument/didClose";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidCloseNotebookDocumentParams;
  using RegistrationOptions = NotebookDocumentSyncRegistrationOptions;
};

// The initialized notification is sent from the client to the
// server after the client is fully initialized and the server
// is allowed to send requests from the server to the client.
struct InitializedNotification {
  static constexpr std::string_view kMethod = "initialized";
  static constexpr Sender kSender = Sender::Client;
  using Params = InitializedParams;
};

// The exit event is sent from the client to the server to
// ask the server to exit its process.
struct ExitNotification {
  static constexpr std::string_view kMethod = "exit";
  static constexpr Sender kSender = Sender::Client;
};

// The configuration change notification is sent from the client to the server
// when the client's configuration has changed. The notification contains
// the changed configuration as defined by the language client.
struct DidChangeConfigurationNotification {
  static constexpr std::string_view kMethod =
      "workspace/didChangeConfiguration";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidChangeConfigurationParams;
  using RegistrationOptions = DidChangeConfigurationRegistrationOptions;
};

// The show message notification is sent from a server to a client to ask
// the client to display a particular message in the user interface.
struct ShowMessageNotification {
  static constexpr std::string_view kMethod = "window/showMessage";
  static constexpr Sender kSender = Sender::Server;
  using Params = ShowMessageParams;
};

// The log message notification is sent from the server to the client to ask
// the client to log a particular message.
struct LogMessageNotification {
  static constexpr std::string_view kMethod = "window/logMessage";
  static constexpr Sender kSender = Sender::Server;
  using Params = LogMessageParams;
};

// The telemetry event notification is sent from the server to the client to ask
// the client to log telemetry data.
struct TelemetryEventNotification {
  static constexpr std::string_view kMethod = "telemetry/event";
  static constexpr Sender kSender = Sender::Server;
  using Params = JsonValue;
};

// The document open notification is sent from the client to the server to
// signal newly opened text documents. The document's truth is now managed by
// the client and the server must not try to read the document's truth using the
// document's uri. Open in this sense means it is managed by the client. It
// doesn't necessarily mean that its content is presented in an editor. An open
// notification must not be sent more than once without a corresponding close
// notification send before. This means open and close notification must be
// balanced and the max open count is one.
struct DidOpenTextDocumentNotification {
  static constexpr std::string_view kMethod = "textDocument/didOpen";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidOpenTextDocumentParams;
  using RegistrationOptions = TextDocumentRegistrationOptions;
};

// The document change notification is sent from the client to the server to
// signal changes to a text document.
struct DidChangeTextDocumentNotification {
  static constexpr std::string_view kMethod = "textDocument/didChange";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidChangeTextDocumentParams;
  using RegistrationOptions = TextDocumentChangeRegistrationOptions;
};

// The document close notification is sent from the client to the server when
// the document got closed in the client. The document's truth now exists where
// the document's uri points to (e.g. if the document's uri is a file uri the
// truth now exists on disk). As with the open notification the close
// notification is about managing the document's content. Receiving a close
// notification doesn't mean that the document was open in an editor before. A
// close notification requires a previous open notification to be sent.
struct DidCloseTextDocumentNotification {
  static constexpr std::string_view kMethod = "textDocument/didClose";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidCloseTextDocumentParams;
  using RegistrationOptions = TextDocumentRegistrationOptions;
};

// The document save notification is sent from the client to the server when
// the document got saved in the client.
struct DidSaveTextDocumentNotification {
  static constexpr std::string_view kMethod = "textDocument/didSave";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidSaveTextDocumentParams;
  using RegistrationOptions = TextDocumentSaveRegistrationOptions;
};

// A document will save notification is sent from the client to the server
// before the document is actually saved.
struct WillSaveTextDocumentNotification {
  static constexpr std::string_view kMethod = "textDocument/willSave";
  static constexpr Sender kSender = Sender::Client;
  using Params = WillSaveTextDocumentParams;
  using RegistrationOptions = TextDocumentRegistrationOptions;
};

// The watched files notification is sent from the client to the server when
// the client detects changes to file watched by the language client.
struct DidChangeWatchedFilesNotification {
  static constexpr std::string_view kMethod = "workspace/didChangeWatchedFiles";
  static constexpr Sender kSender = Sender::Client;
  using Params = DidChangeWatchedFilesParams;
  using RegistrationOptions = DidChangeWatchedFilesRegistrationOptions;
};

// Diagnostics notification are sent from the server to the client to signal
// results of validation runs.
struct PublishDiagnosticsNotification {
  static constexpr std::string_view kMethod = "textDocument/publishDiagnostics";
  static constexpr Sender kSender = Sender::Server;
  using Params = PublishDiagnosticsParams;
};

struct SetTraceNotification {
  static constexpr std::string_view kMethod = "$/setTrace";
  static constexpr Sender kSender = Sender::Client;
  using Params = SetTraceParams;
};

struct LogTraceNotification {
  static constexpr std::string_view kMethod = "$/logTrace";
  static constexpr Sender kSender = Sender::Server;
  using Params = LogTraceParams;
};

struct CancelNotification {
  static constexpr std::string_view kMethod = "$/cancelRequest";
  static constexpr Sender kSender = Sender::Both;
  using Params = CancelParams;
};

struct ProgressNotification {
  static constexpr std::string_view kMethod = "$/progress";
  static constexpr Sender kSender = Sender::Both;
  using Params = ProgressParams;
};

// What `Serializer` reads and writes of each structure.

template <>
struct Properties<TextDocumentContentChangeEvent> {
  static void visit(auto& visitor) {
    visitor("range", &TextDocumentContentChangeEvent::range);
    visitor("text", &TextDocumentContentChangeEvent::text);
  }
};

template <>
struct Properties<TextDocumentIdentifier> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &TextDocumentIdentifier::uri);
  }
};

template <>
struct Properties<Position> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("line", &Position::line);
    visitor("character", &Position::character);
  }
};

template <>
struct Properties<ImplementationParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &ImplementationParams::textDocument);
    visitor("position", &ImplementationParams::position);
    visitor("workDoneToken", &ImplementationParams::workDoneToken);
    visitor("partialResultToken", &ImplementationParams::partialResultToken);
  }
};

template <>
struct Properties<Range> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("start", &Range::start);
    visitor("end", &Range::end);
  }
};

template <>
struct Properties<Location> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &Location::uri);
    visitor("range", &Location::range);
  }
};

template <>
struct Properties<WorkspaceFolder> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &WorkspaceFolder::uri);
    visitor("name", &WorkspaceFolder::name);
  }
};

template <>
struct Properties<RelativePattern> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("baseUri", &RelativePattern::baseUri);
    visitor("pattern", &RelativePattern::pattern);
  }
};

template <>
struct Properties<TextDocumentFilterLanguage> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("language", &TextDocumentFilterLanguage::language);
    visitor("scheme", &TextDocumentFilterLanguage::scheme);
    visitor("pattern", &TextDocumentFilterLanguage::pattern);
  }
};

template <>
struct Properties<TextDocumentFilterScheme> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("scheme", &TextDocumentFilterScheme::scheme);
    visitor("language", &TextDocumentFilterScheme::language);
    visitor("pattern", &TextDocumentFilterScheme::pattern);
  }
};

template <>
struct Properties<TextDocumentFilterPattern> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("pattern", &TextDocumentFilterPattern::pattern);
    visitor("language", &TextDocumentFilterPattern::language);
    visitor("scheme", &TextDocumentFilterPattern::scheme);
  }
};

template <>
struct Properties<NotebookDocumentFilterNotebookType> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebookType", &NotebookDocumentFilterNotebookType::notebookType);
    visitor("scheme", &NotebookDocumentFilterNotebookType::scheme);
    visitor("pattern", &NotebookDocumentFilterNotebookType::pattern);
  }
};

template <>
struct Properties<NotebookDocumentFilterScheme> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("scheme", &NotebookDocumentFilterScheme::scheme);
    visitor("notebookType", &NotebookDocumentFilterScheme::notebookType);
    visitor("pattern", &NotebookDocumentFilterScheme::pattern);
  }
};

template <>
struct Properties<NotebookDocumentFilterPattern> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("pattern", &NotebookDocumentFilterPattern::pattern);
    visitor("notebookType", &NotebookDocumentFilterPattern::notebookType);
    visitor("scheme", &NotebookDocumentFilterPattern::scheme);
  }
};

template <>
struct Properties<NotebookCellTextDocumentFilter> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebook", &NotebookCellTextDocumentFilter::notebook);
    visitor("language", &NotebookCellTextDocumentFilter::language);
  }
};

template <>
struct Properties<ImplementationRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &ImplementationRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &ImplementationRegistrationOptions::workDoneProgress);
    visitor("id", &ImplementationRegistrationOptions::id);
  }
};

template <>
struct Properties<TypeDefinitionParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &TypeDefinitionParams::textDocument);
    visitor("position", &TypeDefinitionParams::position);
    visitor("workDoneToken", &TypeDefinitionParams::workDoneToken);
    visitor("partialResultToken", &TypeDefinitionParams::partialResultToken);
  }
};

template <>
struct Properties<TypeDefinitionRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &TypeDefinitionRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &TypeDefinitionRegistrationOptions::workDoneProgress);
    visitor("id", &TypeDefinitionRegistrationOptions::id);
  }
};

template <>
struct Properties<WorkspaceFoldersChangeEvent> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("added", &WorkspaceFoldersChangeEvent::added);
    visitor("removed", &WorkspaceFoldersChangeEvent::removed);
  }
};

template <>
struct Properties<DidChangeWorkspaceFoldersParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("event", &DidChangeWorkspaceFoldersParams::event);
  }
};

template <>
struct Properties<ConfigurationItem> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("scopeUri", &ConfigurationItem::scopeUri);
    visitor("section", &ConfigurationItem::section);
  }
};

template <>
struct Properties<ConfigurationParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("items", &ConfigurationParams::items);
  }
};

template <>
struct Properties<DocumentColorParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentColorParams::textDocument);
    visitor("workDoneToken", &DocumentColorParams::workDoneToken);
    visitor("partialResultToken", &DocumentColorParams::partialResultToken);
  }
};

template <>
struct Properties<Color> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("red", &Color::red);
    visitor("green", &Color::green);
    visitor("blue", &Color::blue);
    visitor("alpha", &Color::alpha);
  }
};

template <>
struct Properties<ColorInformation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &ColorInformation::range);
    visitor("color", &ColorInformation::color);
  }
};

template <>
struct Properties<DocumentColorRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DocumentColorRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DocumentColorRegistrationOptions::workDoneProgress);
    visitor("id", &DocumentColorRegistrationOptions::id);
  }
};

template <>
struct Properties<ColorPresentationParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &ColorPresentationParams::textDocument);
    visitor("color", &ColorPresentationParams::color);
    visitor("range", &ColorPresentationParams::range);
    visitor("workDoneToken", &ColorPresentationParams::workDoneToken);
    visitor("partialResultToken", &ColorPresentationParams::partialResultToken);
  }
};

template <>
struct Properties<TextEdit> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &TextEdit::range);
    visitor("newText", &TextEdit::newText);
  }
};

template <>
struct Properties<ColorPresentation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("label", &ColorPresentation::label);
    visitor("textEdit", &ColorPresentation::textEdit);
    visitor("additionalTextEdits", &ColorPresentation::additionalTextEdits);
  }
};

template <>
struct Properties<FoldingRangeParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &FoldingRangeParams::textDocument);
    visitor("workDoneToken", &FoldingRangeParams::workDoneToken);
    visitor("partialResultToken", &FoldingRangeParams::partialResultToken);
  }
};

template <>
struct Properties<FoldingRange> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("startLine", &FoldingRange::startLine);
    visitor("endLine", &FoldingRange::endLine);
    visitor("startCharacter", &FoldingRange::startCharacter);
    visitor("endCharacter", &FoldingRange::endCharacter);
    visitor("kind", &FoldingRange::kind);
    visitor("collapsedText", &FoldingRange::collapsedText);
  }
};

template <>
struct Properties<FoldingRangeRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &FoldingRangeRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &FoldingRangeRegistrationOptions::workDoneProgress);
    visitor("id", &FoldingRangeRegistrationOptions::id);
  }
};

template <>
struct Properties<DeclarationParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DeclarationParams::textDocument);
    visitor("position", &DeclarationParams::position);
    visitor("workDoneToken", &DeclarationParams::workDoneToken);
    visitor("partialResultToken", &DeclarationParams::partialResultToken);
  }
};

template <>
struct Properties<DeclarationRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DeclarationRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DeclarationRegistrationOptions::workDoneProgress);
    visitor("id", &DeclarationRegistrationOptions::id);
  }
};

template <>
struct Properties<SelectionRangeParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &SelectionRangeParams::textDocument);
    visitor("positions", &SelectionRangeParams::positions);
    visitor("workDoneToken", &SelectionRangeParams::workDoneToken);
    visitor("partialResultToken", &SelectionRangeParams::partialResultToken);
  }
};

template <>
struct Properties<SelectionRange> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &SelectionRange::range);
    visitor("parent", &SelectionRange::parent);
  }
};

template <>
struct Properties<SelectionRangeRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &SelectionRangeRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &SelectionRangeRegistrationOptions::workDoneProgress);
    visitor("id", &SelectionRangeRegistrationOptions::id);
  }
};

template <>
struct Properties<WorkDoneProgressCreateParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("token", &WorkDoneProgressCreateParams::token);
  }
};

template <>
struct Properties<WorkDoneProgressCancelParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("token", &WorkDoneProgressCancelParams::token);
  }
};

template <>
struct Properties<CallHierarchyPrepareParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &CallHierarchyPrepareParams::textDocument);
    visitor("position", &CallHierarchyPrepareParams::position);
    visitor("workDoneToken", &CallHierarchyPrepareParams::workDoneToken);
  }
};

template <>
struct Properties<CallHierarchyItem> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &CallHierarchyItem::name);
    visitor("kind", &CallHierarchyItem::kind);
    visitor("uri", &CallHierarchyItem::uri);
    visitor("range", &CallHierarchyItem::range);
    visitor("selectionRange", &CallHierarchyItem::selectionRange);
    visitor("tags", &CallHierarchyItem::tags);
    visitor("detail", &CallHierarchyItem::detail);
    visitor("data", &CallHierarchyItem::data);
  }
};

template <>
struct Properties<CallHierarchyRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &CallHierarchyRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &CallHierarchyRegistrationOptions::workDoneProgress);
    visitor("id", &CallHierarchyRegistrationOptions::id);
  }
};

template <>
struct Properties<CallHierarchyIncomingCallsParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("item", &CallHierarchyIncomingCallsParams::item);
    visitor("workDoneToken", &CallHierarchyIncomingCallsParams::workDoneToken);
    visitor("partialResultToken",
            &CallHierarchyIncomingCallsParams::partialResultToken);
  }
};

template <>
struct Properties<CallHierarchyIncomingCall> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("from", &CallHierarchyIncomingCall::from);
    visitor("fromRanges", &CallHierarchyIncomingCall::fromRanges);
  }
};

template <>
struct Properties<CallHierarchyOutgoingCallsParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("item", &CallHierarchyOutgoingCallsParams::item);
    visitor("workDoneToken", &CallHierarchyOutgoingCallsParams::workDoneToken);
    visitor("partialResultToken",
            &CallHierarchyOutgoingCallsParams::partialResultToken);
  }
};

template <>
struct Properties<CallHierarchyOutgoingCall> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("to", &CallHierarchyOutgoingCall::to);
    visitor("fromRanges", &CallHierarchyOutgoingCall::fromRanges);
  }
};

template <>
struct Properties<SemanticTokensParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &SemanticTokensParams::textDocument);
    visitor("workDoneToken", &SemanticTokensParams::workDoneToken);
    visitor("partialResultToken", &SemanticTokensParams::partialResultToken);
  }
};

template <>
struct Properties<SemanticTokens> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("data", &SemanticTokens::data);
    visitor("resultId", &SemanticTokens::resultId);
  }
};

template <>
struct Properties<SemanticTokensPartialResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("data", &SemanticTokensPartialResult::data);
  }
};

template <>
struct Properties<SemanticTokensLegend> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("tokenTypes", &SemanticTokensLegend::tokenTypes);
    visitor("tokenModifiers", &SemanticTokensLegend::tokenModifiers);
  }
};

template <>
struct Properties<SemanticTokensFullDelta> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("delta", &SemanticTokensFullDelta::delta);
  }
};

template <>
struct Properties<SemanticTokensRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &SemanticTokensRegistrationOptions::documentSelector);
    visitor("legend", &SemanticTokensRegistrationOptions::legend);
    visitor("workDoneProgress",
            &SemanticTokensRegistrationOptions::workDoneProgress);
    visitor("range", &SemanticTokensRegistrationOptions::range);
    visitor("full", &SemanticTokensRegistrationOptions::full);
    visitor("id", &SemanticTokensRegistrationOptions::id);
  }
};

template <>
struct Properties<SemanticTokensDeltaParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &SemanticTokensDeltaParams::textDocument);
    visitor("previousResultId", &SemanticTokensDeltaParams::previousResultId);
    visitor("workDoneToken", &SemanticTokensDeltaParams::workDoneToken);
    visitor("partialResultToken",
            &SemanticTokensDeltaParams::partialResultToken);
  }
};

template <>
struct Properties<SemanticTokensEdit> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("start", &SemanticTokensEdit::start);
    visitor("deleteCount", &SemanticTokensEdit::deleteCount);
    visitor("data", &SemanticTokensEdit::data);
  }
};

template <>
struct Properties<SemanticTokensDelta> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("edits", &SemanticTokensDelta::edits);
    visitor("resultId", &SemanticTokensDelta::resultId);
  }
};

template <>
struct Properties<SemanticTokensDeltaPartialResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("edits", &SemanticTokensDeltaPartialResult::edits);
  }
};

template <>
struct Properties<SemanticTokensRangeParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &SemanticTokensRangeParams::textDocument);
    visitor("range", &SemanticTokensRangeParams::range);
    visitor("workDoneToken", &SemanticTokensRangeParams::workDoneToken);
    visitor("partialResultToken",
            &SemanticTokensRangeParams::partialResultToken);
  }
};

template <>
struct Properties<ShowDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &ShowDocumentParams::uri);
    visitor("external", &ShowDocumentParams::external);
    visitor("takeFocus", &ShowDocumentParams::takeFocus);
    visitor("selection", &ShowDocumentParams::selection);
  }
};

template <>
struct Properties<ShowDocumentResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("success", &ShowDocumentResult::success);
  }
};

template <>
struct Properties<LinkedEditingRangeParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &LinkedEditingRangeParams::textDocument);
    visitor("position", &LinkedEditingRangeParams::position);
    visitor("workDoneToken", &LinkedEditingRangeParams::workDoneToken);
  }
};

template <>
struct Properties<LinkedEditingRanges> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("ranges", &LinkedEditingRanges::ranges);
    visitor("wordPattern", &LinkedEditingRanges::wordPattern);
  }
};

template <>
struct Properties<LinkedEditingRangeRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &LinkedEditingRangeRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &LinkedEditingRangeRegistrationOptions::workDoneProgress);
    visitor("id", &LinkedEditingRangeRegistrationOptions::id);
  }
};

template <>
struct Properties<FileCreate> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &FileCreate::uri);
  }
};

template <>
struct Properties<CreateFilesParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("files", &CreateFilesParams::files);
  }
};

template <>
struct Properties<OptionalVersionedTextDocumentIdentifier> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &OptionalVersionedTextDocumentIdentifier::uri);
    visitor.nullable("version",
                     &OptionalVersionedTextDocumentIdentifier::version);
  }
};

template <>
struct Properties<AnnotatedTextEdit> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &AnnotatedTextEdit::range);
    visitor("newText", &AnnotatedTextEdit::newText);
    visitor("annotationId", &AnnotatedTextEdit::annotationId);
  }
};

template <>
struct Properties<StringValue> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", StringValue::kind);
    visitor("value", &StringValue::value);
  }
};

template <>
struct Properties<SnippetTextEdit> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &SnippetTextEdit::range);
    visitor("snippet", &SnippetTextEdit::snippet);
    visitor("annotationId", &SnippetTextEdit::annotationId);
  }
};

template <>
struct Properties<TextDocumentEdit> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &TextDocumentEdit::textDocument);
    visitor("edits", &TextDocumentEdit::edits);
  }
};

template <>
struct Properties<CreateFileOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("overwrite", &CreateFileOptions::overwrite);
    visitor("ignoreIfExists", &CreateFileOptions::ignoreIfExists);
  }
};

template <>
struct Properties<CreateFile> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", CreateFile::kind);
    visitor("uri", &CreateFile::uri);
    visitor("annotationId", &CreateFile::annotationId);
    visitor("options", &CreateFile::options);
  }
};

template <>
struct Properties<RenameFileOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("overwrite", &RenameFileOptions::overwrite);
    visitor("ignoreIfExists", &RenameFileOptions::ignoreIfExists);
  }
};

template <>
struct Properties<RenameFile> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", RenameFile::kind);
    visitor("oldUri", &RenameFile::oldUri);
    visitor("newUri", &RenameFile::newUri);
    visitor("annotationId", &RenameFile::annotationId);
    visitor("options", &RenameFile::options);
  }
};

template <>
struct Properties<DeleteFileOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("recursive", &DeleteFileOptions::recursive);
    visitor("ignoreIfNotExists", &DeleteFileOptions::ignoreIfNotExists);
  }
};

template <>
struct Properties<DeleteFile> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", DeleteFile::kind);
    visitor("uri", &DeleteFile::uri);
    visitor("annotationId", &DeleteFile::annotationId);
    visitor("options", &DeleteFile::options);
  }
};

template <>
struct Properties<ChangeAnnotation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("label", &ChangeAnnotation::label);
    visitor("needsConfirmation", &ChangeAnnotation::needsConfirmation);
    visitor("description", &ChangeAnnotation::description);
  }
};

template <>
struct Properties<WorkspaceEdit> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("changes", &WorkspaceEdit::changes);
    visitor("documentChanges", &WorkspaceEdit::documentChanges);
    visitor("changeAnnotations", &WorkspaceEdit::changeAnnotations);
  }
};

template <>
struct Properties<FileOperationPatternOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("ignoreCase", &FileOperationPatternOptions::ignoreCase);
  }
};

template <>
struct Properties<FileOperationPattern> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("glob", &FileOperationPattern::glob);
    visitor("matches", &FileOperationPattern::matches);
    visitor("options", &FileOperationPattern::options);
  }
};

template <>
struct Properties<FileOperationFilter> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("pattern", &FileOperationFilter::pattern);
    visitor("scheme", &FileOperationFilter::scheme);
  }
};

template <>
struct Properties<FileOperationRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("filters", &FileOperationRegistrationOptions::filters);
  }
};

template <>
struct Properties<FileRename> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("oldUri", &FileRename::oldUri);
    visitor("newUri", &FileRename::newUri);
  }
};

template <>
struct Properties<RenameFilesParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("files", &RenameFilesParams::files);
  }
};

template <>
struct Properties<FileDelete> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &FileDelete::uri);
  }
};

template <>
struct Properties<DeleteFilesParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("files", &DeleteFilesParams::files);
  }
};

template <>
struct Properties<MonikerParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &MonikerParams::textDocument);
    visitor("position", &MonikerParams::position);
    visitor("workDoneToken", &MonikerParams::workDoneToken);
    visitor("partialResultToken", &MonikerParams::partialResultToken);
  }
};

template <>
struct Properties<Moniker> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("scheme", &Moniker::scheme);
    visitor("identifier", &Moniker::identifier);
    visitor("unique", &Moniker::unique);
    visitor("kind", &Moniker::kind);
  }
};

template <>
struct Properties<MonikerRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &MonikerRegistrationOptions::documentSelector);
    visitor("workDoneProgress", &MonikerRegistrationOptions::workDoneProgress);
  }
};

template <>
struct Properties<TypeHierarchyPrepareParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &TypeHierarchyPrepareParams::textDocument);
    visitor("position", &TypeHierarchyPrepareParams::position);
    visitor("workDoneToken", &TypeHierarchyPrepareParams::workDoneToken);
  }
};

template <>
struct Properties<TypeHierarchyItem> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &TypeHierarchyItem::name);
    visitor("kind", &TypeHierarchyItem::kind);
    visitor("uri", &TypeHierarchyItem::uri);
    visitor("range", &TypeHierarchyItem::range);
    visitor("selectionRange", &TypeHierarchyItem::selectionRange);
    visitor("tags", &TypeHierarchyItem::tags);
    visitor("detail", &TypeHierarchyItem::detail);
    visitor("data", &TypeHierarchyItem::data);
  }
};

template <>
struct Properties<TypeHierarchyRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &TypeHierarchyRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &TypeHierarchyRegistrationOptions::workDoneProgress);
    visitor("id", &TypeHierarchyRegistrationOptions::id);
  }
};

template <>
struct Properties<TypeHierarchySupertypesParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("item", &TypeHierarchySupertypesParams::item);
    visitor("workDoneToken", &TypeHierarchySupertypesParams::workDoneToken);
    visitor("partialResultToken",
            &TypeHierarchySupertypesParams::partialResultToken);
  }
};

template <>
struct Properties<TypeHierarchySubtypesParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("item", &TypeHierarchySubtypesParams::item);
    visitor("workDoneToken", &TypeHierarchySubtypesParams::workDoneToken);
    visitor("partialResultToken",
            &TypeHierarchySubtypesParams::partialResultToken);
  }
};

template <>
struct Properties<InlineValueContext> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("frameId", &InlineValueContext::frameId);
    visitor("stoppedLocation", &InlineValueContext::stoppedLocation);
  }
};

template <>
struct Properties<InlineValueParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &InlineValueParams::textDocument);
    visitor("range", &InlineValueParams::range);
    visitor("context", &InlineValueParams::context);
    visitor("workDoneToken", &InlineValueParams::workDoneToken);
    visitor("partialResultToken", &InlineValueParams::partialResultToken);
  }
};

template <>
struct Properties<InlineValueRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &InlineValueRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &InlineValueRegistrationOptions::workDoneProgress);
    visitor("id", &InlineValueRegistrationOptions::id);
  }
};

template <>
struct Properties<InlayHintParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &InlayHintParams::textDocument);
    visitor("range", &InlayHintParams::range);
    visitor("workDoneToken", &InlayHintParams::workDoneToken);
    visitor("partialResultToken", &InlayHintParams::partialResultToken);
  }
};

template <>
struct Properties<MarkupContent> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("kind", &MarkupContent::kind);
    visitor("value", &MarkupContent::value);
  }
};

template <>
struct Properties<Command> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("title", &Command::title);
    visitor("command", &Command::command);
    visitor("tooltip", &Command::tooltip);
    visitor("arguments", &Command::arguments);
  }
};

template <>
struct Properties<InlayHintLabelPart> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("value", &InlayHintLabelPart::value);
    visitor("tooltip", &InlayHintLabelPart::tooltip);
    visitor("location", &InlayHintLabelPart::location);
    visitor("command", &InlayHintLabelPart::command);
  }
};

template <>
struct Properties<InlayHint> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("position", &InlayHint::position);
    visitor("label", &InlayHint::label);
    visitor("kind", &InlayHint::kind);
    visitor("textEdits", &InlayHint::textEdits);
    visitor("tooltip", &InlayHint::tooltip);
    visitor("paddingLeft", &InlayHint::paddingLeft);
    visitor("paddingRight", &InlayHint::paddingRight);
    visitor("data", &InlayHint::data);
  }
};

template <>
struct Properties<InlayHintRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &InlayHintRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &InlayHintRegistrationOptions::workDoneProgress);
    visitor("resolveProvider", &InlayHintRegistrationOptions::resolveProvider);
    visitor("id", &InlayHintRegistrationOptions::id);
  }
};

template <>
struct Properties<DocumentDiagnosticParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentDiagnosticParams::textDocument);
    visitor("workDoneToken", &DocumentDiagnosticParams::workDoneToken);
    visitor("partialResultToken",
            &DocumentDiagnosticParams::partialResultToken);
    visitor("identifier", &DocumentDiagnosticParams::identifier);
    visitor("previousResultId", &DocumentDiagnosticParams::previousResultId);
  }
};

template <>
struct Properties<DiagnosticServerCancellationData> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("retriggerRequest",
            &DiagnosticServerCancellationData::retriggerRequest);
  }
};

template <>
struct Properties<DiagnosticRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DiagnosticRegistrationOptions::documentSelector);
    visitor("interFileDependencies",
            &DiagnosticRegistrationOptions::interFileDependencies);
    visitor("workspaceDiagnostics",
            &DiagnosticRegistrationOptions::workspaceDiagnostics);
    visitor("workDoneProgress",
            &DiagnosticRegistrationOptions::workDoneProgress);
    visitor("identifier", &DiagnosticRegistrationOptions::identifier);
    visitor("id", &DiagnosticRegistrationOptions::id);
  }
};

template <>
struct Properties<PreviousResultId> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &PreviousResultId::uri);
    visitor("value", &PreviousResultId::value);
  }
};

template <>
struct Properties<WorkspaceDiagnosticParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("previousResultIds", &WorkspaceDiagnosticParams::previousResultIds);
    visitor("workDoneToken", &WorkspaceDiagnosticParams::workDoneToken);
    visitor("partialResultToken",
            &WorkspaceDiagnosticParams::partialResultToken);
    visitor("identifier", &WorkspaceDiagnosticParams::identifier);
  }
};

template <>
struct Properties<CodeDescription> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("href", &CodeDescription::href);
  }
};

template <>
struct Properties<DiagnosticRelatedInformation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("location", &DiagnosticRelatedInformation::location);
    visitor("message", &DiagnosticRelatedInformation::message);
  }
};

template <>
struct Properties<Diagnostic> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &Diagnostic::range);
    visitor("message", &Diagnostic::message);
    visitor("severity", &Diagnostic::severity);
    visitor("code", &Diagnostic::code);
    visitor("codeDescription", &Diagnostic::codeDescription);
    visitor("source", &Diagnostic::source);
    visitor("tags", &Diagnostic::tags);
    visitor("relatedInformation", &Diagnostic::relatedInformation);
    visitor("data", &Diagnostic::data);
  }
};

template <>
struct Properties<WorkspaceFullDocumentDiagnosticReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", WorkspaceFullDocumentDiagnosticReport::kind);
    visitor("items", &WorkspaceFullDocumentDiagnosticReport::items);
    visitor("uri", &WorkspaceFullDocumentDiagnosticReport::uri);
    visitor.nullable("version",
                     &WorkspaceFullDocumentDiagnosticReport::version);
    visitor("resultId", &WorkspaceFullDocumentDiagnosticReport::resultId);
  }
};

template <>
struct Properties<WorkspaceUnchangedDocumentDiagnosticReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", WorkspaceUnchangedDocumentDiagnosticReport::kind);
    visitor("resultId", &WorkspaceUnchangedDocumentDiagnosticReport::resultId);
    visitor("uri", &WorkspaceUnchangedDocumentDiagnosticReport::uri);
    visitor.nullable("version",
                     &WorkspaceUnchangedDocumentDiagnosticReport::version);
  }
};

template <>
struct Properties<WorkspaceDiagnosticReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("items", &WorkspaceDiagnosticReport::items);
  }
};

template <>
struct Properties<WorkspaceDiagnosticReportPartialResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("items", &WorkspaceDiagnosticReportPartialResult::items);
  }
};

template <>
struct Properties<ExecutionSummary> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("executionOrder", &ExecutionSummary::executionOrder);
    visitor("success", &ExecutionSummary::success);
  }
};

template <>
struct Properties<NotebookCell> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("kind", &NotebookCell::kind);
    visitor("document", &NotebookCell::document);
    visitor("metadata", &NotebookCell::metadata);
    visitor("executionSummary", &NotebookCell::executionSummary);
  }
};

template <>
struct Properties<NotebookDocument> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &NotebookDocument::uri);
    visitor("notebookType", &NotebookDocument::notebookType);
    visitor("version", &NotebookDocument::version);
    visitor("cells", &NotebookDocument::cells);
    visitor("metadata", &NotebookDocument::metadata);
  }
};

template <>
struct Properties<TextDocumentItem> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &TextDocumentItem::uri);
    visitor("languageId", &TextDocumentItem::languageId);
    visitor("version", &TextDocumentItem::version);
    visitor("text", &TextDocumentItem::text);
  }
};

template <>
struct Properties<DidOpenNotebookDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebookDocument",
            &DidOpenNotebookDocumentParams::notebookDocument);
    visitor("cellTextDocuments",
            &DidOpenNotebookDocumentParams::cellTextDocuments);
  }
};

template <>
struct Properties<NotebookCellLanguage> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("language", &NotebookCellLanguage::language);
  }
};

template <>
struct Properties<NotebookDocumentFilterWithNotebook> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebook", &NotebookDocumentFilterWithNotebook::notebook);
    visitor("cells", &NotebookDocumentFilterWithNotebook::cells);
  }
};

template <>
struct Properties<NotebookDocumentFilterWithCells> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("cells", &NotebookDocumentFilterWithCells::cells);
    visitor("notebook", &NotebookDocumentFilterWithCells::notebook);
  }
};

template <>
struct Properties<NotebookDocumentSyncRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebookSelector",
            &NotebookDocumentSyncRegistrationOptions::notebookSelector);
    visitor("save", &NotebookDocumentSyncRegistrationOptions::save);
    visitor("id", &NotebookDocumentSyncRegistrationOptions::id);
  }
};

template <>
struct Properties<VersionedNotebookDocumentIdentifier> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("version", &VersionedNotebookDocumentIdentifier::version);
    visitor("uri", &VersionedNotebookDocumentIdentifier::uri);
  }
};

template <>
struct Properties<NotebookCellArrayChange> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("start", &NotebookCellArrayChange::start);
    visitor("deleteCount", &NotebookCellArrayChange::deleteCount);
    visitor("cells", &NotebookCellArrayChange::cells);
  }
};

template <>
struct Properties<NotebookDocumentCellChangeStructure> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("array", &NotebookDocumentCellChangeStructure::array);
    visitor("didOpen", &NotebookDocumentCellChangeStructure::didOpen);
    visitor("didClose", &NotebookDocumentCellChangeStructure::didClose);
  }
};

template <>
struct Properties<VersionedTextDocumentIdentifier> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &VersionedTextDocumentIdentifier::uri);
    visitor("version", &VersionedTextDocumentIdentifier::version);
  }
};

template <>
struct Properties<NotebookDocumentCellContentChanges> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("document", &NotebookDocumentCellContentChanges::document);
    visitor("changes", &NotebookDocumentCellContentChanges::changes);
  }
};

template <>
struct Properties<NotebookDocumentCellChanges> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("structure", &NotebookDocumentCellChanges::structure);
    visitor("data", &NotebookDocumentCellChanges::data);
    visitor("textContent", &NotebookDocumentCellChanges::textContent);
  }
};

template <>
struct Properties<NotebookDocumentChangeEvent> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("metadata", &NotebookDocumentChangeEvent::metadata);
    visitor("cells", &NotebookDocumentChangeEvent::cells);
  }
};

template <>
struct Properties<DidChangeNotebookDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebookDocument",
            &DidChangeNotebookDocumentParams::notebookDocument);
    visitor("change", &DidChangeNotebookDocumentParams::change);
  }
};

template <>
struct Properties<NotebookDocumentIdentifier> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &NotebookDocumentIdentifier::uri);
  }
};

template <>
struct Properties<DidSaveNotebookDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebookDocument",
            &DidSaveNotebookDocumentParams::notebookDocument);
  }
};

template <>
struct Properties<DidCloseNotebookDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebookDocument",
            &DidCloseNotebookDocumentParams::notebookDocument);
    visitor("cellTextDocuments",
            &DidCloseNotebookDocumentParams::cellTextDocuments);
  }
};

template <>
struct Properties<SelectedCompletionInfo> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &SelectedCompletionInfo::range);
    visitor("text", &SelectedCompletionInfo::text);
  }
};

template <>
struct Properties<InlineCompletionContext> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("triggerKind", &InlineCompletionContext::triggerKind);
    visitor("selectedCompletionInfo",
            &InlineCompletionContext::selectedCompletionInfo);
  }
};

template <>
struct Properties<InlineCompletionParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &InlineCompletionParams::textDocument);
    visitor("position", &InlineCompletionParams::position);
    visitor("context", &InlineCompletionParams::context);
    visitor("workDoneToken", &InlineCompletionParams::workDoneToken);
    visitor("partialResultToken", &InlineCompletionParams::partialResultToken);
  }
};

template <>
struct Properties<InlineCompletionItem> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("insertText", &InlineCompletionItem::insertText);
    visitor("filterText", &InlineCompletionItem::filterText);
    visitor("range", &InlineCompletionItem::range);
    visitor("command", &InlineCompletionItem::command);
  }
};

template <>
struct Properties<InlineCompletionList> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("items", &InlineCompletionList::items);
  }
};

template <>
struct Properties<InlineCompletionRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &InlineCompletionRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &InlineCompletionRegistrationOptions::workDoneProgress);
    visitor("id", &InlineCompletionRegistrationOptions::id);
  }
};

template <>
struct Properties<TextDocumentContentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &TextDocumentContentParams::uri);
  }
};

template <>
struct Properties<TextDocumentContentResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("text", &TextDocumentContentResult::text);
  }
};

template <>
struct Properties<TextDocumentContentRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("schemes", &TextDocumentContentRegistrationOptions::schemes);
    visitor("id", &TextDocumentContentRegistrationOptions::id);
  }
};

template <>
struct Properties<TextDocumentContentRefreshParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &TextDocumentContentRefreshParams::uri);
  }
};

template <>
struct Properties<Registration> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("id", &Registration::id);
    visitor("method", &Registration::method);
    visitor("registerOptions", &Registration::registerOptions);
  }
};

template <>
struct Properties<RegistrationParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("registrations", &RegistrationParams::registrations);
  }
};

template <>
struct Properties<Unregistration> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("id", &Unregistration::id);
    visitor("method", &Unregistration::method);
  }
};

template <>
struct Properties<UnregistrationParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("unregisterations", &UnregistrationParams::unregisterations);
  }
};

template <>
struct Properties<ChangeAnnotationsSupportOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("groupsOnLabel", &ChangeAnnotationsSupportOptions::groupsOnLabel);
  }
};

template <>
struct Properties<WorkspaceEditClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("documentChanges",
            &WorkspaceEditClientCapabilities::documentChanges);
    visitor("resourceOperations",
            &WorkspaceEditClientCapabilities::resourceOperations);
    visitor("failureHandling",
            &WorkspaceEditClientCapabilities::failureHandling);
    visitor("normalizesLineEndings",
            &WorkspaceEditClientCapabilities::normalizesLineEndings);
    visitor("changeAnnotationSupport",
            &WorkspaceEditClientCapabilities::changeAnnotationSupport);
    visitor("metadataSupport",
            &WorkspaceEditClientCapabilities::metadataSupport);
    visitor("snippetEditSupport",
            &WorkspaceEditClientCapabilities::snippetEditSupport);
  }
};

template <>
struct Properties<DidChangeConfigurationClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DidChangeConfigurationClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<DidChangeWatchedFilesClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DidChangeWatchedFilesClientCapabilities::dynamicRegistration);
    visitor("relativePatternSupport",
            &DidChangeWatchedFilesClientCapabilities::relativePatternSupport);
  }
};

template <>
struct Properties<ClientSymbolKindOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &ClientSymbolKindOptions::valueSet);
  }
};

template <>
struct Properties<ClientSymbolTagOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &ClientSymbolTagOptions::valueSet);
  }
};

template <>
struct Properties<ClientSymbolResolveOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("properties", &ClientSymbolResolveOptions::properties);
  }
};

template <>
struct Properties<WorkspaceSymbolClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &WorkspaceSymbolClientCapabilities::dynamicRegistration);
    visitor("symbolKind", &WorkspaceSymbolClientCapabilities::symbolKind);
    visitor("tagSupport", &WorkspaceSymbolClientCapabilities::tagSupport);
    visitor("resolveSupport",
            &WorkspaceSymbolClientCapabilities::resolveSupport);
  }
};

template <>
struct Properties<ExecuteCommandClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &ExecuteCommandClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<SemanticTokensWorkspaceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("refreshSupport",
            &SemanticTokensWorkspaceClientCapabilities::refreshSupport);
  }
};

template <>
struct Properties<CodeLensWorkspaceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("refreshSupport",
            &CodeLensWorkspaceClientCapabilities::refreshSupport);
  }
};

template <>
struct Properties<FileOperationClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &FileOperationClientCapabilities::dynamicRegistration);
    visitor("didCreate", &FileOperationClientCapabilities::didCreate);
    visitor("willCreate", &FileOperationClientCapabilities::willCreate);
    visitor("didRename", &FileOperationClientCapabilities::didRename);
    visitor("willRename", &FileOperationClientCapabilities::willRename);
    visitor("didDelete", &FileOperationClientCapabilities::didDelete);
    visitor("willDelete", &FileOperationClientCapabilities::willDelete);
  }
};

template <>
struct Properties<InlineValueWorkspaceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("refreshSupport",
            &InlineValueWorkspaceClientCapabilities::refreshSupport);
  }
};

template <>
struct Properties<InlayHintWorkspaceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("refreshSupport",
            &InlayHintWorkspaceClientCapabilities::refreshSupport);
  }
};

template <>
struct Properties<DiagnosticWorkspaceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("refreshSupport",
            &DiagnosticWorkspaceClientCapabilities::refreshSupport);
  }
};

template <>
struct Properties<FoldingRangeWorkspaceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("refreshSupport",
            &FoldingRangeWorkspaceClientCapabilities::refreshSupport);
  }
};

template <>
struct Properties<TextDocumentContentClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &TextDocumentContentClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<WorkspaceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("applyEdit", &WorkspaceClientCapabilities::applyEdit);
    visitor("workspaceEdit", &WorkspaceClientCapabilities::workspaceEdit);
    visitor("didChangeConfiguration",
            &WorkspaceClientCapabilities::didChangeConfiguration);
    visitor("didChangeWatchedFiles",
            &WorkspaceClientCapabilities::didChangeWatchedFiles);
    visitor("symbol", &WorkspaceClientCapabilities::symbol);
    visitor("executeCommand", &WorkspaceClientCapabilities::executeCommand);
    visitor("workspaceFolders", &WorkspaceClientCapabilities::workspaceFolders);
    visitor("configuration", &WorkspaceClientCapabilities::configuration);
    visitor("semanticTokens", &WorkspaceClientCapabilities::semanticTokens);
    visitor("codeLens", &WorkspaceClientCapabilities::codeLens);
    visitor("fileOperations", &WorkspaceClientCapabilities::fileOperations);
    visitor("inlineValue", &WorkspaceClientCapabilities::inlineValue);
    visitor("inlayHint", &WorkspaceClientCapabilities::inlayHint);
    visitor("diagnostics", &WorkspaceClientCapabilities::diagnostics);
    visitor("foldingRange", &WorkspaceClientCapabilities::foldingRange);
    visitor("textDocumentContent",
            &WorkspaceClientCapabilities::textDocumentContent);
  }
};

template <>
struct Properties<TextDocumentSyncClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &TextDocumentSyncClientCapabilities::dynamicRegistration);
    visitor("willSave", &TextDocumentSyncClientCapabilities::willSave);
    visitor("willSaveWaitUntil",
            &TextDocumentSyncClientCapabilities::willSaveWaitUntil);
    visitor("didSave", &TextDocumentSyncClientCapabilities::didSave);
  }
};

template <>
struct Properties<TextDocumentFilterClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("relativePatternSupport",
            &TextDocumentFilterClientCapabilities::relativePatternSupport);
  }
};

template <>
struct Properties<CompletionItemTagOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &CompletionItemTagOptions::valueSet);
  }
};

template <>
struct Properties<ClientCompletionItemResolveOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("properties", &ClientCompletionItemResolveOptions::properties);
  }
};

template <>
struct Properties<ClientCompletionItemInsertTextModeOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &ClientCompletionItemInsertTextModeOptions::valueSet);
  }
};

template <>
struct Properties<ClientCompletionItemOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("snippetSupport", &ClientCompletionItemOptions::snippetSupport);
    visitor("commitCharactersSupport",
            &ClientCompletionItemOptions::commitCharactersSupport);
    visitor("documentationFormat",
            &ClientCompletionItemOptions::documentationFormat);
    visitor("deprecatedSupport",
            &ClientCompletionItemOptions::deprecatedSupport);
    visitor("preselectSupport", &ClientCompletionItemOptions::preselectSupport);
    visitor("tagSupport", &ClientCompletionItemOptions::tagSupport);
    visitor("insertReplaceSupport",
            &ClientCompletionItemOptions::insertReplaceSupport);
    visitor("resolveSupport", &ClientCompletionItemOptions::resolveSupport);
    visitor("insertTextModeSupport",
            &ClientCompletionItemOptions::insertTextModeSupport);
    visitor("labelDetailsSupport",
            &ClientCompletionItemOptions::labelDetailsSupport);
  }
};

template <>
struct Properties<ClientCompletionItemOptionsKind> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &ClientCompletionItemOptionsKind::valueSet);
  }
};

template <>
struct Properties<CompletionListCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("itemDefaults", &CompletionListCapabilities::itemDefaults);
    visitor("applyKindSupport", &CompletionListCapabilities::applyKindSupport);
  }
};

template <>
struct Properties<CompletionClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &CompletionClientCapabilities::dynamicRegistration);
    visitor("completionItem", &CompletionClientCapabilities::completionItem);
    visitor("completionItemKind",
            &CompletionClientCapabilities::completionItemKind);
    visitor("insertTextMode", &CompletionClientCapabilities::insertTextMode);
    visitor("contextSupport", &CompletionClientCapabilities::contextSupport);
    visitor("completionList", &CompletionClientCapabilities::completionList);
  }
};

template <>
struct Properties<HoverClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &HoverClientCapabilities::dynamicRegistration);
    visitor("contentFormat", &HoverClientCapabilities::contentFormat);
  }
};

template <>
struct Properties<ClientSignatureParameterInformationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("labelOffsetSupport",
            &ClientSignatureParameterInformationOptions::labelOffsetSupport);
  }
};

template <>
struct Properties<ClientSignatureInformationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("documentationFormat",
            &ClientSignatureInformationOptions::documentationFormat);
    visitor("parameterInformation",
            &ClientSignatureInformationOptions::parameterInformation);
    visitor("activeParameterSupport",
            &ClientSignatureInformationOptions::activeParameterSupport);
    visitor("noActiveParameterSupport",
            &ClientSignatureInformationOptions::noActiveParameterSupport);
  }
};

template <>
struct Properties<SignatureHelpClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &SignatureHelpClientCapabilities::dynamicRegistration);
    visitor("signatureInformation",
            &SignatureHelpClientCapabilities::signatureInformation);
    visitor("contextSupport", &SignatureHelpClientCapabilities::contextSupport);
  }
};

template <>
struct Properties<DeclarationClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DeclarationClientCapabilities::dynamicRegistration);
    visitor("linkSupport", &DeclarationClientCapabilities::linkSupport);
  }
};

template <>
struct Properties<DefinitionClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DefinitionClientCapabilities::dynamicRegistration);
    visitor("linkSupport", &DefinitionClientCapabilities::linkSupport);
  }
};

template <>
struct Properties<TypeDefinitionClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &TypeDefinitionClientCapabilities::dynamicRegistration);
    visitor("linkSupport", &TypeDefinitionClientCapabilities::linkSupport);
  }
};

template <>
struct Properties<ImplementationClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &ImplementationClientCapabilities::dynamicRegistration);
    visitor("linkSupport", &ImplementationClientCapabilities::linkSupport);
  }
};

template <>
struct Properties<ReferenceClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &ReferenceClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<DocumentHighlightClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DocumentHighlightClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<DocumentSymbolClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DocumentSymbolClientCapabilities::dynamicRegistration);
    visitor("symbolKind", &DocumentSymbolClientCapabilities::symbolKind);
    visitor(
        "hierarchicalDocumentSymbolSupport",
        &DocumentSymbolClientCapabilities::hierarchicalDocumentSymbolSupport);
    visitor("tagSupport", &DocumentSymbolClientCapabilities::tagSupport);
    visitor("labelSupport", &DocumentSymbolClientCapabilities::labelSupport);
  }
};

template <>
struct Properties<ClientCodeActionKindOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &ClientCodeActionKindOptions::valueSet);
  }
};

template <>
struct Properties<ClientCodeActionLiteralOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("codeActionKind", &ClientCodeActionLiteralOptions::codeActionKind);
  }
};

template <>
struct Properties<ClientCodeActionResolveOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("properties", &ClientCodeActionResolveOptions::properties);
  }
};

template <>
struct Properties<CodeActionTagOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &CodeActionTagOptions::valueSet);
  }
};

template <>
struct Properties<CodeActionClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &CodeActionClientCapabilities::dynamicRegistration);
    visitor("codeActionLiteralSupport",
            &CodeActionClientCapabilities::codeActionLiteralSupport);
    visitor("isPreferredSupport",
            &CodeActionClientCapabilities::isPreferredSupport);
    visitor("disabledSupport", &CodeActionClientCapabilities::disabledSupport);
    visitor("dataSupport", &CodeActionClientCapabilities::dataSupport);
    visitor("resolveSupport", &CodeActionClientCapabilities::resolveSupport);
    visitor("honorsChangeAnnotations",
            &CodeActionClientCapabilities::honorsChangeAnnotations);
    visitor("documentationSupport",
            &CodeActionClientCapabilities::documentationSupport);
    visitor("tagSupport", &CodeActionClientCapabilities::tagSupport);
  }
};

template <>
struct Properties<ClientCodeLensResolveOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("properties", &ClientCodeLensResolveOptions::properties);
  }
};

template <>
struct Properties<CodeLensClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &CodeLensClientCapabilities::dynamicRegistration);
    visitor("resolveSupport", &CodeLensClientCapabilities::resolveSupport);
  }
};

template <>
struct Properties<DocumentLinkClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DocumentLinkClientCapabilities::dynamicRegistration);
    visitor("tooltipSupport", &DocumentLinkClientCapabilities::tooltipSupport);
  }
};

template <>
struct Properties<DocumentColorClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DocumentColorClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<DocumentFormattingClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DocumentFormattingClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<DocumentRangeFormattingClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DocumentRangeFormattingClientCapabilities::dynamicRegistration);
    visitor("rangesSupport",
            &DocumentRangeFormattingClientCapabilities::rangesSupport);
  }
};

template <>
struct Properties<DocumentOnTypeFormattingClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &DocumentOnTypeFormattingClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<RenameClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &RenameClientCapabilities::dynamicRegistration);
    visitor("prepareSupport", &RenameClientCapabilities::prepareSupport);
    visitor("prepareSupportDefaultBehavior",
            &RenameClientCapabilities::prepareSupportDefaultBehavior);
    visitor("honorsChangeAnnotations",
            &RenameClientCapabilities::honorsChangeAnnotations);
  }
};

template <>
struct Properties<ClientFoldingRangeKindOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &ClientFoldingRangeKindOptions::valueSet);
  }
};

template <>
struct Properties<ClientFoldingRangeOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("collapsedText", &ClientFoldingRangeOptions::collapsedText);
  }
};

template <>
struct Properties<FoldingRangeClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &FoldingRangeClientCapabilities::dynamicRegistration);
    visitor("rangeLimit", &FoldingRangeClientCapabilities::rangeLimit);
    visitor("lineFoldingOnly",
            &FoldingRangeClientCapabilities::lineFoldingOnly);
    visitor("foldingRangeKind",
            &FoldingRangeClientCapabilities::foldingRangeKind);
    visitor("foldingRange", &FoldingRangeClientCapabilities::foldingRange);
  }
};

template <>
struct Properties<SelectionRangeClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &SelectionRangeClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<ClientDiagnosticsTagOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("valueSet", &ClientDiagnosticsTagOptions::valueSet);
  }
};

template <>
struct Properties<PublishDiagnosticsClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("relatedInformation",
            &PublishDiagnosticsClientCapabilities::relatedInformation);
    visitor("tagSupport", &PublishDiagnosticsClientCapabilities::tagSupport);
    visitor("codeDescriptionSupport",
            &PublishDiagnosticsClientCapabilities::codeDescriptionSupport);
    visitor("dataSupport", &PublishDiagnosticsClientCapabilities::dataSupport);
    visitor("versionSupport",
            &PublishDiagnosticsClientCapabilities::versionSupport);
  }
};

template <>
struct Properties<CallHierarchyClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &CallHierarchyClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<ClientSemanticTokensRequestFullDelta> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("delta", &ClientSemanticTokensRequestFullDelta::delta);
  }
};

template <>
struct Properties<ClientSemanticTokensRequestOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &ClientSemanticTokensRequestOptions::range);
    visitor("full", &ClientSemanticTokensRequestOptions::full);
  }
};

template <>
struct Properties<SemanticTokensClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("requests", &SemanticTokensClientCapabilities::requests);
    visitor("tokenTypes", &SemanticTokensClientCapabilities::tokenTypes);
    visitor("tokenModifiers",
            &SemanticTokensClientCapabilities::tokenModifiers);
    visitor("formats", &SemanticTokensClientCapabilities::formats);
    visitor("dynamicRegistration",
            &SemanticTokensClientCapabilities::dynamicRegistration);
    visitor("overlappingTokenSupport",
            &SemanticTokensClientCapabilities::overlappingTokenSupport);
    visitor("multilineTokenSupport",
            &SemanticTokensClientCapabilities::multilineTokenSupport);
    visitor("serverCancelSupport",
            &SemanticTokensClientCapabilities::serverCancelSupport);
    visitor("augmentsSyntaxTokens",
            &SemanticTokensClientCapabilities::augmentsSyntaxTokens);
  }
};

template <>
struct Properties<LinkedEditingRangeClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &LinkedEditingRangeClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<MonikerClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &MonikerClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<TypeHierarchyClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &TypeHierarchyClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<InlineValueClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &InlineValueClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<ClientInlayHintResolveOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("properties", &ClientInlayHintResolveOptions::properties);
  }
};

template <>
struct Properties<InlayHintClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &InlayHintClientCapabilities::dynamicRegistration);
    visitor("resolveSupport", &InlayHintClientCapabilities::resolveSupport);
  }
};

template <>
struct Properties<DiagnosticClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("relatedInformation",
            &DiagnosticClientCapabilities::relatedInformation);
    visitor("tagSupport", &DiagnosticClientCapabilities::tagSupport);
    visitor("codeDescriptionSupport",
            &DiagnosticClientCapabilities::codeDescriptionSupport);
    visitor("dataSupport", &DiagnosticClientCapabilities::dataSupport);
    visitor("dynamicRegistration",
            &DiagnosticClientCapabilities::dynamicRegistration);
    visitor("relatedDocumentSupport",
            &DiagnosticClientCapabilities::relatedDocumentSupport);
    visitor("markupMessageSupport",
            &DiagnosticClientCapabilities::markupMessageSupport);
  }
};

template <>
struct Properties<InlineCompletionClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &InlineCompletionClientCapabilities::dynamicRegistration);
  }
};

template <>
struct Properties<TextDocumentClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("synchronization",
            &TextDocumentClientCapabilities::synchronization);
    visitor("filters", &TextDocumentClientCapabilities::filters);
    visitor("completion", &TextDocumentClientCapabilities::completion);
    visitor("hover", &TextDocumentClientCapabilities::hover);
    visitor("signatureHelp", &TextDocumentClientCapabilities::signatureHelp);
    visitor("declaration", &TextDocumentClientCapabilities::declaration);
    visitor("definition", &TextDocumentClientCapabilities::definition);
    visitor("typeDefinition", &TextDocumentClientCapabilities::typeDefinition);
    visitor("implementation", &TextDocumentClientCapabilities::implementation);
    visitor("references", &TextDocumentClientCapabilities::references);
    visitor("documentHighlight",
            &TextDocumentClientCapabilities::documentHighlight);
    visitor("documentSymbol", &TextDocumentClientCapabilities::documentSymbol);
    visitor("codeAction", &TextDocumentClientCapabilities::codeAction);
    visitor("codeLens", &TextDocumentClientCapabilities::codeLens);
    visitor("documentLink", &TextDocumentClientCapabilities::documentLink);
    visitor("colorProvider", &TextDocumentClientCapabilities::colorProvider);
    visitor("formatting", &TextDocumentClientCapabilities::formatting);
    visitor("rangeFormatting",
            &TextDocumentClientCapabilities::rangeFormatting);
    visitor("onTypeFormatting",
            &TextDocumentClientCapabilities::onTypeFormatting);
    visitor("rename", &TextDocumentClientCapabilities::rename);
    visitor("foldingRange", &TextDocumentClientCapabilities::foldingRange);
    visitor("selectionRange", &TextDocumentClientCapabilities::selectionRange);
    visitor("publishDiagnostics",
            &TextDocumentClientCapabilities::publishDiagnostics);
    visitor("callHierarchy", &TextDocumentClientCapabilities::callHierarchy);
    visitor("semanticTokens", &TextDocumentClientCapabilities::semanticTokens);
    visitor("linkedEditingRange",
            &TextDocumentClientCapabilities::linkedEditingRange);
    visitor("moniker", &TextDocumentClientCapabilities::moniker);
    visitor("typeHierarchy", &TextDocumentClientCapabilities::typeHierarchy);
    visitor("inlineValue", &TextDocumentClientCapabilities::inlineValue);
    visitor("inlayHint", &TextDocumentClientCapabilities::inlayHint);
    visitor("diagnostic", &TextDocumentClientCapabilities::diagnostic);
    visitor("inlineCompletion",
            &TextDocumentClientCapabilities::inlineCompletion);
  }
};

template <>
struct Properties<NotebookDocumentSyncClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("dynamicRegistration",
            &NotebookDocumentSyncClientCapabilities::dynamicRegistration);
    visitor("executionSummarySupport",
            &NotebookDocumentSyncClientCapabilities::executionSummarySupport);
  }
};

template <>
struct Properties<NotebookDocumentClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("synchronization",
            &NotebookDocumentClientCapabilities::synchronization);
  }
};

template <>
struct Properties<ClientShowMessageActionItemOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("additionalPropertiesSupport",
            &ClientShowMessageActionItemOptions::additionalPropertiesSupport);
  }
};

template <>
struct Properties<ShowMessageRequestClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("messageActionItem",
            &ShowMessageRequestClientCapabilities::messageActionItem);
  }
};

template <>
struct Properties<ShowDocumentClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("support", &ShowDocumentClientCapabilities::support);
  }
};

template <>
struct Properties<WindowClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &WindowClientCapabilities::workDoneProgress);
    visitor("showMessage", &WindowClientCapabilities::showMessage);
    visitor("showDocument", &WindowClientCapabilities::showDocument);
  }
};

template <>
struct Properties<StaleRequestSupportOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("cancel", &StaleRequestSupportOptions::cancel);
    visitor("retryOnContentModified",
            &StaleRequestSupportOptions::retryOnContentModified);
  }
};

template <>
struct Properties<RegularExpressionsClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("engine", &RegularExpressionsClientCapabilities::engine);
    visitor("version", &RegularExpressionsClientCapabilities::version);
  }
};

template <>
struct Properties<MarkdownClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("parser", &MarkdownClientCapabilities::parser);
    visitor("version", &MarkdownClientCapabilities::version);
    visitor("allowedTags", &MarkdownClientCapabilities::allowedTags);
  }
};

template <>
struct Properties<GeneralClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("staleRequestSupport",
            &GeneralClientCapabilities::staleRequestSupport);
    visitor("regularExpressions",
            &GeneralClientCapabilities::regularExpressions);
    visitor("markdown", &GeneralClientCapabilities::markdown);
    visitor("positionEncodings", &GeneralClientCapabilities::positionEncodings);
  }
};

template <>
struct Properties<ClientCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workspace", &ClientCapabilities::workspace);
    visitor("textDocument", &ClientCapabilities::textDocument);
    visitor("notebookDocument", &ClientCapabilities::notebookDocument);
    visitor("window", &ClientCapabilities::window);
    visitor("general", &ClientCapabilities::general);
    visitor("experimental", &ClientCapabilities::experimental);
  }
};

template <>
struct Properties<ClientInfo> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &ClientInfo::name);
    visitor("version", &ClientInfo::version);
  }
};

template <>
struct Properties<InitializeParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("processId", &InitializeParams::processId);
    visitor.nullable("rootUri", &InitializeParams::rootUri);
    visitor("capabilities", &InitializeParams::capabilities);
    visitor("workDoneToken", &InitializeParams::workDoneToken);
    visitor("clientInfo", &InitializeParams::clientInfo);
    visitor("locale", &InitializeParams::locale);
    visitor("rootPath", &InitializeParams::rootPath);
    visitor("initializationOptions", &InitializeParams::initializationOptions);
    visitor("trace", &InitializeParams::trace);
    visitor("workspaceFolders", &InitializeParams::workspaceFolders);
  }
};

template <>
struct Properties<SaveOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("includeText", &SaveOptions::includeText);
  }
};

template <>
struct Properties<TextDocumentSyncOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("openClose", &TextDocumentSyncOptions::openClose);
    visitor("change", &TextDocumentSyncOptions::change);
    visitor("willSave", &TextDocumentSyncOptions::willSave);
    visitor("willSaveWaitUntil", &TextDocumentSyncOptions::willSaveWaitUntil);
    visitor("save", &TextDocumentSyncOptions::save);
  }
};

template <>
struct Properties<NotebookDocumentSyncOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("notebookSelector", &NotebookDocumentSyncOptions::notebookSelector);
    visitor("save", &NotebookDocumentSyncOptions::save);
  }
};

template <>
struct Properties<ServerCompletionItemOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("labelDetailsSupport",
            &ServerCompletionItemOptions::labelDetailsSupport);
  }
};

template <>
struct Properties<CompletionOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &CompletionOptions::workDoneProgress);
    visitor("triggerCharacters", &CompletionOptions::triggerCharacters);
    visitor("allCommitCharacters", &CompletionOptions::allCommitCharacters);
    visitor("resolveProvider", &CompletionOptions::resolveProvider);
    visitor("completionItem", &CompletionOptions::completionItem);
  }
};

template <>
struct Properties<HoverOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &HoverOptions::workDoneProgress);
  }
};

template <>
struct Properties<SignatureHelpOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &SignatureHelpOptions::workDoneProgress);
    visitor("triggerCharacters", &SignatureHelpOptions::triggerCharacters);
    visitor("retriggerCharacters", &SignatureHelpOptions::retriggerCharacters);
  }
};

template <>
struct Properties<DeclarationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &DeclarationOptions::workDoneProgress);
  }
};

template <>
struct Properties<DefinitionOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &DefinitionOptions::workDoneProgress);
  }
};

template <>
struct Properties<TypeDefinitionOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &TypeDefinitionOptions::workDoneProgress);
  }
};

template <>
struct Properties<ImplementationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &ImplementationOptions::workDoneProgress);
  }
};

template <>
struct Properties<ReferenceOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &ReferenceOptions::workDoneProgress);
  }
};

template <>
struct Properties<DocumentHighlightOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &DocumentHighlightOptions::workDoneProgress);
  }
};

template <>
struct Properties<DocumentSymbolOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &DocumentSymbolOptions::workDoneProgress);
    visitor("label", &DocumentSymbolOptions::label);
  }
};

template <>
struct Properties<CodeActionKindDocumentation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("kind", &CodeActionKindDocumentation::kind);
    visitor("command", &CodeActionKindDocumentation::command);
  }
};

template <>
struct Properties<CodeActionOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &CodeActionOptions::workDoneProgress);
    visitor("codeActionKinds", &CodeActionOptions::codeActionKinds);
    visitor("documentation", &CodeActionOptions::documentation);
    visitor("resolveProvider", &CodeActionOptions::resolveProvider);
  }
};

template <>
struct Properties<CodeLensOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &CodeLensOptions::workDoneProgress);
    visitor("resolveProvider", &CodeLensOptions::resolveProvider);
  }
};

template <>
struct Properties<DocumentLinkOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &DocumentLinkOptions::workDoneProgress);
    visitor("resolveProvider", &DocumentLinkOptions::resolveProvider);
  }
};

template <>
struct Properties<DocumentColorOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &DocumentColorOptions::workDoneProgress);
  }
};

template <>
struct Properties<WorkspaceSymbolOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &WorkspaceSymbolOptions::workDoneProgress);
    visitor("resolveProvider", &WorkspaceSymbolOptions::resolveProvider);
  }
};

template <>
struct Properties<DocumentFormattingOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &DocumentFormattingOptions::workDoneProgress);
  }
};

template <>
struct Properties<DocumentRangeFormattingOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress",
            &DocumentRangeFormattingOptions::workDoneProgress);
    visitor("rangesSupport", &DocumentRangeFormattingOptions::rangesSupport);
  }
};

template <>
struct Properties<DocumentOnTypeFormattingOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("firstTriggerCharacter",
            &DocumentOnTypeFormattingOptions::firstTriggerCharacter);
    visitor("moreTriggerCharacter",
            &DocumentOnTypeFormattingOptions::moreTriggerCharacter);
  }
};

template <>
struct Properties<RenameOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &RenameOptions::workDoneProgress);
    visitor("prepareProvider", &RenameOptions::prepareProvider);
  }
};

template <>
struct Properties<FoldingRangeOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &FoldingRangeOptions::workDoneProgress);
  }
};

template <>
struct Properties<SelectionRangeOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &SelectionRangeOptions::workDoneProgress);
  }
};

template <>
struct Properties<ExecuteCommandOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("commands", &ExecuteCommandOptions::commands);
    visitor("workDoneProgress", &ExecuteCommandOptions::workDoneProgress);
  }
};

template <>
struct Properties<CallHierarchyOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &CallHierarchyOptions::workDoneProgress);
  }
};

template <>
struct Properties<LinkedEditingRangeOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &LinkedEditingRangeOptions::workDoneProgress);
  }
};

template <>
struct Properties<SemanticTokensOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("legend", &SemanticTokensOptions::legend);
    visitor("workDoneProgress", &SemanticTokensOptions::workDoneProgress);
    visitor("range", &SemanticTokensOptions::range);
    visitor("full", &SemanticTokensOptions::full);
  }
};

template <>
struct Properties<MonikerOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &MonikerOptions::workDoneProgress);
  }
};

template <>
struct Properties<TypeHierarchyOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &TypeHierarchyOptions::workDoneProgress);
  }
};

template <>
struct Properties<InlineValueOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &InlineValueOptions::workDoneProgress);
  }
};

template <>
struct Properties<InlayHintOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &InlayHintOptions::workDoneProgress);
    visitor("resolveProvider", &InlayHintOptions::resolveProvider);
  }
};

template <>
struct Properties<DiagnosticOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("interFileDependencies", &DiagnosticOptions::interFileDependencies);
    visitor("workspaceDiagnostics", &DiagnosticOptions::workspaceDiagnostics);
    visitor("workDoneProgress", &DiagnosticOptions::workDoneProgress);
    visitor("identifier", &DiagnosticOptions::identifier);
  }
};

template <>
struct Properties<InlineCompletionOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &InlineCompletionOptions::workDoneProgress);
  }
};

template <>
struct Properties<WorkspaceFoldersServerCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("supported", &WorkspaceFoldersServerCapabilities::supported);
    visitor("changeNotifications",
            &WorkspaceFoldersServerCapabilities::changeNotifications);
  }
};

template <>
struct Properties<FileOperationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("didCreate", &FileOperationOptions::didCreate);
    visitor("willCreate", &FileOperationOptions::willCreate);
    visitor("didRename", &FileOperationOptions::didRename);
    visitor("willRename", &FileOperationOptions::willRename);
    visitor("didDelete", &FileOperationOptions::didDelete);
    visitor("willDelete", &FileOperationOptions::willDelete);
  }
};

template <>
struct Properties<TextDocumentContentOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("schemes", &TextDocumentContentOptions::schemes);
  }
};

template <>
struct Properties<WorkspaceOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workspaceFolders", &WorkspaceOptions::workspaceFolders);
    visitor("fileOperations", &WorkspaceOptions::fileOperations);
    visitor("textDocumentContent", &WorkspaceOptions::textDocumentContent);
  }
};

template <>
struct Properties<ServerCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("positionEncoding", &ServerCapabilities::positionEncoding);
    visitor("textDocumentSync", &ServerCapabilities::textDocumentSync);
    visitor("notebookDocumentSync", &ServerCapabilities::notebookDocumentSync);
    visitor("completionProvider", &ServerCapabilities::completionProvider);
    visitor("hoverProvider", &ServerCapabilities::hoverProvider);
    visitor("signatureHelpProvider",
            &ServerCapabilities::signatureHelpProvider);
    visitor("declarationProvider", &ServerCapabilities::declarationProvider);
    visitor("definitionProvider", &ServerCapabilities::definitionProvider);
    visitor("typeDefinitionProvider",
            &ServerCapabilities::typeDefinitionProvider);
    visitor("implementationProvider",
            &ServerCapabilities::implementationProvider);
    visitor("referencesProvider", &ServerCapabilities::referencesProvider);
    visitor("documentHighlightProvider",
            &ServerCapabilities::documentHighlightProvider);
    visitor("documentSymbolProvider",
            &ServerCapabilities::documentSymbolProvider);
    visitor("codeActionProvider", &ServerCapabilities::codeActionProvider);
    visitor("codeLensProvider", &ServerCapabilities::codeLensProvider);
    visitor("documentLinkProvider", &ServerCapabilities::documentLinkProvider);
    visitor("colorProvider", &ServerCapabilities::colorProvider);
    visitor("workspaceSymbolProvider",
            &ServerCapabilities::workspaceSymbolProvider);
    visitor("documentFormattingProvider",
            &ServerCapabilities::documentFormattingProvider);
    visitor("documentRangeFormattingProvider",
            &ServerCapabilities::documentRangeFormattingProvider);
    visitor("documentOnTypeFormattingProvider",
            &ServerCapabilities::documentOnTypeFormattingProvider);
    visitor("renameProvider", &ServerCapabilities::renameProvider);
    visitor("foldingRangeProvider", &ServerCapabilities::foldingRangeProvider);
    visitor("selectionRangeProvider",
            &ServerCapabilities::selectionRangeProvider);
    visitor("executeCommandProvider",
            &ServerCapabilities::executeCommandProvider);
    visitor("callHierarchyProvider",
            &ServerCapabilities::callHierarchyProvider);
    visitor("linkedEditingRangeProvider",
            &ServerCapabilities::linkedEditingRangeProvider);
    visitor("semanticTokensProvider",
            &ServerCapabilities::semanticTokensProvider);
    visitor("monikerProvider", &ServerCapabilities::monikerProvider);
    visitor("typeHierarchyProvider",
            &ServerCapabilities::typeHierarchyProvider);
    visitor("inlineValueProvider", &ServerCapabilities::inlineValueProvider);
    visitor("inlayHintProvider", &ServerCapabilities::inlayHintProvider);
    visitor("diagnosticProvider", &ServerCapabilities::diagnosticProvider);
    visitor("inlineCompletionProvider",
            &ServerCapabilities::inlineCompletionProvider);
    visitor("workspace", &ServerCapabilities::workspace);
    visitor("experimental", &ServerCapabilities::experimental);
  }
};

template <>
struct Properties<ServerInfo> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &ServerInfo::name);
    visitor("version", &ServerInfo::version);
  }
};

template <>
struct Properties<InitializeResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("capabilities", &InitializeResult::capabilities);
    visitor("serverInfo", &InitializeResult::serverInfo);
  }
};

template <>
struct Properties<InitializeError> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("retry", &InitializeError::retry);
  }
};

template <>
struct Properties<InitializedParams> {
  static void visit([[maybe_unused]] auto& visitor) {}
};

template <>
struct Properties<DidChangeConfigurationParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("settings", &DidChangeConfigurationParams::settings);
  }
};

template <>
struct Properties<DidChangeConfigurationRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("section", &DidChangeConfigurationRegistrationOptions::section);
  }
};

template <>
struct Properties<ShowMessageParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("type", &ShowMessageParams::type);
    visitor("message", &ShowMessageParams::message);
  }
};

template <>
struct Properties<MessageActionItem> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("title", &MessageActionItem::title);
  }
};

template <>
struct Properties<ShowMessageRequestParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("type", &ShowMessageRequestParams::type);
    visitor("message", &ShowMessageRequestParams::message);
    visitor("actions", &ShowMessageRequestParams::actions);
  }
};

template <>
struct Properties<LogMessageParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("type", &LogMessageParams::type);
    visitor("message", &LogMessageParams::message);
  }
};

template <>
struct Properties<DidOpenTextDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DidOpenTextDocumentParams::textDocument);
  }
};

template <>
struct Properties<TextDocumentRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &TextDocumentRegistrationOptions::documentSelector);
  }
};

template <>
struct Properties<DidChangeTextDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DidChangeTextDocumentParams::textDocument);
    visitor("contentChanges", &DidChangeTextDocumentParams::contentChanges);
  }
};

template <>
struct Properties<TextDocumentChangeRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &TextDocumentChangeRegistrationOptions::documentSelector);
    visitor("syncKind", &TextDocumentChangeRegistrationOptions::syncKind);
  }
};

template <>
struct Properties<DidCloseTextDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DidCloseTextDocumentParams::textDocument);
  }
};

template <>
struct Properties<DidSaveTextDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DidSaveTextDocumentParams::textDocument);
    visitor("text", &DidSaveTextDocumentParams::text);
  }
};

template <>
struct Properties<TextDocumentSaveRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &TextDocumentSaveRegistrationOptions::documentSelector);
    visitor("includeText", &TextDocumentSaveRegistrationOptions::includeText);
  }
};

template <>
struct Properties<WillSaveTextDocumentParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &WillSaveTextDocumentParams::textDocument);
    visitor("reason", &WillSaveTextDocumentParams::reason);
  }
};

template <>
struct Properties<FileEvent> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &FileEvent::uri);
    visitor("type", &FileEvent::type);
  }
};

template <>
struct Properties<DidChangeWatchedFilesParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("changes", &DidChangeWatchedFilesParams::changes);
  }
};

template <>
struct Properties<FileSystemWatcher> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("globPattern", &FileSystemWatcher::globPattern);
    visitor("kind", &FileSystemWatcher::kind);
  }
};

template <>
struct Properties<DidChangeWatchedFilesRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("watchers", &DidChangeWatchedFilesRegistrationOptions::watchers);
  }
};

template <>
struct Properties<PublishDiagnosticsParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &PublishDiagnosticsParams::uri);
    visitor("diagnostics", &PublishDiagnosticsParams::diagnostics);
    visitor("version", &PublishDiagnosticsParams::version);
  }
};

template <>
struct Properties<CompletionContext> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("triggerKind", &CompletionContext::triggerKind);
    visitor("triggerCharacter", &CompletionContext::triggerCharacter);
  }
};

template <>
struct Properties<CompletionParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &CompletionParams::textDocument);
    visitor("position", &CompletionParams::position);
    visitor("workDoneToken", &CompletionParams::workDoneToken);
    visitor("partialResultToken", &CompletionParams::partialResultToken);
    visitor("context", &CompletionParams::context);
  }
};

template <>
struct Properties<CompletionItemLabelDetails> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("detail", &CompletionItemLabelDetails::detail);
    visitor("description", &CompletionItemLabelDetails::description);
  }
};

template <>
struct Properties<InsertReplaceEdit> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("newText", &InsertReplaceEdit::newText);
    visitor("insert", &InsertReplaceEdit::insert);
    visitor("replace", &InsertReplaceEdit::replace);
  }
};

template <>
struct Properties<CompletionItem> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("label", &CompletionItem::label);
    visitor("labelDetails", &CompletionItem::labelDetails);
    visitor("kind", &CompletionItem::kind);
    visitor("tags", &CompletionItem::tags);
    visitor("detail", &CompletionItem::detail);
    visitor("documentation", &CompletionItem::documentation);
    visitor("deprecated", &CompletionItem::deprecated);
    visitor("preselect", &CompletionItem::preselect);
    visitor("sortText", &CompletionItem::sortText);
    visitor("filterText", &CompletionItem::filterText);
    visitor("insertText", &CompletionItem::insertText);
    visitor("insertTextFormat", &CompletionItem::insertTextFormat);
    visitor("insertTextMode", &CompletionItem::insertTextMode);
    visitor("textEdit", &CompletionItem::textEdit);
    visitor("textEditText", &CompletionItem::textEditText);
    visitor("additionalTextEdits", &CompletionItem::additionalTextEdits);
    visitor("commitCharacters", &CompletionItem::commitCharacters);
    visitor("command", &CompletionItem::command);
    visitor("data", &CompletionItem::data);
  }
};

template <>
struct Properties<EditRangeWithInsertReplace> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("insert", &EditRangeWithInsertReplace::insert);
    visitor("replace", &EditRangeWithInsertReplace::replace);
  }
};

template <>
struct Properties<CompletionItemDefaults> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("commitCharacters", &CompletionItemDefaults::commitCharacters);
    visitor("editRange", &CompletionItemDefaults::editRange);
    visitor("insertTextFormat", &CompletionItemDefaults::insertTextFormat);
    visitor("insertTextMode", &CompletionItemDefaults::insertTextMode);
    visitor("data", &CompletionItemDefaults::data);
  }
};

template <>
struct Properties<CompletionItemApplyKinds> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("commitCharacters", &CompletionItemApplyKinds::commitCharacters);
    visitor("data", &CompletionItemApplyKinds::data);
  }
};

template <>
struct Properties<CompletionList> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("isIncomplete", &CompletionList::isIncomplete);
    visitor("items", &CompletionList::items);
    visitor("itemDefaults", &CompletionList::itemDefaults);
    visitor("applyKind", &CompletionList::applyKind);
  }
};

template <>
struct Properties<CompletionRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &CompletionRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &CompletionRegistrationOptions::workDoneProgress);
    visitor("triggerCharacters",
            &CompletionRegistrationOptions::triggerCharacters);
    visitor("allCommitCharacters",
            &CompletionRegistrationOptions::allCommitCharacters);
    visitor("resolveProvider", &CompletionRegistrationOptions::resolveProvider);
    visitor("completionItem", &CompletionRegistrationOptions::completionItem);
  }
};

template <>
struct Properties<HoverParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &HoverParams::textDocument);
    visitor("position", &HoverParams::position);
    visitor("workDoneToken", &HoverParams::workDoneToken);
  }
};

template <>
struct Properties<MarkedStringWithLanguage> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("language", &MarkedStringWithLanguage::language);
    visitor("value", &MarkedStringWithLanguage::value);
  }
};

template <>
struct Properties<Hover> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("contents", &Hover::contents);
    visitor("range", &Hover::range);
  }
};

template <>
struct Properties<HoverRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &HoverRegistrationOptions::documentSelector);
    visitor("workDoneProgress", &HoverRegistrationOptions::workDoneProgress);
  }
};

template <>
struct Properties<ParameterInformation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("label", &ParameterInformation::label);
    visitor("documentation", &ParameterInformation::documentation);
  }
};

template <>
struct Properties<SignatureInformation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("label", &SignatureInformation::label);
    visitor("documentation", &SignatureInformation::documentation);
    visitor("parameters", &SignatureInformation::parameters);
    visitor("activeParameter", &SignatureInformation::activeParameter);
  }
};

template <>
struct Properties<SignatureHelp> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("signatures", &SignatureHelp::signatures);
    visitor("activeSignature", &SignatureHelp::activeSignature);
    visitor("activeParameter", &SignatureHelp::activeParameter);
  }
};

template <>
struct Properties<SignatureHelpContext> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("triggerKind", &SignatureHelpContext::triggerKind);
    visitor("isRetrigger", &SignatureHelpContext::isRetrigger);
    visitor("triggerCharacter", &SignatureHelpContext::triggerCharacter);
    visitor("activeSignatureHelp", &SignatureHelpContext::activeSignatureHelp);
  }
};

template <>
struct Properties<SignatureHelpParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &SignatureHelpParams::textDocument);
    visitor("position", &SignatureHelpParams::position);
    visitor("workDoneToken", &SignatureHelpParams::workDoneToken);
    visitor("context", &SignatureHelpParams::context);
  }
};

template <>
struct Properties<SignatureHelpRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &SignatureHelpRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &SignatureHelpRegistrationOptions::workDoneProgress);
    visitor("triggerCharacters",
            &SignatureHelpRegistrationOptions::triggerCharacters);
    visitor("retriggerCharacters",
            &SignatureHelpRegistrationOptions::retriggerCharacters);
  }
};

template <>
struct Properties<DefinitionParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DefinitionParams::textDocument);
    visitor("position", &DefinitionParams::position);
    visitor("workDoneToken", &DefinitionParams::workDoneToken);
    visitor("partialResultToken", &DefinitionParams::partialResultToken);
  }
};

template <>
struct Properties<DefinitionRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DefinitionRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DefinitionRegistrationOptions::workDoneProgress);
  }
};

template <>
struct Properties<ReferenceContext> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("includeDeclaration", &ReferenceContext::includeDeclaration);
  }
};

template <>
struct Properties<ReferenceParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &ReferenceParams::textDocument);
    visitor("position", &ReferenceParams::position);
    visitor("context", &ReferenceParams::context);
    visitor("workDoneToken", &ReferenceParams::workDoneToken);
    visitor("partialResultToken", &ReferenceParams::partialResultToken);
  }
};

template <>
struct Properties<ReferenceRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &ReferenceRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &ReferenceRegistrationOptions::workDoneProgress);
  }
};

template <>
struct Properties<DocumentHighlightParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentHighlightParams::textDocument);
    visitor("position", &DocumentHighlightParams::position);
    visitor("workDoneToken", &DocumentHighlightParams::workDoneToken);
    visitor("partialResultToken", &DocumentHighlightParams::partialResultToken);
  }
};

template <>
struct Properties<DocumentHighlight> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &DocumentHighlight::range);
    visitor("kind", &DocumentHighlight::kind);
  }
};

template <>
struct Properties<DocumentHighlightRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DocumentHighlightRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DocumentHighlightRegistrationOptions::workDoneProgress);
  }
};

template <>
struct Properties<DocumentSymbolParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentSymbolParams::textDocument);
    visitor("workDoneToken", &DocumentSymbolParams::workDoneToken);
    visitor("partialResultToken", &DocumentSymbolParams::partialResultToken);
  }
};

template <>
struct Properties<SymbolInformation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &SymbolInformation::name);
    visitor("kind", &SymbolInformation::kind);
    visitor("location", &SymbolInformation::location);
    visitor("tags", &SymbolInformation::tags);
    visitor("containerName", &SymbolInformation::containerName);
    visitor("deprecated", &SymbolInformation::deprecated);
  }
};

template <>
struct Properties<DocumentSymbol> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &DocumentSymbol::name);
    visitor("kind", &DocumentSymbol::kind);
    visitor("range", &DocumentSymbol::range);
    visitor("selectionRange", &DocumentSymbol::selectionRange);
    visitor("detail", &DocumentSymbol::detail);
    visitor("tags", &DocumentSymbol::tags);
    visitor("deprecated", &DocumentSymbol::deprecated);
    visitor("children", &DocumentSymbol::children);
  }
};

template <>
struct Properties<DocumentSymbolRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DocumentSymbolRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DocumentSymbolRegistrationOptions::workDoneProgress);
    visitor("label", &DocumentSymbolRegistrationOptions::label);
  }
};

template <>
struct Properties<CodeActionContext> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("diagnostics", &CodeActionContext::diagnostics);
    visitor("only", &CodeActionContext::only);
    visitor("triggerKind", &CodeActionContext::triggerKind);
  }
};

template <>
struct Properties<CodeActionParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &CodeActionParams::textDocument);
    visitor("range", &CodeActionParams::range);
    visitor("context", &CodeActionParams::context);
    visitor("workDoneToken", &CodeActionParams::workDoneToken);
    visitor("partialResultToken", &CodeActionParams::partialResultToken);
  }
};

template <>
struct Properties<CodeActionDisabled> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("reason", &CodeActionDisabled::reason);
  }
};

template <>
struct Properties<CodeAction> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("title", &CodeAction::title);
    visitor("kind", &CodeAction::kind);
    visitor("diagnostics", &CodeAction::diagnostics);
    visitor("isPreferred", &CodeAction::isPreferred);
    visitor("disabled", &CodeAction::disabled);
    visitor("edit", &CodeAction::edit);
    visitor("command", &CodeAction::command);
    visitor("data", &CodeAction::data);
    visitor("tags", &CodeAction::tags);
  }
};

template <>
struct Properties<CodeActionRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &CodeActionRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &CodeActionRegistrationOptions::workDoneProgress);
    visitor("codeActionKinds", &CodeActionRegistrationOptions::codeActionKinds);
    visitor("documentation", &CodeActionRegistrationOptions::documentation);
    visitor("resolveProvider", &CodeActionRegistrationOptions::resolveProvider);
  }
};

template <>
struct Properties<WorkspaceSymbolParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("query", &WorkspaceSymbolParams::query);
    visitor("workDoneToken", &WorkspaceSymbolParams::workDoneToken);
    visitor("partialResultToken", &WorkspaceSymbolParams::partialResultToken);
  }
};

template <>
struct Properties<LocationUriOnly> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("uri", &LocationUriOnly::uri);
  }
};

template <>
struct Properties<WorkspaceSymbol> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &WorkspaceSymbol::name);
    visitor("kind", &WorkspaceSymbol::kind);
    visitor("location", &WorkspaceSymbol::location);
    visitor("tags", &WorkspaceSymbol::tags);
    visitor("containerName", &WorkspaceSymbol::containerName);
    visitor("data", &WorkspaceSymbol::data);
  }
};

template <>
struct Properties<WorkspaceSymbolRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress",
            &WorkspaceSymbolRegistrationOptions::workDoneProgress);
    visitor("resolveProvider",
            &WorkspaceSymbolRegistrationOptions::resolveProvider);
  }
};

template <>
struct Properties<CodeLensParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &CodeLensParams::textDocument);
    visitor("workDoneToken", &CodeLensParams::workDoneToken);
    visitor("partialResultToken", &CodeLensParams::partialResultToken);
  }
};

template <>
struct Properties<CodeLens> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &CodeLens::range);
    visitor("command", &CodeLens::command);
    visitor("data", &CodeLens::data);
  }
};

template <>
struct Properties<CodeLensRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &CodeLensRegistrationOptions::documentSelector);
    visitor("workDoneProgress", &CodeLensRegistrationOptions::workDoneProgress);
    visitor("resolveProvider", &CodeLensRegistrationOptions::resolveProvider);
  }
};

template <>
struct Properties<DocumentLinkParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentLinkParams::textDocument);
    visitor("workDoneToken", &DocumentLinkParams::workDoneToken);
    visitor("partialResultToken", &DocumentLinkParams::partialResultToken);
  }
};

template <>
struct Properties<DocumentLink> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &DocumentLink::range);
    visitor("target", &DocumentLink::target);
    visitor("tooltip", &DocumentLink::tooltip);
    visitor("data", &DocumentLink::data);
  }
};

template <>
struct Properties<DocumentLinkRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DocumentLinkRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DocumentLinkRegistrationOptions::workDoneProgress);
    visitor("resolveProvider",
            &DocumentLinkRegistrationOptions::resolveProvider);
  }
};

template <>
struct Properties<FormattingOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("tabSize", &FormattingOptions::tabSize);
    visitor("insertSpaces", &FormattingOptions::insertSpaces);
    visitor("trimTrailingWhitespace",
            &FormattingOptions::trimTrailingWhitespace);
    visitor("insertFinalNewline", &FormattingOptions::insertFinalNewline);
    visitor("trimFinalNewlines", &FormattingOptions::trimFinalNewlines);
  }
};

template <>
struct Properties<DocumentFormattingParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentFormattingParams::textDocument);
    visitor("options", &DocumentFormattingParams::options);
    visitor("workDoneToken", &DocumentFormattingParams::workDoneToken);
  }
};

template <>
struct Properties<DocumentFormattingRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &DocumentFormattingRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DocumentFormattingRegistrationOptions::workDoneProgress);
  }
};

template <>
struct Properties<DocumentRangeFormattingParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentRangeFormattingParams::textDocument);
    visitor("range", &DocumentRangeFormattingParams::range);
    visitor("options", &DocumentRangeFormattingParams::options);
    visitor("workDoneToken", &DocumentRangeFormattingParams::workDoneToken);
  }
};

template <>
struct Properties<DocumentRangeFormattingRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable(
        "documentSelector",
        &DocumentRangeFormattingRegistrationOptions::documentSelector);
    visitor("workDoneProgress",
            &DocumentRangeFormattingRegistrationOptions::workDoneProgress);
    visitor("rangesSupport",
            &DocumentRangeFormattingRegistrationOptions::rangesSupport);
  }
};

template <>
struct Properties<DocumentRangesFormattingParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentRangesFormattingParams::textDocument);
    visitor("ranges", &DocumentRangesFormattingParams::ranges);
    visitor("options", &DocumentRangesFormattingParams::options);
    visitor("workDoneToken", &DocumentRangesFormattingParams::workDoneToken);
  }
};

template <>
struct Properties<DocumentOnTypeFormattingParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &DocumentOnTypeFormattingParams::textDocument);
    visitor("position", &DocumentOnTypeFormattingParams::position);
    visitor("ch", &DocumentOnTypeFormattingParams::ch);
    visitor("options", &DocumentOnTypeFormattingParams::options);
  }
};

template <>
struct Properties<DocumentOnTypeFormattingRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable(
        "documentSelector",
        &DocumentOnTypeFormattingRegistrationOptions::documentSelector);
    visitor(
        "firstTriggerCharacter",
        &DocumentOnTypeFormattingRegistrationOptions::firstTriggerCharacter);
    visitor("moreTriggerCharacter",
            &DocumentOnTypeFormattingRegistrationOptions::moreTriggerCharacter);
  }
};

template <>
struct Properties<RenameParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &RenameParams::textDocument);
    visitor("position", &RenameParams::position);
    visitor("newName", &RenameParams::newName);
    visitor("workDoneToken", &RenameParams::workDoneToken);
  }
};

template <>
struct Properties<RenameRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.nullable("documentSelector",
                     &RenameRegistrationOptions::documentSelector);
    visitor("workDoneProgress", &RenameRegistrationOptions::workDoneProgress);
    visitor("prepareProvider", &RenameRegistrationOptions::prepareProvider);
  }
};

template <>
struct Properties<PrepareRenameParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &PrepareRenameParams::textDocument);
    visitor("position", &PrepareRenameParams::position);
    visitor("workDoneToken", &PrepareRenameParams::workDoneToken);
  }
};

template <>
struct Properties<ExecuteCommandParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("command", &ExecuteCommandParams::command);
    visitor("workDoneToken", &ExecuteCommandParams::workDoneToken);
    visitor("arguments", &ExecuteCommandParams::arguments);
  }
};

template <>
struct Properties<ExecuteCommandRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("commands", &ExecuteCommandRegistrationOptions::commands);
    visitor("workDoneProgress",
            &ExecuteCommandRegistrationOptions::workDoneProgress);
  }
};

template <>
struct Properties<WorkspaceEditMetadata> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("isRefactoring", &WorkspaceEditMetadata::isRefactoring);
  }
};

template <>
struct Properties<ApplyWorkspaceEditParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("edit", &ApplyWorkspaceEditParams::edit);
    visitor("label", &ApplyWorkspaceEditParams::label);
    visitor("metadata", &ApplyWorkspaceEditParams::metadata);
  }
};

template <>
struct Properties<ApplyWorkspaceEditResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("applied", &ApplyWorkspaceEditResult::applied);
    visitor("failureReason", &ApplyWorkspaceEditResult::failureReason);
    visitor("failedChange", &ApplyWorkspaceEditResult::failedChange);
  }
};

template <>
struct Properties<WorkDoneProgressBegin> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", WorkDoneProgressBegin::kind);
    visitor("title", &WorkDoneProgressBegin::title);
    visitor("cancellable", &WorkDoneProgressBegin::cancellable);
    visitor("message", &WorkDoneProgressBegin::message);
    visitor("percentage", &WorkDoneProgressBegin::percentage);
  }
};

template <>
struct Properties<WorkDoneProgressReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", WorkDoneProgressReport::kind);
    visitor("cancellable", &WorkDoneProgressReport::cancellable);
    visitor("message", &WorkDoneProgressReport::message);
    visitor("percentage", &WorkDoneProgressReport::percentage);
  }
};

template <>
struct Properties<WorkDoneProgressEnd> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", WorkDoneProgressEnd::kind);
    visitor("message", &WorkDoneProgressEnd::message);
  }
};

template <>
struct Properties<SetTraceParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("value", &SetTraceParams::value);
  }
};

template <>
struct Properties<LogTraceParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("message", &LogTraceParams::message);
    visitor("verbose", &LogTraceParams::verbose);
  }
};

template <>
struct Properties<CancelParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("id", &CancelParams::id);
  }
};

template <>
struct Properties<ProgressParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("token", &ProgressParams::token);
    visitor("value", &ProgressParams::value);
  }
};

template <>
struct Properties<TextDocumentPositionParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("textDocument", &TextDocumentPositionParams::textDocument);
    visitor("position", &TextDocumentPositionParams::position);
  }
};

template <>
struct Properties<WorkDoneProgressParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneToken", &WorkDoneProgressParams::workDoneToken);
  }
};

template <>
struct Properties<PartialResultParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("partialResultToken", &PartialResultParams::partialResultToken);
  }
};

template <>
struct Properties<LocationLink> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("targetUri", &LocationLink::targetUri);
    visitor("targetRange", &LocationLink::targetRange);
    visitor("targetSelectionRange", &LocationLink::targetSelectionRange);
    visitor("originSelectionRange", &LocationLink::originSelectionRange);
  }
};

template <>
struct Properties<StaticRegistrationOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("id", &StaticRegistrationOptions::id);
  }
};

template <>
struct Properties<InlineValueText> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &InlineValueText::range);
    visitor("text", &InlineValueText::text);
  }
};

template <>
struct Properties<InlineValueVariableLookup> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &InlineValueVariableLookup::range);
    visitor("caseSensitiveLookup",
            &InlineValueVariableLookup::caseSensitiveLookup);
    visitor("variableName", &InlineValueVariableLookup::variableName);
  }
};

template <>
struct Properties<InlineValueEvaluatableExpression> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &InlineValueEvaluatableExpression::range);
    visitor("expression", &InlineValueEvaluatableExpression::expression);
  }
};

template <>
struct Properties<FullDocumentDiagnosticReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", FullDocumentDiagnosticReport::kind);
    visitor("items", &FullDocumentDiagnosticReport::items);
    visitor("resultId", &FullDocumentDiagnosticReport::resultId);
  }
};

template <>
struct Properties<UnchangedDocumentDiagnosticReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", UnchangedDocumentDiagnosticReport::kind);
    visitor("resultId", &UnchangedDocumentDiagnosticReport::resultId);
  }
};

template <>
struct Properties<RelatedFullDocumentDiagnosticReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", RelatedFullDocumentDiagnosticReport::kind);
    visitor("items", &RelatedFullDocumentDiagnosticReport::items);
    visitor("resultId", &RelatedFullDocumentDiagnosticReport::resultId);
    visitor("relatedDocuments",
            &RelatedFullDocumentDiagnosticReport::relatedDocuments);
  }
};

template <>
struct Properties<RelatedUnchangedDocumentDiagnosticReport> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor.literal("kind", RelatedUnchangedDocumentDiagnosticReport::kind);
    visitor("resultId", &RelatedUnchangedDocumentDiagnosticReport::resultId);
    visitor("relatedDocuments",
            &RelatedUnchangedDocumentDiagnosticReport::relatedDocuments);
  }
};

template <>
struct Properties<DocumentDiagnosticReportPartialResult> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("relatedDocuments",
            &DocumentDiagnosticReportPartialResult::relatedDocuments);
  }
};

template <>
struct Properties<WorkspaceFoldersInitializeParams> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workspaceFolders",
            &WorkspaceFoldersInitializeParams::workspaceFolders);
  }
};

template <>
struct Properties<BaseSymbolInformation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("name", &BaseSymbolInformation::name);
    visitor("kind", &BaseSymbolInformation::kind);
    visitor("tags", &BaseSymbolInformation::tags);
    visitor("containerName", &BaseSymbolInformation::containerName);
  }
};

template <>
struct Properties<PrepareRenamePlaceholder> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("range", &PrepareRenamePlaceholder::range);
    visitor("placeholder", &PrepareRenamePlaceholder::placeholder);
  }
};

template <>
struct Properties<PrepareRenameDefaultBehavior> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("defaultBehavior", &PrepareRenameDefaultBehavior::defaultBehavior);
  }
};

template <>
struct Properties<WorkDoneProgressOptions> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("workDoneProgress", &WorkDoneProgressOptions::workDoneProgress);
  }
};

template <>
struct Properties<ResourceOperation> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("kind", &ResourceOperation::kind);
    visitor("annotationId", &ResourceOperation::annotationId);
  }
};

template <>
struct Properties<DiagnosticsCapabilities> {
  static void visit([[maybe_unused]] auto& visitor) {
    visitor("relatedInformation", &DiagnosticsCapabilities::relatedInformation);
    visitor("tagSupport", &DiagnosticsCapabilities::tagSupport);
    visitor("codeDescriptionSupport",
            &DiagnosticsCapabilities::codeDescriptionSupport);
    visitor("dataSupport", &DiagnosticsCapabilities::dataSupport);
  }
};

}  // namespace cursiv::lsp
