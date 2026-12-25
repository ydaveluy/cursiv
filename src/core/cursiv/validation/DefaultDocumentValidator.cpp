#include "cursiv/validation/DefaultDocumentValidator.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/parser/ParserErrorMessageProvider.hpp"
#include "cursiv/references/Linker.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/AstWalk.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/word_scalar.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {
namespace {

// Base number of nodes per task.
constexpr std::size_t kCheckRun = 512;

// The nodes the filter keeps, a parent before what it contains.
template <class Filter>
std::vector<AstNode*> filtered_nodes(const AstReflection& reflection,
                                     AstNode& root, const Filter& filter,
                                     const CancellationToken& token) {
  std::vector<AstNode*> selected;
  const auto select = [&](AstNode& node) {
    throwIfCancelled(token);
    const ValidateSingleNodeOptions options = filter(node);
    if (options.validateNode) selected.push_back(&node);
    return options.validateChildren ? AstWalk::Enter : AstWalk::Prune;
  };
  if (select(root) == AstWalk::Enter)
    visitAllContents(reflection, root, select);
  return selected;
}

// Whether the parse reported a fault; a `bounded` note alone is none.
[[nodiscard]] bool has_parse_fault(const ParseResult& parsed) noexcept {
  return std::ranges::any_of(parsed.diagnostics, [](const ParseDiagnostic& d) {
    return d.kind != DiagnosticKind::Bounded;
  });
}

}  // namespace

std::vector<Diagnostic> DefaultDocumentValidator::validateDocument(
    const Document& document, const CancellationToken& token,
    const ValidationOptions& options) const {
  throwIfCancelled(token);
  std::vector<Diagnostic> diagnostics;
  // The document keeps the room of its last diagnostics.
  diagnostics.reserve(document.diagnostics.capacity());
  const auto categories = options.categories;
  bool stop = false;
  if (detail::runs_category(categories, &kBuiltIn)) {
    processParsingErrors(document, diagnostics, token);
    const auto& parsed = document.parseResult;
    stop =
        options.stopAfterParsingErrors && (!parsed || has_parse_fault(parsed));
    if (!stop) {
      const auto before = diagnostics.size();
      processLinkingErrors(document, diagnostics, token);
      stop = options.stopAfterLinkingErrors && diagnostics.size() > before;
    }
  }
  if (!stop && (categories.empty() ||
                std::ranges::any_of(categories, [](const auto* category) {
                  return category != &kBuiltIn;
                })))
    validateAst(document, diagnostics, options, token);

  // Preserve emission order at equal offsets. Two sorted runs merge directly.
  const auto position = [](const Diagnostic& d) { return d.range.begin; };
  const auto middle = std::ranges::is_sorted_until(diagnostics, {}, position);
  if (middle != diagnostics.end() &&
      std::ranges::is_sorted(middle, diagnostics.end(), {}, position)) {
    std::ranges::inplace_merge(diagnostics, middle, {}, position);
  } else if (middle != diagnostics.end()) {
    std::vector<std::pair<TextOffset, std::size_t>> order;
    order.reserve(diagnostics.size());
    for (std::size_t i = 0; i < diagnostics.size(); ++i)
      order.emplace_back(diagnostics[i].range.begin, i);
    std::ranges::sort(order);
    std::vector<Diagnostic> ordered;
    ordered.reserve(diagnostics.size());
    for (const auto& [at, i] : order)
      ordered.push_back(std::move(diagnostics[i]));
    diagnostics.swap(ordered);
  }
  throwIfCancelled(token);
  return diagnostics;
}

// The tokens a repair needed, as quick fixes: a misspelling's are written over
// its text, any other repair's after the text it covers, which stays as the
// author wrote it.
void DefaultDocumentValidator::attachRepairActions(
    const Document& document, TextRange range,
    const ParseDiagnostic& parseDiagnostic, Diagnostic& diagnostic) const {
  // The repair names its tokens, and the grammar spells them. A deletion names
  // the token it resumed on, already in the text, so it gets no fix.
  if (parseDiagnostic.element == kNoElement ||
      parseDiagnostic.kind == DiagnosticKind::Deleted)
    return;

  constexpr std::size_t kMaxActions = 4;
  const std::vector<std::string_view> spellings = expectedSpellings(
      services.parser->getGrammar(), parseDiagnostic, kMaxActions);

  const std::string_view text = document.textDocument().getText();
  const bool insert = parseDiagnostic.kind != DiagnosticKind::Replaced ||
                      range.begin == range.end;
  const TextRange at = insert ? TextRange{range.end, range.end} : range;
  const std::string_view replaced =
      insert || range.end > text.size()
          ? std::string_view{}
          : text.substr(range.begin, range.end - range.begin);

  const std::string_view before = text.substr(0, at.begin);
  const std::string_view after =
      text.substr(std::min<std::size_t>(at.end, text.size()));
  // Against a word, a keyword would read as part of it.
  const auto glued = [](std::string_view left, std::string_view right) {
    std::size_t len = 0;
    return !left.empty() && !right.empty() &&
           detail::word_scalar(detail::last_scalar(left)) &&
           detail::word_scalar(scalarAt(right.data(), right.size(), len));
  };
  for (const std::string_view spelling : spellings) {
    if (spelling == replaced) continue;
    std::string written(glued(before, spelling) ? " " : "");
    written += spelling;
    if (glued(spelling, after)) written += ' ';
    diagnostic.details.edit().quickFixes.push_back(
        {(insert ? "Insert " : "Replace with ") + quote(spelling), at,
         std::move(written)});
  }
}

