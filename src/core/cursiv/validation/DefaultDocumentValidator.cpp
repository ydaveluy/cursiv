#include "cursiv/validation/DefaultDocumentValidator.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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
#include "cursiv/syntax-tree/AstBuildError.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/DefaultCodeActionProtocol.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {
namespace {

// Batch size for long validation walks and for collecting diagnostics.
constexpr std::size_t kCheckRun = 512;

// Nodes sharing a CST record can occur in either order. Collect decisions
// before following parent links, then remember the result for shared paths.
template <class Filter>
std::vector<AstNode*> filtered_nodes(OwnedNodes nodes, AstNode* root,
                                     const Filter& filter,
                                     TaskScheduler& scheduler,
                                     const CancellationToken& token) {
  throwIfCancelled(token);
  const auto first = filter(*root);
  std::vector<ValidateSingleNodeOptions> choices(nodes.size());
  scheduler.parallelFor(
      token, nodes, kCheckRun, [&](OwnedNodes run, std::size_t index) {
        auto out = index * kCheckRun;
        for (const auto* node : run) {
          throwIfCancelled(token);
          choices[out++] = node == root ? first : filter(*node);
        }
      });

  std::vector<AstNode*> selected;
  if (first.validateNode) selected.push_back(root);
  if (!first.validateChildren) return selected;
  std::unordered_map<const AstNode*, bool> pruned;
  for (std::size_t i = 0; i < nodes.size(); ++i)
    if (!choices[i].validateChildren) pruned.emplace(nodes[i], true);

  std::vector<const AstNode*> path;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    throwIfCancelled(token);
    auto* node = nodes[i];
    if (node == root || !choices[i].validateNode) continue;
    if (!pruned.empty()) {
      path.clear();
      bool skip = false;
      for (auto* up = node->parent; up; up = up->parent) {
        if (const auto hit = pruned.find(up); hit != pruned.end()) {
          skip = hit->second;
          break;
        }
        throwIfCancelled(token);
        path.push_back(up);
      }
      for (auto* up : path) pruned.emplace(up, skip);
      if (skip) continue;
    }
    selected.push_back(node);
  }
  return selected;
}

[[nodiscard]] bool parse_failed(const ParseResult& parsed) noexcept {
  return !parsed.accepted || parsed.error != AstBuildError::None;
}

// Whether the parse reported a fault; a `bounded` note alone is none.
[[nodiscard]] bool has_parse_fault(const ParseResult& parsed) noexcept {
  return std::ranges::any_of(parsed.diagnostics, [](const ParseDiagnostic& d) {
    return d.kind != DiagnosticKind::Bounded;
  });
}

}  // namespace

void DefaultDocumentValidator::validateDocument(
    const Document& document, std::vector<Diagnostic>& diagnostics,
    const CancellationToken& token, const ValidationOptions& options) const {
  throwIfCancelled(token);
  const auto categories = options.categories;
  bool stop = false;
  if (detail::runs_category(categories, &kBuiltIn)) {
    processParsingErrors(document, diagnostics, token);
    const auto& parsed = document.parseResult;
    stop = options.stopAfterParsingErrors &&
           (parse_failed(parsed) || has_parse_fault(parsed));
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
}

// The tokens a repair needed, as edit rows the code-action provider turns into
// quick fixes: a misspelling's are written over its text, any other repair's
// after the text it covers, which stays as the author wrote it.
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
  if (spellings.empty()) return;

  const std::string_view text = document.textDocument().getText();
  const bool insert = parseDiagnostic.kind != DiagnosticKind::Replaced ||
                      range.begin == range.end;
  const TextRange at = insert ? TextRange{range.end, range.end} : range;
  const std::string_view replaced =
      insert || range.end > text.size()
          ? std::string_view{}
          : text.substr(range.begin, range.end - range.begin);

  JsonValue::Array rows;
  for (const std::string_view spelling : spellings) {
    if (spelling == replaced) continue;
    rows.push_back(detail::make_action_row(
        (insert ? "Insert '" : "Replace with '") + std::string(spelling) + "'",
        at, std::string(spelling), document.buildRevision));
  }
  if (rows.empty()) return;

  JsonValue::Object payload;
  payload.try_emplace(std::string(detail::kDefaultCodeActionsKey),
                      std::move(rows));
  diagnostic.details.edit().data.emplace(std::move(payload));
}

