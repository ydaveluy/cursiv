# Services

A service implements one part of a language, such as parsing, validation or
an editor feature. The CLI, the language server and tests use the same
services.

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
  containers or `services.shared()` on a `CoreServices&`.
- **Core services** are what the CLI, tests and programs need. **LSP
  services** add the editor features. An LSP container extends the core one,
  so a language server has both.

The MyLang scaffold declares its core containers in
`src/core/mylang/CoreServices.hpp` and its editor containers in
`src/lsp/mylang/LspServices.hpp`.

## Replace a service

The framework installs the default services, then calls your module
functions. Assign a member there to replace its default. Replace language
services in `install_core_module`:

```cpp title="core/CoreModule.cpp"
void install_core_module(MyLangCoreServices& services) {
  mylang::generated::MyLang::installGeneratedModule(services);
  services.scopeProvider = std::make_unique<MyScopeProvider>(services);
  register_validation_checks(services);
}
```

Replace editor providers in `install_lsp_module` after the framework installs
the defaults. On large documents, the scheduler can call `getNameNode` and
`createSymbol` concurrently on different nodes. Keep temporary state local
to each call. The outline retains the source order of siblings.

Replace shared services in the function that registers your languages
(`register_lsp_services` in the scaffold). It runs after the shared defaults
are installed:

```cpp title="lsp/LspModule.cpp"
void register_lsp_services(cursiv::SharedCoreServices& sharedServices) {
  auto& shared = dynamic_cast<MyLangSharedServices&>(sharedServices);
  shared.executeCommandHandler = std::make_unique<MyCommandHandler>();
  // ...then create and register the language services, as the scaffold does.
}
```

Recipes show complete examples: [scoping](../recipes/scoping.md),
[case-insensitive names](../recipes/case-insensitive.md) (a `MyScopeProvider`),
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
| `workspaceLock` | Run workspace updates one at a time, and let requests read the workspace between them | Framework |
| `taskScheduler` | Share workers across builds, rename, highlights, document symbols and semantic tokens. Set `CURSIV_WORKERS=0` to run inline | Framework |
| `observabilitySink` | Report problems that are not document diagnostics, such as an unreadable file or a check that threw | Standard error |

For a span, `taskScheduler->parallelFor(token, items, minRun, task)` calls
`task(run, index)`. Allocate one result per run with
`TaskScheduler::runCount(items.size(), minRun)`. Indices start at zero and
follow input order even when runs finish out of order. The last run takes
the remainder. Only pool workers may pick up work from another caller.

### Language core services

| Service | Purpose | Default |
|---|---|---|
| `languageMetaData` | Give the language ID, file extensions and exact file names | Generated |
| `parser` | Parse a text into its CST and AST | Generated |
| `sourceTranslator` | Rewrite a document's text before it is parsed, see [Translate the text before parsing](#translate-the-text-before-parsing) | None |
| `astReflection` | Describe the AST types | Generated |
| `grammarSource` | Give the grammar's text to tools such as MCP | Generated |
| `nameProvider` | Give the name of an AST node | Framework |
| `scopeComputation` | Collect exported and local symbols | Framework |
| `scopeProvider` | Find symbols visible from a reference | Framework |
| `linker` | Resolve references | Framework |
| `references` | Find the references to a declaration | Framework |
| `astNodeLocator` | Give a node's path in its document, and the node at a path | Framework |
| `astNodeDescriptionProvider` | Describe a named node for scopes and the index | Framework |
| `referenceDescriptionProvider` | Describe a reference for the index | Framework |
| `documentationProvider` | Give the documentation shown by hover and completion | Framework |
| `commentProvider` | Find the comment written above a node, by default in a hidden terminal named `ML_COMMENT` | Framework |
| `parserErrorMessageProvider` | Word the syntax errors of a document | Framework |
| `validationRegistry` | Register checks for AST types | Framework |
| `documentValidator` | Report a document's parse errors and run its checks | Framework |

### Shared LSP services

