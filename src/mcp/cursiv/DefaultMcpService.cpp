#include "cursiv/DefaultMcpService.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "cursiv/McpServer.hpp"
#include "cursiv/McpToolKit.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/grammar/GrammarSource.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LanguageMetaData.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Nearest.hpp"
#include "cursiv/utils/Subscription.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/SpellingActions.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv {

namespace {

constexpr std::string_view kSeverities[] = {"error", "warning", "information",
                                            "hint"};

// Appends the name a description gives, and its type.
void append_name(std::string& out, const AstNodeDescription& description) {
  out += description.name;
  if (description.type == nullptr) return;
  out += " (";
  out += description.type->name;
  out += ')';
}

// Appends where the declaration `node` is: at its name, which is where the
// other tools find it, else at `record`, else in `document` alone.
void append_location(std::string& out, const Document& document,
                     const AstNode* node, NodeId record,
                     const CancellationToken& token) {
  out += document.uri;
  if (node != nullptr)
    if (const CstNodeView name = document.language->nameProvider->getNameNode(
            *node, &document, token))
      record = name.id;
  const Cst& cst = document.parseResult.cst();
  if (record == kNoNode || record >= cst.size()) return;
  out += ':';
  appendToolPosition(out, document, cst[record].begin, token);
}

// Appends `diagnostics`, which are the document's. `spelt` counts the sites
// the answer has spelt, over every document it lists.
void append_diagnostics(std::string& out, const Document& document,
                        std::span<const Diagnostic> diagnostics,
                        unsigned& spelt, const CancellationToken& token) {
  std::vector<const Diagnostic*> all;
  all.reserve(diagnostics.size());
  for (const Diagnostic& diagnostic : diagnostics) all.push_back(&diagnostic);
  const std::vector<std::vector<detail::QuickFix>> spelled =
      detail::spelling_actions(document, all, spelt, token);
  for (std::size_t i = 0; i < all.size(); ++i) {
    throwIfCancelled(token);
    const Diagnostic& diagnostic = *all[i];
    out += '[';
    out += kSeverities[static_cast<unsigned>(diagnostic.severity) - 1];
    out += " at ";
    appendToolPosition(out, document, diagnostic.range.begin, token);
    out += "] ";
    out += diagnostic.message;
    if (!diagnostic.source.empty()) {
      out += " (";
      out += diagnostic.source;
      out += ')';
    }
    // The fixes the runtime would have offered, by title: those the validator
    // attached and those a linking error gets on demand, for a caller with no
    // editor.
    const char* sep = " -- fix: ";
    const auto name = [&](const detail::QuickFix& fix) {
      out += sep;
      out += fix.title;
      sep = "; ";
    };
    for (const detail::QuickFix& fix : diagnostic.details.read().quickFixes)
      name(fix);
    for (const detail::QuickFix& fix : spelled[i]) name(fix);
    out += '\n';
  }
}

constexpr std::string_view kWorkspace = "the workspace";

// The string argument `key`, empty when the call did not pass it.
std::string_view string_argument(const JsonValue& arguments,
                                 std::string_view key) {
  const JsonValue* const value = arguments.field(key);
  return value ? std::string_view(value->string()) : std::string_view{};
}

// Where `name` holds `part` up to case, else `npos`: folding never changes a
// length.
std::size_t find_folded(std::string_view name, std::string_view part) noexcept {
  for (std::size_t i = 0; i + part.size() <= name.size(); ++i)
    if (foldedEqual(name.substr(i, part.size()), part)) return i;
  return std::string_view::npos;
}

void sort_by_uri(std::vector<std::shared_ptr<Document>>& documents,
                 const CancellationToken& token) {
  std::ranges::sort(documents, [&](const auto& a, const auto& b) {
    throwIfCancelled(token);
    return a->uri < b->uri;
  });
}

// The answer of a listing that found no document under `uri`, empty for the
// whole workspace.
McpToolResult no_document(const std::string& uri) {
  return {uri.empty() ? "the workspace holds no document"
                      : uri +
                            " holds no document of the workspace; the "
                            "'documents' tool lists them",
          true};
}

constexpr McpToolArgument kLanguageId{
    "languageId", "string",
    "which language's grammar; the 'languages' tool lists them"};
constexpr McpToolArgument kFile{"file", "string",
                                "absolute path or uri of the document"};
constexpr McpToolArgument kDirectory{
    "directory", "string",
    "absolute path or uri of the only directory, or file, to report (omit or "
    "leave empty for all files)",
    false};

// The uri of the `directory` argument, empty without one.
std::string directory_argument(const JsonValue& arguments) {
  const auto directory = string_argument(arguments, "directory");
  return directory.empty() ? std::string() : toolFileUri(directory);
}

std::vector<std::shared_ptr<Document>> documents_in(
    const SharedCoreServices& shared, const std::string& uri) {
  return uri.empty() ? shared.documents->all()
                     : shared.documents->getDocuments(uri);
}

const GrammarSource* pick_grammar(const SharedCoreServices& shared,
                                  const JsonValue& arguments,
                                  std::string& error) {
  const std::string& languageId = arguments.object().at("languageId").string();
  if (const auto* language =
          shared.serviceRegistry->findServices({}, languageId);
      language && language->grammarSource)
    return language->grammarSource.get();
  std::string served;
  for (const CoreServices* const language : shared.serviceRegistry->all()) {
    if (language->grammarSource == nullptr) continue;
    if (!served.empty()) served += ", ";
    served += language->languageMetaData.languageId;
  }
  error = "no grammar is served for '" + languageId + "'";
  if (!served.empty()) error += "; served: " + served;
  return nullptr;
}

// A text to validate as the content of `uri`, which `named` says is the call's
// own, in `language` when the call gives one.
struct TextToValidate {
  std::string text;
  std::string uri;
  bool named = false;
  const CoreServices* language = nullptr;
};

TextToValidate text_to_validate(const JsonValue& arguments,
                                const SharedCoreServices& shared) {
  TextToValidate input{.text = arguments.object().at("text").string(),
                       .uri = {}};
  if (const auto id = string_argument(arguments, "languageId"); !id.empty()) {
    input.language = shared.serviceRegistry->findServices({}, id);
    if (input.language == nullptr)
      throw std::invalid_argument("no language is registered as '" +
                                  std::string(id) + "'");
  }
  if (const auto file = string_argument(arguments, "file"); !file.empty()) {
    input.uri = toolFileUri(file);
    input.named = true;
    return input;
  }
  if (input.language == nullptr)
    throw std::invalid_argument("'languageId' or 'file' picks the language");
  // A text of no file gets a name its language claims, in no real folder.
  const LanguageMetaData& meta = input.language->languageMetaData;
  std::string name = "text";
  if (!meta.fileExtensions.empty())
    name += normalizeExtension(meta.fileExtensions.front());
  else if (!meta.fileNames.empty())
    name = meta.fileNames.front();
  input.uri = pathToFileUri("/.mcp-scratch/" + name);
  return input;
}

// Answers for the text as the content of its document, inside the caller's
// write: the text is built alone, then the document stands as it did and the
// workspace is built again. `request` stops only the text's own build.
void validate_text(SharedCoreServices& shared, const TextToValidate& input,
                   const CancellationToken& request,
                   const CancellationToken& writeToken,
                   std::optional<McpToolResult>& result) {
  std::stop_source stop;
  const std::stop_callback byRequest(request, [&] { stop.request_stop(); });
  const std::stop_callback byWrite(writeToken, [&] { stop.request_stop(); });
  const CancellationToken token = stop.get_token();
  throwIfCancelled(token);

  const DocumentFactory& factory = *shared.documentFactory;
  std::shared_ptr<Document> document = shared.documents->getDocument(input.uri);
  const CoreServices* const language =
      input.language ? input.language
      : document     ? document->language
                     : shared.serviceRegistry->findServices(input.uri);
  if (language == nullptr) {
    result = McpToolResult{"no language answers for '" + input.uri + "'", true};
    return;
  }
  auto typed = TextDocument::create(
      input.uri, language->languageMetaData.languageId, 0, input.text);
  std::optional<TextDocument> former;
  const bool wasOpen = document != nullptr && document->isOpen;
  if (document != nullptr) {
    const TextDocument& text = document->textDocument();
    former = TextDocument::create(document->uri, std::string(text.languageId()),
                                  text.version(), std::string(text.getText()));
  } else {
    document = factory.create(std::move(typed));
  }

  std::exception_ptr failure;
  // An open document is built from its text, never from the file behind it.
  document->isOpen = true;
  detail::keep_first_failure(failure, [&] {
    if (former)
      factory.attachTextDocument(*document, std::move(typed));
    else
      shared.documents->addDocument(document);
    Document* const built = document.get();
    shared.documentBuilder->build({&built, 1}, token, {.isolated = true});
    const bool failed = document->buildFailed;
    if (!failed && document->state.load() < DocumentState::Validated) {
      result = McpToolResult{"the validation build did not finish", true};
      return;
    }
    std::string out;
    unsigned spelt = 0;
    append_diagnostics(out, *document, document->diagnostics, spelt, token);
    if (out.empty()) out = "No diagnostics: the text is valid.\n";
    if (input.named && !former)
      out += document->uri +
             " is not in the workspace: the text is checked as a new file.\n";
    result = McpToolResult{std::move(out), failed};
  });
  // The reset may fail, in a listener: on its own, it takes no text with it.
  detail::keep_first_failure(failure, [&] {
    if (former)
      shared.documentBuilder->resetToState(*document, DocumentState::Changed);
  });
  detail::keep_first_failure(failure, [&] {
    if (!former) return;
    factory.attachTextDocument(*document, std::move(*former));
    factory.update(*document, kNoCancel);
  });
  document->isOpen = wasOpen;
  detail::keep_first_failure(failure, [&] {
    std::vector<std::string_view> deleted;
    if (!former) deleted.push_back(document->uri);
    shared.documentBuilder->update({}, deleted, writeToken);
  });
  if (failure != nullptr) std::rethrow_exception(failure);
}

}  // namespace