// One diagnostic per parse diagnostic, its code from its kind. The range comes
// from the parse diagnostic, so a sentence with no node still has a place.
void DefaultDocumentValidator::processParsingErrors(
    const Document& document, std::vector<Diagnostic>& diagnostics,
    const CancellationToken& token) const {
  const ParseResult& parsed = document.parseResult;
  // A failed parse with no repair would read as a clean document: the parse or
  // build verdict is reported instead.
  if (parse_failed(parsed) && !has_parse_fault(parsed))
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

// Every message names the reference text: a linking error that says
// "unresolved reference" and nothing else makes the reader hunt for which one.
void DefaultDocumentValidator::processLinkingErrors(
    const Document& document, std::vector<Diagnostic>& diagnostics,
    const CancellationToken& token) const {
  const DocumentReferences* const references =
      document.parseResult.references.get();
  if (references == nullptr) return;
  const std::string_view source = getSource();
  references->visitUnresolved(
      token, [&](LinkingErrorKind why, TextOffset begin, TextOffset end,
                 const ReferenceInfo& site) {
        // Tested per reference, not only per document: one workspace-sized
        // file is the case a between-documents test never reaches.
        throwIfCancelled(token);
        const std::string_view text = site.referenceText;
        Diagnostic d;
        d.range = TextRange{begin, end};
        d.severity = DiagnosticSeverity::Error;
        d.message = services.linker->createLinkingError(site, why).message;
        d.source = source;
        JsonValue::Object payload;
        payload.try_emplace(std::string(kDataCode), std::string(kLinkingError));
        payload.try_emplace(std::string(kLinkingRefText), std::string(text));
        if (site.container && site.container->type)
          payload.try_emplace(std::string(kLinkingContainerType),
                              std::string(site.container->type->name));
        if (site.property)
          payload.try_emplace(std::string(kLinkingProperty),
                              std::string(site.property->name));
        d.details.edit().data.emplace(std::move(payload));
        diagnostics.push_back(std::move(d));
      });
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
  ValidationAcceptor::Batches batches;
  const auto collect = [&](Diagnostic&& diagnostic) {
    auto* batch = batches.empty() ? &diagnostics : &batches.back();
    if (batch->size() == batch->capacity() && batch->size() >= kCheckRun) {
      batch = &batches.emplace_back();
      batch->reserve(kCheckRun);
    }
    batch->push_back(std::move(diagnostic));
  };
  ValidationAcceptor accept(collect, document, getSource(), &batches);

  validateAstBefore(document, accept, options, token);
  if (document.parseResult.value != nullptr)
    validateAstNodes(document, accept, options, token);
  validateAstAfter(document, accept, options, token);
  accept.throwIfDiagnosticLost();
  if (!batches.empty()) {
    auto total = diagnostics.size();
    for (const auto& run : batches) total += run.size();
    diagnostics.reserve(total);
    for (auto& run : batches)
      std::ranges::move(run, std::back_inserter(diagnostics));
  }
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
  auto* root = document.parseResult.value;
  OwnedNodes nodes = document.parseResult.nodes();
  std::vector<AstNode*> selected;
  if (const auto filter = nodeFilter(options); filter && root) {
    selected = filtered_nodes(nodes, root, filter, scheduler, token);
    nodes = selected;
    root = nullptr;
  } else if (root && !nodes.empty()) {
    // The root runs first. It normally ends the arena, but a wrapper can
    // share its record and an external root need not be in the arena at all.
    if (nodes.back() == root) {
      nodes = nodes.first(nodes.size() - 1);
    } else {
      selected.reserve(nodes.size());
      std::ranges::remove_copy(nodes, std::back_inserter(selected), root);
      nodes = selected;
    }
  }
  const auto checkRun = [&](OwnedNodes run, ValidationAcceptor& target) {
    if (root && run.data() == nodes.data())
      registry.runChecks({&root, 1}, target, categories, token);
    if (!run.empty()) registry.runChecks(run, target, categories, token);
  };
  const auto workers =
      nodes.size() < 2 * kCheckRun ? 0 : scheduler.workerCount();
  if (workers == 0) {
    checkRun(nodes, accept);
    throwIfCancelled(token);
    return;
  }
  // Each worker fills a private vector and publishes it once in run order.
  const auto runSize =
      nodes.size() / kCheckRun < 4 * workers ? kCheckRun / 4 : kCheckRun;
  ValidationAcceptor::Batches found(
      TaskScheduler::runCount(nodes.size(), runSize));
  scheduler.parallelFor(
      token, nodes, runSize, [&](OwnedNodes run, std::size_t index) {
        std::vector<Diagnostic> kept;
        const auto keep = [&kept](Diagnostic&& diagnostic) {
          kept.push_back(std::move(diagnostic));
        };
        ValidationAcceptor local(keep, document, accept.source());
        checkRun(run, local);
        local.throwIfDiagnosticLost();
        found[index] = std::move(kept);
      });
  accept.acceptBatches(std::move(found));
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