| Service | Purpose | Default |
|---|---|---|
| `languageServer` | Handle the client's requests | Framework |
| `languageClient` | Send messages to the client | Set during a session |
| `configurationProvider` | Read the client's settings | Framework |
| `workspaceSymbolProvider` | Search symbols across the workspace | Framework |
| `nodeKindProvider` | Give the symbol and completion kind of a node | Framework |
| `fuzzyMatcher` | Match typed text against names, for completion and symbol search | Framework |
| `mcpService` | Serve the [MCP tools](mcp.md) | Installed by the language server |
| `executeCommandHandler` | Run the commands a client requests | None |
| `fileOperationHandler` | React when files are created, renamed or deleted | None |
| `documentSaveHandler` | React when the client saves a document, see [Saves and notebooks](#saves-and-notebooks) | None |
| `notebookDocuments` | Sync notebooks, whose cells become documents, see [Saves and notebooks](#saves-and-notebooks) | None |
| `textDocumentContentProvider` | Give the text of virtual documents | None |

### Language LSP services

The server advertises an editor feature only when its provider is installed.
It calls a provider once the document has reached the state in the
**Called at** column, or once every document has, where it says *workspace*.
See [Document lifecycle](#document-lifecycle). To choose other states, replace
the server that `installDefaultSharedLspServices` installed, in
`register_lsp_services` like any shared service; here for a completion that
offers only keywords:

```cpp
shared.languageServer = std::make_unique<cursiv::DefaultLanguageServer>(
    shared, cursiv::RequestStates{.completion = cursiv::DocumentState::Parsed});
```

A request sees edits sent before it. A provider that uses diagnostics needs
`Validated`. A provider that works on syntax alone can run at `Parsed`.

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
| `codeLensProvider` | Code lenses | `IndexedReferences` | None |

### Resolve code actions and code lenses on demand

An editor asks for code actions each time the caret moves, and for the code
lenses of the whole document. When an action's edit or a lens's command is
costly, leave it out and compute it only when the user picks the action or
the editor shows the lens:

| Provider | Override | Fills in |
|---|---|---|
| `CodeActionProvider` | `resolvesCodeActions()` returns true, and `resolveCodeAction` | The `edit` of an action returned without one |
| `CodeLensProvider` | `resolvesCodeLenses()` returns true, and `resolveCodeLens` | The `command` of a lens returned without one |

The resolve method gets the same document and the item's own `data`. If the
document changed in between, the item comes back unresolved. A client that
cannot resolve the item gets it filled in with the first answer.

## Convert positions in a request

Pass the request token to `lineCount`, `offsetAt`, `positionAt`, `rangeAt`,
`getText(range, token)` and the `TextDocument::Cursor` constructor. The first
conversion builds the line index. A cancelled reader can leave while another
request builds it. Cancelling the builder lets the next reader retry.

## Customize references

Find references, document highlight, rename and the MCP tools ask the
`references` service about every declaration under the caret at once, with
`findReferences(targets, options, token)`. For one declaration, pass a span of one.
Each place comes once, in document order. Derive from `DefaultReferences` and
override:

| Hook | Decides |
|---|---|
| `findDeclarations` | What a position in a document names |
| `findReferences` | Where the targets are named |
| `getSelfNodes` | The members represented by a declaration, given its first incoming multi-reference if any |
| `getSelfReferences` | The declaration sites for the supplied group of members |

With `includeDeclaration`, the default `findReferences` asks once per group.
`getSelfNodes` must return the same group for each of its members.
The service passes those members directly to `getSelfReferences`.
Several members can contribute the same site. `findReferences` keeps the
first row for each site and returns the rows in document order. Overrides
must do the same.

A reference description provider returns `ReferenceDescriptions` for one
source document. Add vectors of `ReferenceSite` to `byTarget[targetDocumentId]`
in traversal order. A provider can supply a single vector for each file.
The index keeps ordered batches in place and returns matches in source document
and offset order. The visitor receives both IDs and can use `row.isLocal()`.

Pass `{targetDocument, targetSymbol, sourceDocument}` as the query to
`IndexManager::visitReferences`. Omit the source to search all documents.
A declaration group can be defined by a multi-reference in another document,
so declaration lookups need the full search even for document highlights.

Pass the request token before the visitor in `IndexManager::visitReferences`
and in `DocumentReferences::visitResolved`, `visitUnresolved` and `visitIn`.
Both `visitReferences` and `visitIn` can build an index on first use.
Cancelling that build allows a later call to retry. Copy any row you need
after the visit.

## Customize rename

`DefaultRenameProvider` uses the reference index to find edits. It checks
each changed name against the current scope and reparses each affected
document once to check the grammar. The workspace scheduler can check
different documents in parallel. A conflict at one site rejects the whole
rename. This check covers the edited names and does not simulate the
workspace after the rename.

Override `renameSites` to preserve qualifiers or update references to members
of a renamed package. Supply the complete text of each name, including any
comments between its parts. If two edits cover the same span, the last wins.
Override `prepareRename` to select the part the user should enter.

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

`getCompletion` receives the request's `CompletionParams`. Every hook that
takes a `context` reads how the client asked in `context.trigger`: its
`triggerKind`, and the `triggerCharacter` typed. It is empty when the client
does not say.

Pass a value to `accept(context, value)`. A value with no `textEdit` must match
what is typed. It gets its label from `label`, `node` or `nodeDescription`.
`context.node()` gives the node at the caret, or null at the very start of a
document. Where the caret opens the rule that writes a reference, or the reference
belongs to a class the node at the caret is not, a scope asked for its targets
sees a new node of that class as `container`, with the node at the caret as its
parent and its own members empty. It lasts only for the request, so do not keep
it.

For a choice of suggested words, write a data rule such as
`rule<kw<"public"> | kw<"private">>`. The default provider offers its
keywords and visible reference targets. A named terminal such as `ID` can
recognize a name but supplies no suggestions of its own.

## Customize semantic tokens

`GrammarSemanticTokenProvider` colours keywords, operators, numbers, strings,
comments, declarations and references from the grammar, with no modifier. To
colour differently, derive from it or from `AbstractSemanticTokenProvider` and
override:

| Hook | Decides |
|---|---|
| `computeHighlighting` | The tokens of a document: each passed to `accept` with its text offsets, type and modifiers |
| `tokenTypes`, `tokenModifiers` | The names the token types and modifiers stand for; by default the protocol's standard ones, `kSemanticTokenTypes` and `kSemanticTokenModifiers` |
| `semanticTokensOptions` | The legend and requests the server announces |

A token's `type` indexes `tokenTypes()` and its `modifiers` hold one bit per
index of `tokenModifiers()`. Use `tokenType("keyword")` and
`tokenModifier("readonly")` to look them up by name. Tokens may arrive in
any order. For overlaps, the earliest start wins, then the longest span,
then the first token passed to `accept`.

```cpp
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

The server announces one legend for all its languages. Keep the standard names
at their index and add your own after them: `initialize` fails if two languages
give one index different names.

`GrammarSemanticTokenProvider` enables `full/delta` when the client requests
delta support at initialization. The provider still computes the full set of
tokens. It keeps the last encoded result per open document and sends only the
changes when the client's `previousResultId` matches. An unknown ID gets a
full response.

Providers derived directly from `AbstractSemanticTokenProvider` can opt in by
setting `full` to `lsp::SemanticTokensFullDelta{.delta = true}` in
`semanticTokensOptions`. Every language advertising semantic tokens must
support deltas for the shared server to advertise them.

## Saves and notebooks

To learn of saves, install a `documentSaveHandler` among the shared services.
Its `saveOptions()` says which notifications the client sends, and only those
are announced:

| Option | Hook | Called |
|---|---|---|
| `willSave` | `willSaveDocument` | Before the client saves |
| `willSaveWaitUntil` | `willSaveDocumentWaitUntil` | Before saving an open document. The client applies the returned edits |
| `didSave` | `didSaveDocument` | After the client saves |

To sync notebooks, install `notebookDocuments` with the notebook types and cell
languages the client sends:

```cpp
lsp::NotebookDocumentSyncOptions options;
lsp::NotebookDocumentFilterWithNotebook filter;
filter.notebook = std::string("mylang-notebook");
filter.cells = lsp::Array<lsp::NotebookCellLanguage>{{.language = "mylang"}};
options.notebookSelector.push_back(std::move(filter));
shared.notebookDocuments =
    std::make_unique<cursiv::DefaultNotebookDocuments>(std::move(options));
```

Each cell is an open document of its language. It is built, validated and
available for requests until its notebook closes. Use `getNotebookDocument`,
`getNotebookCell` or `findNotebookDocumentForCell` to read the current state.
To react before the cells change, override `didOpen`, `didChange`, `didSave` or
`didClose` on `DefaultNotebookDocuments` and call the base method first.
A `didChange` override returns the base result so the server applies cell
edits only for a newer version of an open notebook.

## Add your own protocol methods

Register methods the protocol does not define before the session starts:

```cpp
shared.languageServer->onRequest(
    "mylang/generate",
    [&](const lsp::LSPAny& param, const cursiv::CancellationToken& token)
        -> lsp::LSPAny { return generate(param, token); });
shared.languageServer->onNotification(
    "mylang/refresh", [&](const lsp::LSPAny& param) { refresh(param); });
```

A handler receives the client's value or null. Notifications run in order.
A request sent after a notification waits until its handler returns.

LSP requests, MCP tools and resource readers receive a
`const CancellationToken&`. Formatting rules access it through
`builder.cancelToken()`. Cancellation arguments are required. Forward the
request token to downstream services and call `throwIfCancelled(token)`
inside long loops. Pass `kNoCancel` explicitly only when the caller has
no token.

LSP replies with `RequestCancelled`. MCP over stdio drops the cancelled
reply. A response already being written must finish its frame.

To write to the client, call `shared.languageClient->sendNotification` or
`sendRequest` during a session.

To follow workspace folders, derive from `DefaultLanguageServer`, override
`didChangeWorkspaceFolders`, and set `changeNotifications` on the
`workspaceFolders` capability in `initialize`.

## Translate the text before parsing

Some languages rewrite their text before reading tokens: Java decodes
`\u0061` escapes, C joins a line ending in a backslash to the next. Write a
translator and install it as the language's `sourceTranslator`:

```cpp title="core/CoreModule.cpp"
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
}
```

Call `replace(begin, end, spelling)` in source order, without overlaps; the
text between calls is kept. `out.error(begin, end, message)` reports a
malformed piece. A document the translator leaves untouched is parsed as it
is. `uri` names the document being read. A translator that depends on
settings or on other files takes the services in its constructor. It runs on
several documents at once.

Documents are read through the translator. `parser->parse(text)` reads the
text as it is, and `parseDocumentText(services, uri, text, token)` reads it as
the document at `uri`.

The parser reads the translated text, so AST values hold the decoded text
(`f\u006fo` gives `foo`). Positions in the syntax tree, diagnostics,
completion and the other editor features still refer to the original
document.

## Use a language from a program

`createLanguage` creates a workspace with your language registered:

```cpp
#include "cursiv/services/CoreLanguage.hpp"
#include "mylang/CoreServices.hpp"

const auto language = cursiv::createLanguage<
    mylang::MyLangCoreServices, mylang::MyLangSharedCoreServices,
    mylang::install_core_module>();
```

`language.language` gives the language services and `*language.shared` the
shared services. Keep the returned object alive while you use them. See
[Read the AST from a program](../learn/consume-the-ast.md) and
[Several languages](../recipes/multiple-languages.md).

Use `language.language.grammarSource` to display the grammar or look up a
rule's text by name.

## Document lifecycle

A new or edited document is `Changed`. The `documentBuilder` moves it
through these states, in order:

| State | Available result |
|---|---|
| `Parsed` | The CST and AST |
| `IndexedContent` | Exported symbols in the workspace index |
| `ComputedScopes` | Local symbols; a reference resolves when you read it |
| `Linked` | Resolved references or linking errors |
| `IndexedReferences` | Reference information for navigation and dependency tracking |
| `Validated` | Diagnostics for the validation categories selected for this build |

Editing a document preserves its identity and replaces its tree. The builder
returns dependants to `ComputedScopes` before dropping the old tree. A targeted
`build` resumes these links once every document outside the build has reached
`IndexedContent` or failed.

Override `IndexManager::affectedDocuments` to add source IDs to the default
set of dependants. The index tracks both resolved targets and names looked
up in global scope, including names with no match. Override `remove` to
release data that survives a reset on deletion.

On update, `IndexManager::collectUnresolved(changed, sources)` selects which
other sources to retry. The builder supplies unindexed documents with broken
links. The default index adds indexed documents with broken links. An override
can adjust this set without affecting the dependants of changed targets.

A custom builder checks the validation request of every document on update.
Override `validationIsLanguageWide()` to return true only if language options
and registered categories fully determine the request. The builder can then
skip unchanged documents that already satisfy it.

A targeted build applies its options to the named documents. Relinking
resumes interrupted requests. The next update checks the current categories.

With validation disabled, a successful build ends at `IndexedReferences`.
If a language service throws, the document stays at its last completed state
with a `language-service-error` diagnostic. Other documents continue. A wait
for a later state of the failed document returns `WaitOutcome::BuildFailed`.
An explicit build retries the failed service. Cancellation and shared workspace
failures propagate to the caller.

Override `collectExportedSymbols` to choose the exports of a document.
`addLocalSymbol(node, document, symbols)` chooses the local declarations: it
runs for every node, and `symbols.add(container, description)` makes a
declaration visible in one container. Keep a computed name alive with
`symbols.keepText`. In a large document several nodes run at once, so the
hook reads the document and writes only to `symbols`. To walk the tree
yourself, override `collectLocalSymbols`, fill a `LocalSymbols::Builder` and
return `symbols.build()`. Read only that document's tree and leave references
unresolved until the other scopes are ready.

`astNodeDescriptionProvider->createDescription(node, {}, &document)` asks
`nameProvider` for the name. An unnamed node gives `std::nullopt`. Supply
a nonempty name to publish an alias or a qualified name.

`DefaultScopeProvider` searches enclosing containers from the inside out,
then the global scope. Override `isVisible` to filter type-compatible
candidates for linking and completion. Override `visitGlobalScope` to
change the source of global entries. An empty `query.name` requests all
entries. Delegate each indexed spelling to the base implementation so a
change to that name also updates references using an alias.

`context.propertyName()` returns the declared property name or an empty
view, just as on `NextFeature`. `context.getDocument()` finds the site's
document even when only the container is available.

In a custom provider, read `auto filter = context.filter()` once per lookup.
It lists the property's target types in declaration order or the single
type requested at a narrowed site. Check `filter.accepts(entry.type)` for
local entries and in the visitor passed to `index.visitByName(query, visitor)`.
Use `index.findByName(query)` when the first matching name suffices.

Reuse one `NameQuery{name, caseSensitive}` across `LocalSymbols::firstNamed`,
`LocalSymbols::visitNamed` and the index. Keep the name text alive for the
lookup. `firstNamed` returns the first entry its predicate accepts. Visitors
return `false` to stop. Return descriptions with a `node` from the current build.

`createLinkingError` receives the site and a `LinkingErrorKind` value
(`NotFound`, `Cycle` or `Thrown`).
Override it to [reword the diagnostic](../recipes/validation.md#reword-the-frameworks-errors).

## Advanced: add a service

Add a member to the scaffold's `MyLangCoreServices` and initialize it in
`install_core_module`, after the services it depends on:

```cpp
// In MyLangCoreServices:
std::unique_ptr<const MyAnalysis> analysis;

// In MyLangCoreServices::visitServices, after the existing entries:
yield({"analysis", true, analysis != nullptr});

// In install_core_module:
services.analysis = std::make_unique<const MyAnalysis>(services);
```

Pass the services container to the constructor and read other services
through it, so that your service uses the ones you replaced. A validator also
registers its methods with `validationRegistry`; see
[Custom validation](../recipes/validation.md).