DefaultMcpService::DefaultMcpService(SharedCoreServices& shared,
                                     McpServiceOptions options)
    : sharedServices(shared), serverOptions(std::move(options)) {}

std::unique_ptr<McpServer> DefaultMcpService::createServer() const {
  auto server =
      std::make_unique<McpServer>(serverOptions.name, serverOptions.version);
  server->addInstructions(
      "A cursiv language workspace. Discover with 'languages'; learn a "
      "syntax from the 'grammar' and 'rule' tools. Read state with "
      "'documents', 'text-document-content' and 'symbols'. To write "
      "documents, loop on 'validate' (nothing is saved); 'expected-at' says "
      "what may be written at a position, the valid targets of a "
      "cross-reference included. Positions are 1-based, columns in utf-16 "
      "units; spans are end-exclusive.");
  registerDiagnosticsTool(*server);
  registerValidateTool(*server);
  registerDocumentsTool(*server);
  registerTextDocumentContentTool(*server);
  registerSymbolsTool(*server);
  registerExpectedAtTool(*server);
  registerLanguagesTool(*server);
  registerGrammarTool(*server);
  registerRuleTool(*server);
  return server;
}

void DefaultMcpService::registerLanguagesTool(McpServer& server) const {
  server.registerTool(
      {.name = "languages",
       .title = "Registered Languages",
       .description =
           "Lists every language this workspace serves: its id, the file "
           "extensions and names it claims, and whether the 'grammar' and "
           "'rule' tools serve its grammar.",
       .inputSchema = toolObjectSchema({})},
      [&shared = sharedServices](const JsonValue&,
                                 const CancellationToken& token) {
        std::string out;
        for (const CoreServices* const language :
             shared.serviceRegistry->all()) {
          throwIfCancelled(token);
          const LanguageMetaData& meta = language->languageMetaData;
          out += meta.languageId;
          for (const std::string& extension : meta.fileExtensions) {
            out += ' ';
            out += extension;
          }
          for (const std::string& name : meta.fileNames) {
            out += ' ';
            out += name;
          }
          out += language->grammarSource != nullptr ? "  (grammar served)\n"
                                                    : "  (no grammar served)\n";
        }
        return McpToolResult{out.empty() ? "no language is registered"
                                         : std::move(out)};
      });
}