// One diagnostic per parse diagnostic, its code from its kind. The range comes
// from the parse diagnostic, so a sentence with no node still has a place.
void DefaultDocumentValidator::processParsingErrors(
    const Document& document, std::vector<Diagnostic>& diagnostics,
    const CancellationToken& token) const {
  const ParseResult& parsed = document.parseResult;
  // A failed parse with no repair would read as a clean document: the parse or
  // build verdict is reported instead.
  if (!parsed && !has_parse_fault(parsed))
    diagnostics.push_back(unrepairedParseError(document));
  // Not gated on the tree: a document too damaged to build one still reports
  // its repairs.
  if (parsed.diagnostics.empty()) return;
  throwIfCancelled(token);
  const std::string_view source = getSource();
  const std::string_view text = document.textDocument().getText();
  const Grammar& grammar = services.parser->getGrammar();
  const ParserErrorMessageProvider& words =
      *services.parserErrorMessageProvider;
  diagnostics.reserve(diagnostics.size() + parsed.diagnostics.size());
  for (const ParseDiagnostic& d : parsed.diagnostics) {
    throwIfCancelled(token);
    std::string_view code = kParseRepaired;
    if (d.kind == DiagnosticKind::ConversionError) code = kConversionError;
    Diagnostic diagnostic;
    diagnostic.range = TextRange{d.begin, d.end};
    diagnostic.severity = d.kind == DiagnosticKind::Bounded
                              ? DiagnosticSeverity::Information
                              : DiagnosticSeverity::Error;
    diagnostic.message = words.buildMessage(grammar, d, text);
    diagnostic.source = source;
    // A quick fix is built from the element the repair expected.
    if (d.isSyntax())
      attachRepairActions(document, diagnostic.range, d, diagnostic);
    setDataCode(diagnostic, code);
    diagnostics.push_back(std::move(diagnostic));
  }
}

// Where the parse stopped, said plainly. Two shapes, and the second is the one
// a reader can act on: an entry rule that matched and left text behind names
// that text, while one that never completed can only name the document.
Diagnostic DefaultDocumentValidator::unrepairedParseError(
    const Document& document) const {
  const std::string_view text = document.textDocument().getText();
  const Cst& cst = document.parseResult.cst();
  const ParserErrorMessageProvider& words =
      *services.parserErrorMessageProvider;
  Diagnostic d;
  d.severity = DiagnosticSeverity::Error;
  d.source = getSource();
  setDataCode(d, kSyntaxError);
  d.range = TextRange{0, static_cast<TextOffset>(text.size())};
  if (document.parseResult.accepted) {
    // The tree stands and no node could be made of it: the repairs left a
    // shape the grammar's classes do not describe.
    d.message = words.buildNoTreeMessage(text);
  } else if (cst.hasEntry() && cst.entryRoot() != kNoNode) {
    d.range.begin = cst[cst.entryRoot()].end;
    d.message = words.buildNotAllInputParsedMessage(text, d.range.begin);
  } else {
    d.message = words.buildUnparsedMessage(text);
  }
  return d;
}

void DefaultDocumentValidator::processLinkingErrors(
    const Document& document, std::vector<Diagnostic>& diagnostics,
    const CancellationToken& token) const {
  const DocumentReferences* const references =
      document.parseResult.references.get();
  if (references == nullptr) return;
  references->visitUnresolved(
      token, [&](LinkingErrorKind why, TextOffset begin, TextOffset end,
                 const ReferenceInfo& site) {
        throwIfCancelled(token);
        if (auto d = linkingDiagnostic(site, why, {begin, end}))
          diagnostics.push_back(*std::move(d));
      });
}

