# Services

A service implements one part of a language, such as parsing, validation or
an editor feature. A new language works with the default services; replace one
when your language needs something else. The CLI, the language server and tests
use the same services.

## Containers

Services live in four containers:

| | Core | LSP |
|---|---|---|
| **Shared**: one per workspace | `SharedCoreServices` | `SharedLspServices` |
| **Language**: one per language | `CoreServices` | `LspServices` |

- **Shared services** serve the whole workspace and every language in it:
  documents, index, document builder.
- **Language services** provide one language's parser, scoping, validation and
  editor features. Access the workspace through `services.shared` in scaffolded
  containers or `services.shared()` on a `CoreServices&`. An LSP container also
  has `services.lspShared`, which gives the shared LSP services.
- **Core services** are what the CLI, tests and programs need. **LSP
  services** add the editor features. An LSP container extends the core one,
  so a language server has both.

The MyLang scaffold declares its core containers in
`src/core/mylang/CoreServices.hpp` and its editor containers in
`src/lsp/mylang/LspServices.hpp`.

## Replace a service

The framework installs the default services, then calls your module
functions. Assign a member there to replace its default.

The member `hoverProvider` has the class `cursiv::HoverProvider` and the default
`cursiv::DefaultHoverProvider`, each in a header of the same name, here
`cursiv/hover/DefaultHoverProvider.hpp`. Most services follow this pattern:
derive from the default to change one part.

Replace language services in `install_core_module`:

```cpp title="src/core/mylang/CoreModule.cpp"
#include "cursiv/references/DefaultScopeProvider.hpp"

class MyScopeProvider final : public cursiv::DefaultScopeProvider {
 public:
  using DefaultScopeProvider::DefaultScopeProvider;
  // Override what your language changes.
};

void install_core_module(MyLangCoreServices& services) {
  mylang::generated::MyLang::installGeneratedModule(services);
  services.scopeProvider = std::make_unique<MyScopeProvider>(services);
  register_validation_checks(services);
}
```

Replace editor providers in `install_lsp_module` in the same way.

Replace shared services in the function that registers your languages
(`register_lsp_services` in the scaffold). It runs after the shared defaults
are installed:

```cpp title="src/lsp/mylang/LspModule.cpp"
void register_lsp_services(cursiv::SharedCoreServices& sharedServices) {
  auto& shared = dynamic_cast<MyLangSharedServices&>(sharedServices);
  shared.executeCommandHandler = std::make_unique<MyCommandHandler>();
  // ...then call registerLspLanguage, as the scaffold does.
}
```

Recipes show complete examples: [scoping](../recipes/scoping.md),
[case-insensitive names](../recipes/case-insensitive.md),
[validation](../recipes/validation.md) and [formatting](../recipes/formatting.md).

## Service list

The **Default** column says what provides a service when you do not: the
framework, the module generated from your grammar, or nothing.

### Shared core services