void DefaultMcpService::registerGrammarTool(McpServer& server) const {
  server.registerTool(
      {.name = "grammar",
       .title = "Grammar Text",
       .description =
           "The whole grammar of one language, as reviewable text. For a "
           "single rule and its dependencies, call 'rule'.",
       .inputSchema = toolObjectSchema({kLanguageId})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        std::string error;
        const GrammarSource* const grammar =
            pick_grammar(shared, arguments, error);
        if (grammar == nullptr) return McpToolResult{std::move(error), true};
        throwIfCancelled(token);
        return McpToolResult{std::string(grammar->grammarText())};
      });
}

void DefaultMcpService::registerRuleTool(McpServer& server) const {
  server.registerTool(
      {.name = "rule",
       .title = "Grammar Rule",
       .description =
           "One grammar rule and every rule it reaches, as text. The "
           "'grammar' tool answers the whole grammar.",
       .inputSchema = toolObjectSchema(
           {{"name", "string", "the rule's name"}, kLanguageId})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const std::string& name = arguments.object().at("name").string();
        std::string error;
        const GrammarSource* const grammar =
            pick_grammar(shared, arguments, error);
        if (grammar == nullptr) return McpToolResult{std::move(error), true};
        std::string closure = grammar->ruleClosure(name, token);
        if (closure.empty()) {
          std::string miss = "no rule named '" + name + "'; the rules are:\n";
          for (const std::string_view rule : grammar->ruleNames()) {
            throwIfCancelled(token);
            miss += rule;
            miss += '\n';
          }
          return McpToolResult{std::move(miss), true};
        }
        return McpToolResult{std::move(closure)};
      });
}