// Every message names the reference text: a linking error that says
// "unresolved reference" and nothing else makes the reader hunt for which one.
std::optional<Diagnostic> DefaultDocumentValidator::linkingDiagnostic(
    const ReferenceInfo& site, LinkingErrorKind why, TextRange range) const {
  Diagnostic d;
  d.range = range;
  d.severity = DiagnosticSeverity::Error;
  d.message = services.linker->buildErrorMessage(site, why);
  d.source = getSource();
  JsonValue::Object payload;
  payload.append(std::string(kDataCode), std::string(kLinkingError));
  payload.append(std::string(kLinkingRefText), std::string(site.referenceText));
  payload.append(std::string(kLinkingContainerType),
                 std::string(site.container->type->name));
  payload.append(std::string(kLinkingProperty),
                 std::string(site.property->name));
  d.details.edit().data.emplace(std::move(payload));
  return d;
}

namespace {
// Report a failed hook through the registry and propagate cancellation.
void run_document_checks(const ValidationRegistry& registry,
                         std::span<const DocumentCheckEntry> entries,
                         std::string_view context, const Document& document,
                         ValidationAcceptor& accept,
                         ValidationCategories categories,
                         const CancellationToken& token) {
  for (const auto& entry : entries) {
    throwIfCancelled(token);
    if (!detail::runs_category(categories, entry.category)) continue;
    try {
      entry.check(document, accept, token);
    } catch (const OperationCancelled&) {
      throw;
    } catch (...) {
      registry.handleException(std::current_exception(), context, accept,
                               nullptr);
    }
  }
}
}  // namespace

void DefaultDocumentValidator::validateAst(
    const Document& document, std::vector<Diagnostic>& diagnostics,
    const ValidationOptions& options, const CancellationToken& token) const {
  const auto collect = [&](Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  ValidationAcceptor accept(collect, document, getSource());

  validateAstBefore(document, accept, options, token);
  if (document.parseResult.value != nullptr)
    validateAstNodes(document, accept, options, token);
  validateAstAfter(document, accept, options, token);
  accept.throwIfDiagnosticLost();
}

std::string_view DefaultDocumentValidator::getSource() const noexcept {
  return services.languageMetaData.languageId;
}

void DefaultDocumentValidator::validateAstBefore(
    const Document& document, ValidationAcceptor& accept,
    const ValidationOptions& options, const CancellationToken& token) const {
  const auto& registry = *services.validationRegistry;
  run_document_checks(registry, registry.checksBefore(),
                      "An error occurred during set-up of the validation",
                      document, accept, options.categories, token);
}

void DefaultDocumentValidator::validateAstNodes(
    const Document& document, ValidationAcceptor& accept,
    const ValidationOptions& options, const CancellationToken& token) const {
  const auto& registry = *services.validationRegistry;
  ValidationCategories categories = options.categories;
  const auto count = registry.checkCount(categories);
  if (count == 0) return;
  if (!categories.empty() && count == registry.checkCount()) categories = {};

  auto& scheduler = *shared.taskScheduler;
  AstNode* const root = document.parseResult.value;
  OwnedNodes nodes = document.parseResult.nodes();
  std::vector<AstNode*> selected;
  if (const auto filter = nodeFilter(options); filter && root) {
    selected = filtered_nodes(*services.astReflection, *root, filter, token);
    nodes = selected;
  }
  const auto workers =
      nodes.size() < 2 * kCheckRun ? 0 : scheduler.workerCount();
  if (workers == 0) {
    registry.runChecks(nodes, accept, categories, token);
    throwIfCancelled(token);
    return;
  }
  // Runs are emitted in order but started from the last: without a filter it
  // holds the root, whose checks can take the longest.
  const auto runSize =
      nodes.size() / kCheckRun < 4 * workers ? kCheckRun / 4 : kCheckRun;
  std::vector<std::vector<Diagnostic>> found(
      TaskScheduler::runCount(nodes.size(), runSize));
  const auto last = found.size() - 1;
  scheduler.parallelFor(
      token, std::views::iota(std::size_t{0}, found.size()),
      [&](std::size_t started) {
        const std::size_t index = last - started;
        const OwnedNodes run = nodes.subspan(
            index * runSize, index == last ? std::dynamic_extent : runSize);
        std::vector<Diagnostic> kept;
        const auto keep = [&kept](Diagnostic&& diagnostic) {
          kept.push_back(std::move(diagnostic));
        };
        ValidationAcceptor local(keep, document, accept.source());
        registry.runChecks(run, local, categories, token);
        local.throwIfDiagnosticLost();
        found[index] = std::move(kept);
      });
  for (auto& run : found)
    for (auto& diagnostic : run) accept.accept(std::move(diagnostic));
}

void DefaultDocumentValidator::validateAstAfter(
    const Document& document, ValidationAcceptor& accept,
    const ValidationOptions& options, const CancellationToken& token) const {
  const auto& registry = *services.validationRegistry;
  run_document_checks(registry, registry.checksAfter(),
                      "An error occurred during tear-down of the validation",
                      document, accept, options.categories, token);
}

}  // namespace cursiv