| Service | Purpose | Default |
|---|---|---|
| `documents` | Hold the documents of the workspace | Framework |
| `documentFactory` | Create a document from a URI or a text | Framework |
| `documentBuilder` | Build documents through the [lifecycle](#document-lifecycle), and rebuild them after a change | Framework |
| `indexManager` | Index the exported symbols and references of every document | Framework |
| `serviceRegistry` | Hold the registered languages and find a document's language | Framework |
| `workspaceManager` | Load the documents of the workspace folders | Framework |
| `fileSystemProvider` | Read files and folders | An empty file system; the CLI and the language server read the disk |
| `workspaceLock` | Run workspace changes one at a time, and requests as soon as the documents they read are analysed, see [Threads and cancellation](#threads-and-cancellation) | Framework |
| `taskScheduler` | Run work on several threads. Set `CURSIV_WORKERS=0` to use only the calling thread | Framework |
| `observabilitySink` | Report problems that are not document diagnostics, such as an unreadable file or a check that threw | Standard error |

### Language core services

| Service | Purpose | Default |
|---|---|---|
| `languageMetaData` | Give the language ID, file extensions and exact file names | Generated |
| `parser` | Parse a text into its CST and AST | Generated |
| `sourceTranslator` | Rewrite a document's text before it is parsed, see [Translate the text before parsing](#translate-the-text-before-parsing) | None |
| `astReflection` | Describe the AST types | Generated |
| `grammarSource` | Give the grammar's text to tools such as MCP | Generated |
| `nameProvider` | Give the name of an AST node: its `name` member by default | Framework |
| `scopeComputation` | Collect exported and local symbols | Framework |
| `scopeProvider` | Find symbols visible from a reference | Framework |
| `linker` | Resolve references | Framework |
| `references` | Find the references to a declaration | Framework |
| `referenceDescriptionProvider` | Describe a reference for the index | Framework |
| `documentationProvider` | Give the documentation shown by hover and completion | Framework |
| `commentProvider` | Find the comment written above a node, by default in a hidden terminal named `ML_COMMENT` | Framework |
| `parserErrorMessageProvider` | Word the syntax errors of a document | Framework |
| `validationRegistry` | Register checks for AST types | Framework |
| `documentValidator` | Report a document's parse errors and run its checks; override `nodeFilter` to skip the checks of some nodes | Framework |

### Shared LSP services

| Service | Purpose | Default |
|---|---|---|
| `languageServer` | Handle the handshake and the client's notifications | Framework |
| `languageClient` | Send messages to the client | Set during a session |
| `configurationProvider` | Read the client's settings: `getConfiguration("mylang", "server")` gives `mylang.server`; a check reads [`mylang.validation`](../recipes/validation.md#read-a-setting) | Framework |
| `workspaceSymbolProvider` | Search symbols across the workspace | Framework |
| `nodeKindProvider` | Give the symbol and completion kind of a node | Framework |
| `fuzzyMatcher` | Rank names by how near they are to typed text; a reference and a symbol search offer the 1,000 nearest | Framework |
| `mcpService` | Serve the [MCP tools](mcp.md) | Installed by the language server |
| `executeCommandHandler` | Run the commands a client requests; derive from `AbstractExecuteCommandHandler` | None |
| `fileOperationHandler` | React when files are created, renamed or deleted | None |
| `documentSaveHandler` | React when the client saves a document, see [Saves and notebooks](#saves-and-notebooks) | None |
| `notebookDocuments` | Sync notebooks, whose cells become documents, see [Saves and notebooks](#saves-and-notebooks) | None |
| `textDocumentContentProvider` | Give the text of virtual documents; `DefaultTextDocumentContentProvider` serves a [built-in library](../recipes/scoping.md#add-a-built-in-library) | None |

### Language LSP services

The server advertises an editor feature only when its provider is installed.
It calls a provider once the document has reached the state in the
**Called at** column, or once every document has, where it says *workspace*.
See [Document lifecycle](#document-lifecycle).

| Service | Feature | Called at | Default |
|---|---|---|---|
| `completionProvider` | Completion | `Linked` | Framework |
| `hoverProvider` | Hover | `Linked` | Framework |
| `definitionProvider` | Go to definition | `Linked` | Framework |
| `referencesProvider` | Find references | `IndexedReferences`, workspace | Framework |
| `documentHighlightProvider` | Highlight related occurrences | `IndexedReferences`, workspace | Framework |
| `renameProvider` | Rename | `IndexedReferences`, workspace | Framework |
| `documentSymbolProvider` | Document outline | `Parsed` | Framework |
| `foldingRangeProvider` | Folding | `Parsed` | Framework |
| `selectionRangeProvider` | Expand selection | `Parsed` | Framework |
| `semanticTokenProvider` | Semantic highlighting, see [Customize semantic tokens](#customize-semantic-tokens) | `Linked` | None |
| `codeActionProvider` | Quick fixes | `Validated` | Framework |
| `formatter` | Formatting rules, see [Formatting](../recipes/formatting.md) | `Parsed` | None |
| `declarationProvider` | Go to declaration | `Linked` | None |
| `typeDefinitionProvider` | Go to type definition | `Linked` | None |
| `implementationProvider` | Go to implementation | `IndexedReferences`, workspace | None |
| `callHierarchyProvider` | Call hierarchy | `IndexedReferences`, workspace | None |
| `typeHierarchyProvider` | Type hierarchy | `IndexedReferences`, workspace | None |
| `signatureHelpProvider` | Signature help | `IndexedReferences` | None |
| `inlayHintProvider` | Inlay hints | `IndexedReferences` | None |
| `documentLinkProvider` | Document links | `Parsed` | None |
| `documentColorProvider` | Colours in the text, and the colour picker | `Parsed` | None |
| `linkedEditingRangeProvider` | Texts edited together, such as the two names of a tag | `Parsed` | None |
| `codeLensProvider` | Code lenses | `IndexedReferences`, workspace | None |

Typing `.` or `(` does not open completion or signature help by default, and
nothing is formatted while the user types. To change that, override
`completionOptions`, `signatureHelpOptions` or the formatter's
`formatOnTypeOptions` to name the characters.

In a call or type hierarchy provider, use `hierarchyNodesAt` and
`hierarchyNodeOfItem` from `cursiv/hierarchy/HierarchyProviderSupport.hpp` to
find the declarations at a position, and the one an item stands for.

To call a provider at another state, set it in `requestStates` in
`register_lsp_services`. This completion offers only keywords, so it needs no
links:

```cpp
shared.requestStates.completion = cursiv::DocumentState::Parsed;
```

## Document lifecycle

A new or edited document is `Changed`. The `documentBuilder` takes it through
these states, in order:

| State | Done by | Result |
|---|---|---|
| `Parsed` | `parser` | The CST and AST |
| `IndexedContent` | `scopeComputation`, `indexManager` | The symbols other documents can see |
| `ComputedScopes` | `scopeComputation` | The symbols visible inside the document; a reference now resolves when you read it |
| `Linked` | `linker`, `scopeProvider` | Every reference resolved or reported |
| `IndexedReferences` | `indexManager` | Who refers to what, for navigation |
| `Validated` | `documentValidator` | The diagnostics |

When a document changes, the builder also relinks the documents that refer
directly to it or look up a name it adds or removes. If a scope or a check of
your language follows a chain of files, such as inherited members, override
`affectedDocuments` in a `DefaultIndexManager` to add the files behind them, as
the
[Domainmodel example](https://github.com/ydaveluy/cursiv/blob/main/examples/domainmodel/src/core/domainmodel/DomainModelIndex.hpp)
does.

With validation disabled, a build ends at `IndexedReferences`. If one of your
services throws, its document keeps its last completed state and gets a
`language-service-error` diagnostic; other documents continue. A scope provider
or a check that throws only puts an error on its reference or node, and the
build goes on.

To keep a computed result, such as an inferred type, use a `WorkspaceCache`: a
change to any document empties it. When the result depends on one document only,
use a `DocumentCache`. Pass the state your computation needs, `Linked` or
`IndexedReferences`, or none if it only reads the tree. Here it needs resolved
references:

```cpp
#include "cursiv/utils/WorkspaceCache.hpp"

// A member of a service, where `shared` is the shared services.
cursiv::WorkspaceCache<const ast::Entity*, bool> _cycles{
    shared, cursiv::DocumentState::Linked};
```

`_cycles.get(entity, compute)` calls `compute` only when it holds no answer.

To run your own step each time a build reaches a state, call
`documentBuilder->onBuildPhase(state, listener)` and keep the subscription it
returns: it stops when destroyed. The listener also runs when the MCP `validate`
tool builds a text that nothing saves. To skip that text, return when
`workspaceLock->publishedState()` is below `state`.

## Customize scoping

By default, a document exports its root and the named nodes directly below it,
and a named node is visible inside its container. A reference searches the
enclosing containers from the inside out, then the exports of all documents.

A language without references builds faster without local symbols. Set
`services.scopeComputation` to a `cursiv::EmptyScopeComputation` in its module:
the exports stay the same, and a `{@link name}` finds exported names only.

| Derive from | Override | To choose |
|---|---|---|
| `DefaultScopeComputation` | `collectExportedSymbols` | What a document exports |
| `DefaultScopeComputation` | `addLocalSymbol` | Where a node is visible in its document |
| `DefaultScopeProvider` | `isVisible` | Which symbols a reference may target |
| `DefaultScopeProvider` | `visitGlobalScope` | Which exports are searched; call the base method to search them |
| `DefaultLinker` | `buildErrorMessage` | [The error message](../recipes/validation.md#reword-the-frameworks-errors) |

In a scope computation, read only the current document and no reference: links
are not resolved yet. In `addLocalSymbol`, `symbols.add(container, description)`
makes a node visible in one container. A symbol borrows its name: keep a
computed one alive with `symbols.keepText` there, and with `document.keepText`
in `collectExportedSymbols`. See
[Qualified names and scoping](../recipes/scoping.md).

## Customize completion

Derive from `DefaultCompletionProvider` and override what your language changes:

| Hook | Decides |
|---|---|
| `completionFor` | What one possible element offers |
| `completionForCrossReference` | The items of a cross-reference |
| `completionForKeyword` | The item of a keyword |
| `visitReferenceCandidates` | Which targets a cross-reference proposes |
| `createReferenceCompletionItem` | How a target is shown |
| `getReferenceDocumentation` | The documentation of a target |
| `filterKeyword` | Whether a keyword is offered; by default those with a letter |
| `continueCompletion` | Whether to try the next way of reading the caret |
| `deduplicateItems` | Which items are kept |
| `fillCompletionItem`, `buildCompletionTextEdit` | How a value becomes an item and what it replaces |

`context.node()` is the node at the caret, or null at the very start of a
document. `context.trigger` tells how the client asked, and may be empty.

Pass each item to `accept(context, value)` with a `label`, a `node` or a
`nodeDescription`. An item without its own `textEdit` is dropped when it does
not match what is typed.

A terminal such as `ID` recognizes a name but suggests nothing. To suggest
fixed words, use keywords: `rule<kw<"public", "private">>`.

## Customize semantic tokens

No provider is installed by default. `GrammarSemanticTokenProvider` colours
keywords, operators, numbers, strings, comments, declarations and references
from the grammar, without modifiers. Install it, or a class of your own
such as the `MyTokens` below, in `install_lsp_module`:

```cpp
services.semanticTokenProvider = std::make_unique<MyTokens>(services);
```

To colour differently, derive from it or from `AbstractSemanticTokenProvider`
and override:

| Hook | Decides |
|---|---|
| `computeHighlighting` | The tokens of a document between `begin` and `end`: each passed to `accept` with its text offsets, type and modifiers. Called on several slices of a large document at the same time |
| `tokenTypes`, `tokenModifiers` | The names the token types and modifiers stand for; by default the protocol's standard ones, `cursiv::lsp::SemanticTokenTypes::kValues` and `cursiv::lsp::SemanticTokenModifiers::kValues` |
| `semanticTokensOptions` | The legend and requests the server announces |

A token's `type` indexes `tokenTypes()` and its `modifiers` hold one bit per
index of `tokenModifiers()`. Use `tokenType("keyword")` and
`tokenModifier("readonly")` to look them up by name. Tokens may come in any
order; where two overlap, the one that starts first wins.

```cpp
#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"

// Marks every declaration the grammar colours as `type` or `property`.
class MyTokens : public cursiv::GrammarSemanticTokenProvider {
 public:
  using GrammarSemanticTokenProvider::GrammarSemanticTokenProvider;

 protected:
  void computeHighlighting(const cursiv::Document& document,
                           cursiv::TextOffset begin, cursiv::TextOffset end,
                           cursiv::SemanticTokenAcceptor accept,
                           const cursiv::CancellationToken& token)
      const override {
    const auto declared = tokenModifier("declaration");
    const auto type = tokenType("type");
    const auto property = tokenType("property");
    GrammarSemanticTokenProvider::computeHighlighting(
        document, begin, end,
        [&](cursiv::SemanticToken coloured) {
          if (coloured.type == type || coloured.type == property)
            coloured.modifiers |= declared;
          accept(coloured);
        },
        token);
  }
};
```

Add your own names after the standard ones. All the languages of a server must
give an index the same name.

Full, delta and range requests work as is: after an edit, the editor receives
only the tokens that changed.

## Customize references and rename

Find references, highlights, rename and the MCP tools share the `references`
service. Derive from `DefaultReferences` and override:

| Hook | Decides |
|---|---|
| `findDeclarations` | What a position in a document names |
| `findReferences` | Where declarations are named |
| `getSelfNodes` | All the declarations of one thing, such as the parts of a partial class; return the same list for each part |

To find references from your own code, for example to report an unused
declaration, call `services.references->findReferences(targets, options, token)`.

`DefaultRenameProvider` writes the new name at the declaration and at every
reference. It refuses a name that would not parse there, and a rename that
would edit a [virtual document](../recipes/scoping.md#add-a-built-in-library).
It does not look for conflicts with other declarations: check those in your own
provider, and refuse the name with a message for the user by throwing
`cursiv::RequestError(message)`, from `cursiv/rpc/RequestError.hpp`. Override
`renameSites` to write another text at some places, such as a qualified name,
and `prepareRename` to select the part to edit. See `DomainModelRenameProvider`
in the [Domainmodel example](../examples/index.md).

## Resolve code actions and code lenses on demand

An editor asks for code actions each time the caret moves, and for the code
lenses of the whole document. When an action's edit or a lens's command is
costly, leave it out and compute it only when the user picks the action or
the editor shows the lens:

| Provider | Override | Fills in |
|---|---|---|
| `CodeActionProvider` | `resolvesCodeActions()` returns true, and `resolveCodeAction` | The `edit` of an action returned without one |
| `CodeLensProvider` | `resolvesCodeLenses()` returns true, and `resolveCodeLens` | The `command` of a lens returned without one |

The resolve method gets the same document and the item's own `data`.

## Threads and cancellation

Builds and requests use several threads: keep temporary state in local
variables, not in the service. When a method receives a
`const CancellationToken&`, pass it to every call that accepts one and call
`throwIfCancelled(token)` inside long loops, so that work stops when its result
is no longer needed. Use `kNoCancel` only when you have no token.

Cursiv locks the workspace before it calls a provider, but not before a command,
a save notification or your own message handlers. There, use
`shared.workspaceLock`:

| Call | Runs your function |
|---|---|
| `readAt(uri, state, read, token)` | On that document, as soon as it reaches the state |
| `readAt(uri, wholeWorkspace(state), read, token)` | On that document, once every document has reached the state, for instance to count references |
| `readAt(state, read, token)` | On no document in particular, once every document has reached the state |
| `write(change)` | Alone, to change documents. End it with one `documentBuilder->update` |

`readAt` gives back an `optional` with what your function returns. It is empty
when there is no such document, or when its analysis stopped before the state,
for instance because one of your services threw. Return data of its own,
such as a `std::string`: a pointer or a `std::string_view` into a document is
invalid after the next change. Do not use the lock again inside your function.

A notification handler must not wait for an analysis, so it never calls
`readAt`. To read documents there, call
`documentBuilder->update({}, {}, cursiv::kNoCancel)` in a `write`, then read them
in that same `write`.

## Handle other messages

In `register_lsp_services`, with the `shared` of
[Replace a service](#replace-a-service), register the messages Cursiv does not
handle: the protocol's by their type, your own by their name.

```cpp
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

shared.languageServer->onRequest<cursiv::lsp::MonikerRequest>(
    [&shared](const cursiv::lsp::MonikerParams& params,
              const cursiv::CancellationToken& token) {
      return monikers(shared, params, token);
    });
shared.languageServer->onRequest(
    "mylang/diagram",
    [&shared](const cursiv::JsonValue& uri,
              const cursiv::CancellationToken& token) -> cursiv::JsonValue {
      const auto draw = [&](const cursiv::Document& document) {
        return diagramOf(document, token);
      };
      return shared.workspaceLock
          ->readAt(uri.string(), cursiv::DocumentState::Linked, draw, token)
          .value_or("");
    });
shared.languageServer->onNotification(
    "mylang/refresh",
    [&shared](const cursiv::JsonValue& param) { refresh(shared, param); });
```

The handler of a named message receives the client's value, or null. Your
handler replaces the one Cursiv has for the same message, except for
`initialize`, `shutdown`, `exit` and `$/cancelRequest`. To announce a capability
that goes with it, or to act once the client is ready, derive from
`DefaultLanguageServer`, extend `initialize` or `initialized`, and install your
class as `languageServer` before you register handlers and languages.

To write to the client during a session, call `sendNotification` or
`sendRequest` of `shared.languageClient`, with a type or a name too:

```cpp
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/runtime/LanguageClient.hpp"

shared.languageClient->sendNotification<cursiv::lsp::LogMessageNotification>(
    {.type = cursiv::lsp::MessageType::Info, .message = "Ready"});
```

## Saves and notebooks

To react to saves, install a `documentSaveHandler` among the shared services.
Its `saveOptions()` says which messages you want:

| Option | Hook | Called |
|---|---|---|
| `willSave` | `willSaveDocument` | Before the client saves |
| `willSaveWaitUntil` | `willSaveDocumentWaitUntil` | Before saving an open document, once it is `Parsed`. The client applies the returned edits |
| `save` | `didSaveDocument` | After the client saves |

To sync notebooks, install `notebookDocuments` in `register_lsp_services` with
the notebook types and cell languages the client sends:

```cpp
#include "cursiv/workspace/DefaultNotebookDocuments.hpp"

cursiv::lsp::NotebookDocumentSyncOptions options;
cursiv::lsp::NotebookDocumentFilterWithNotebook filter;
filter.notebook = std::string("mylang-notebook");
filter.cells = std::vector<cursiv::lsp::NotebookCellLanguage>{{.language = "mylang"}};
options.notebookSelector.push_back(std::move(filter));
shared.notebookDocuments =
    std::make_unique<cursiv::DefaultNotebookDocuments>(std::move(options));
```

Each cell is then a document of its language. Read the current state with
`getNotebookDocument`, `getNotebookCell` or `findNotebookDocumentForCell`. To
react to a change, override `didOpen`, `didChange`, `didSave` or `didClose` on
`DefaultNotebookDocuments` and call the base method first.

## Translate the text before parsing

Some languages rewrite their text before reading tokens: Java decodes
`\u0061` escapes, C joins a line ending in a backslash to the next. Write a
translator and install it as the language's `sourceTranslator`:

```cpp title="src/core/mylang/CoreModule.cpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"

// A backslash before a line break joins the two lines.
class LineSpliceTranslator final : public cursiv::SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 cursiv::SourceTranslation& out,
                 const cursiv::CancellationToken& /*cancelToken*/)
      const override {
    for (auto at = source.find("\\\n"); at != std::string_view::npos;
         at = source.find("\\\n", at + 2))
      out.replace(at, at + 2, "");
  }
};

void install_core_module(MyLangCoreServices& services) {
  mylang::generated::MyLang::installGeneratedModule(services);
  services.sourceTranslator = std::make_unique<LineSpliceTranslator>();
  register_validation_checks(services);
}
```

Call `replace(begin, end, spelling)` in source order, without overlaps; the
text between calls is kept. `out.error(begin, end, message)` reports a
malformed piece. A translator that depends on settings or on other files takes
the services in its constructor.

AST values hold the translated text (`f\u006fo` gives `foo`), while positions,
diagnostics and the editor features still refer to the original document.
`parser->parse(text)` does not use the translator; call
`parseDocumentText(services, uri, text, token)` to go through it.

## Advanced: add a service

Add a member to the scaffold's `MyLangCoreServices` and initialize it in
`install_core_module`, after the services it depends on:

```cpp
// In MyLangCoreServices:
std::unique_ptr<const MyAnalysis> analysis;

// In install_core_module:
services.analysis = std::make_unique<const MyAnalysis>(services);
```

Pass the services container to the constructor and read other services
through it, so that your service uses the ones you replaced. A validator also
registers its methods with `validationRegistry`; see
[Custom validation](../recipes/validation.md).