void DefaultMcpService::registerDiagnosticsTool(McpServer& server) const {
  server.registerTool(
      {.name = "get-diagnostics",
       .title = "Get Diagnostics",
       .description =
           "The diagnostics of every document of the workspace, or of one "
           "directory, ordered by file: the first 200.",
       .inputSchema = toolObjectSchema({kDirectory})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const std::string uri = directory_argument(arguments);
        const auto list = [&] {
          std::string out;
          auto documents = documents_in(shared, uri);
          if (documents.empty()) return no_document(uri);
          std::size_t unknown = 0;
          std::erase_if(documents, [&](const auto& document) {
            throwIfCancelled(token);
            if (document->state.load() < DocumentState::Validated) ++unknown;
            return document->diagnostics.empty();
          });
          sort_by_uri(documents, token);
          unsigned spelt = 0;
          std::size_t left = detail::kMaxToolLines;
          std::size_t elided = 0;
          for (const std::shared_ptr<Document>& document : documents) {
            throwIfCancelled(token);
            const std::span<const Diagnostic> all = document->diagnostics;
            const auto listed = all.first(std::min(left, all.size()));
            left -= listed.size();
            elided += all.size() - listed.size();
            if (listed.empty()) continue;
            out += document->uri;
            out += '\n';
            append_diagnostics(out, *document, listed, spelt, token);
          }
          detail::append_elided(out, elided, "diagnostic(s)",
                                documents.size() > 1 ? kDirectory.name : "");
          if (unknown != 0)
            out += std::to_string(unknown) +
                   " document(s) not validated: their diagnostics are "
                   "unknown\n";
          return McpToolResult{out.empty() ? "No diagnostics found."
                                           : std::move(out)};
        };
        return shared.workspaceLock
            ->readAt(DocumentState::Validated, list, token)
            .value_or(detail::never_reached(kWorkspace));
      });
}

void DefaultMcpService::registerValidateTool(McpServer& server) const {
  server.registerTool(
      {.name = "validate",
       .title = "Validate Text",
       .description =
           "Parses a text in place of its document, links it against the rest "
           "of the workspace, runs every validation category and answers the "
           "diagnostics. Nothing is saved: the document keeps its own text. "
           "Pass 'file', the document the text is for, or a 'languageId'.",
       .inputSchema = toolObjectSchema(
           {{"text", "string", "the document text to validate"},
            {"file", "string",
             "absolute path or uri of the document the text is for; "
             "its folder and extension count, and the file may not exist yet",
             false},
            {"languageId", "string", "language of a text that has no 'file'",
             false}})},
      [&shared = sharedServices, turn = std::make_shared<std::timed_mutex>()](
          const JsonValue& arguments, const CancellationToken& token) {
        const TextToValidate input = text_to_validate(arguments, shared);
        // One call at a time: the write of another would cancel this one's.
        std::unique_lock alone(*turn, std::defer_lock);
        while (!alone.try_lock_for(std::chrono::milliseconds(50)))
          throwIfCancelled(token);
        const WorkspaceLock& lock = *shared.workspaceLock;
        std::optional<McpToolResult> result;
        // Each attempt waits for the writes already queued, then finishes what
        // a superseded build left, or else validates the text. A newer write
        // stops it, and the call starts again; it ends on a built workspace.
        while (!result || lock.publishedState() < DocumentState::Validated) {
          shared.workspaceLock->read([] {}, token);
          shared.workspaceLock->write([&](const CancellationToken& writeToken) {
            if (lock.publishedState() < DocumentState::Validated)
              shared.documentBuilder->update({}, {}, writeToken);
            else
              validate_text(shared, input, token, writeToken, result);
          });
        }
        return std::move(*result);
      });
}

void DefaultMcpService::registerSymbolsTool(McpServer& server) const {
  server.registerTool(
      {.name = "symbols",
       .title = "Workspace Symbols",
       .description = "Lists the symbols every document exports, the 200 "
                      "nearest to the query, with their declared type and "
                      "location.",
       .inputSchema = toolObjectSchema(
           {{"query", "string",
             "case-insensitive substring of the name (optional; empty lists "
             "every exported symbol)",
             false}})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const auto query = string_argument(arguments, "query");
        const auto list = [&] {
          std::string out;
          // The nearest name has the query first, then little else.
          detail::Nearest<const AstNodeDescription*> nearest(
              detail::kMaxToolLines);
          std::size_t matches = 0;
          (void)shared.indexManager->visitElements(
              nullptr, {}, [&](const AstNodeDescription& description) {
                throwIfCancelled(token);
                const std::string_view name = description.name;
                const std::size_t at = find_folded(name, query);
                if (at == std::string_view::npos) return true;
                ++matches;
                const std::uint64_t distance =
                    query.empty() ? 0 : (std::uint64_t{at} << 32) + name.size();
                if (nearest.wants(distance))
                  nearest.add(distance, &description);
                return true;
              });
          const std::vector<const AstNodeDescription*> listed = nearest.take();
          for (const AstNodeDescription* const description : listed) {
            throwIfCancelled(token);
            append_name(out, *description);
            if (const std::shared_ptr<Document> owningDocument =
                    shared.documents->getDocument(description->documentId);
                owningDocument != nullptr) {
              out += "  ";
              append_location(out, *owningDocument, description->node,
                              description->symbolId, token);
            }
            out += '\n';
          }
          detail::append_elided(out, matches - listed.size(), "symbol(s)",
                                "query");
          return McpToolResult{out.empty() ? "No symbols found."
                                           : std::move(out)};
        };
        return shared.workspaceLock
            ->readAt(DocumentState::IndexedContent, list, token)
            .value_or(detail::never_reached(kWorkspace));
      });
}

void DefaultMcpService::registerDocumentsTool(McpServer& server) const {
  server.registerTool(
      {.name = "documents",
       .title = "Workspace Documents",
       .description =
           "The documents of the workspace, or of one directory, ordered by "
           "file: the first 200. Each with the number of diagnostics it "
           "carries so far and, when an editor holds it open, the client's "
           "version stamp.",
       .inputSchema = toolObjectSchema({kDirectory})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const std::string uri = directory_argument(arguments);
        const auto list = [&] {
          std::string out;
          auto documents = documents_in(shared, uri);
          sort_by_uri(documents, token);
          const std::size_t listed =
              std::min(documents.size(), detail::kMaxToolLines);
          for (const auto& document : std::span(documents).first(listed)) {
            throwIfCancelled(token);
            out += document->uri;
            if (document->isOpen)
              out += "  open  version " +
                     std::to_string(document->textDocument().version());
            // Those of any other are still being found.
            if (const std::size_t n =
                    document->state.load() < DocumentState::Validated
                        ? 0
                        : document->diagnostics.size();
                n != 0)
              out += "  " + std::to_string(n) + " diagnostic(s)";
            out += '\n';
          }
          detail::append_elided(out, documents.size() - listed, "document(s)",
                                kDirectory.name);
          return out.empty() ? no_document(uri) : McpToolResult{std::move(out)};
        };
        return shared.workspaceLock->readAt(DocumentState::Changed, list, token)
            .value_or(detail::never_reached(kWorkspace));
      });
}

void DefaultMcpService::registerTextDocumentContentTool(
    McpServer& server) const {
  server.registerTool(
      {.name = "text-document-content",
       .title = "Text Document Content",
       .description =
           "The CURRENT text of a document as the workspace holds it -- an "
           "unsaved editor buffer included. The 'documents' tool lists what "
           "is held.",
       .inputSchema = toolObjectSchema({kFile})},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const std::string key =
            toolFileUri(arguments.object().at("file").string());
        return routeDocumentTool(
            shared, key, DocumentState::Parsed,
            [](const Document& document) {
              return std::string(document.textDocument().getText());
            },
            token);
      });
}

namespace {

// Appends what may be written at `offset`: a line for each keyword, or token
// category to name, with the member it fills, then the declarations in scope
// of each cross-reference, member by member.
void append_expected(std::string& out, const Document& document,
                     const CoreServices& language, TextOffset offset,
                     const CancellationToken& token) {
  const Cst& cst = document.parseResult.cst();
  const Parser& parser = *language.parser;
  const Grammar& grammar = parser.getGrammar();
  // Asked as completion asks: in place of the word at the caret, or of the
  // whole name a reference reads there, else at the caret alone.
  std::vector<NextFeature> nexts;
  CstLeaf word = detail::word_at(cst, offset);
  TextRange place{word.begin, word.end};
  if (word) {
    const auto widen = [&](TextOffset begin, TextOffset end) {
      if (begin <= word.begin && word.end <= end) place = {begin, end};
    };
    if (const auto* references = document.parseResult.references.get())
      references->visitIn(
          word.begin, word.end, token,
          [&](TextOffset begin, TextOffset end, const AstNode&, bool) {
            widen(begin, end);
          },
          [&](LinkingErrorKind, TextOffset begin, TextOffset end,
              const ReferenceInfo&) { widen(begin, end); });
    parser.nextFeaturesAt(cst, place.begin, place.end, nexts, token);
    if (nexts.empty() && offset == word.end && offset != word.begin) word = {};
  }
  if (!word && !detail::in_comment(cst, offset))
    parser.nextFeaturesAt(cst, offset, offset, nexts, token);
  // From the word's own node when the caret is in a word, as completion reads;
  // else from the node before the caret.
  AstNode* const container =
      word ? ownerOfLeaf(cst, word.id) : ownerAt(cst, offset);

  std::set<std::string> lines;
  // One list per reference member: every site the position admits is read, and
  // the sites of one member add up their offers, as a completion's do.
  std::vector<std::pair<const PropertyMetaData*, std::string>> members;
  std::set<
      std::tuple<const PropertyMetaData*, std::string_view, const AstTypeTag*>>
      targets;
  std::set<std::tuple<const PropertyMetaData*, const ReferenceFilter*, bool>>
      asked;
  for (const NextFeature& next : nexts) {
    throwIfCancelled(token);
    AstNodePtr entered;
    if (const std::optional<ReferenceInfo> site = detail::reference_at_caret(
            *language.astReflection, document, container, next, entered)) {
      // Two terminals filling one site ask the same scope.
      if (!asked.emplace(next.property, next.narrow, next.entered).second)
        continue;
      auto member = std::ranges::find(
          members, next.property, [](const auto& one) { return one.first; });
      if (member == members.end())
        member = members.insert(member, {next.property, {}});
      (void)language.scopeProvider->visitScopeEntries(
          *site, [&](const AstNodeDescription& entry) {
            throwIfCancelled(token);
            if (!targets.emplace(next.property, entry.name, entry.type).second)
              return true;
            if (targets.size() > detail::kMaxToolLines) return false;
            append_name(member->second += "  ", entry);
            member->second += '\n';
            return true;
          });
      continue;
    }
    std::string tail;
    if (next.property != nullptr)
      tail += "  fills '" + std::string(next.property->name) + '\'';
    if (const std::string_view doc = grammar.terminalDoc(next.feature);
        !doc.empty())
      tail.append("  -- ").append(doc);
    const auto append = [&](std::string line) {
      throwIfCancelled(token);
      line += tail;
      line += '\n';
      if (const auto [row, fresh] = lines.insert(std::move(line)); fresh)
        out += *row;
    };
    if (const auto spellings = grammar.terminalSpellings(next.feature);
        !spellings.empty()) {
      for (const std::string_view spelled : spellings)
        append('\'' + std::string(spelled) + '\'');
    } else if (const auto name = grammar.terminalName(next.feature);
               !name.empty()) {
      append(std::string(name) + " (token)");
    }
  }
  const bool cut = targets.size() > detail::kMaxToolLines;
  for (const auto& [property, names] : members) {
    out +=
        "a reference that fills '" + std::string(property->name) + "', to:\n";
    out += names.empty() && !cut ? "  nothing in scope\n" : names;
  }
  if (cut) out += "... more declarations elided\n";
  if (out.empty())
    out = "nothing may be written at this position";
  else if (word)
    out.insert(0, "in place of '" +
                      std::string(cst.text().substr(place.begin,
                                                    place.end - place.begin)) +
                      "'\n");
}

}  // namespace

void DefaultMcpService::registerExpectedAtTool(McpServer& server) const {
  server.registerTool(
      {.name = "expected-at",
       .title = "Expected At Position",
       .description =
           "What may be written at a position: the keywords, the token "
           "categories to name, the member each one fills, and for a "
           "cross-reference its valid targets, the first 200. A position "
           "ending a word is answered in the word's place, or in that of the "
           "whole name of a reference, and the answer says so first.",
       .inputSchema = toolPositionSchema()},
      [&shared = sharedServices](const JsonValue& arguments,
                                 const CancellationToken& token) {
        const McpToolPosition at = toolPosition(arguments);
        return routeDocumentTool(
            shared, at.uri, DocumentState::Linked,
            [&](const Document& document) {
              std::string out;
              append_expected(
                  out, document, *document.language,
                  document.textDocument().offsetAt(at.position, token), token);
              return out;
            },
            token);
      });
}

}  // namespace cursiv
