#include "cursiv/ExpectDiagnosticOptions.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

namespace {

CstNodeView anchorOf(const Document& document,
                     const ExpectDiagnosticOptions& options) {
  const AstNode& node = *options.node;
  if (node.getDocument() != &document) return {};
  if (!options.property) return cstNodeOf(node, &document);
  const auto index = options.propertyIndex.value_or(0);
  if (index == 0)
    return findNodeForProperty(node, *options.property, 0, &document);
  const auto sites = findNodesForProperty(node, *options.property, &document);
  return index < sites.size() ? sites[index] : CstNodeView{};
}

}  // namespace

bool isDiagnosticDataEqual(const JsonValue& lhs, const JsonValue& rhs) {
  std::vector<std::pair<const JsonValue*, const JsonValue*>> pending;
  const JsonValue* held = &lhs;
  const JsonValue* wanted = &rhs;
  for (;;) {
    if (wanted->isObject()) {
      if (!held->isObject()) return false;
      for (const auto& [key, value] : wanted->object()) {
        const auto* at = held->field(key);
        if (!at) return false;
        pending.emplace_back(at, &value);
      }
    } else if (wanted->isArray()) {
      if (!held->isArray() || wanted->array().size() > held->array().size())
        return false;
      for (std::size_t i = wanted->array().size(); i > 0; --i)
        pending.emplace_back(&held->array()[i - 1], &wanted->array()[i - 1]);
    } else if (*held != *wanted) {
      return false;
    }
    if (pending.empty()) return true;
    std::tie(held, wanted) = pending.back();
    pending.pop_back();
  }
}

namespace {

std::vector<Diagnostic> matchingDiagnostics(
    const Document& document, std::span<const Diagnostic> diagnostics,
    const ExpectDiagnosticOptions& options) {
  const TextDocument& text = document.textDocument();
  if (options.property && !options.node)
    throw ExpectationError("a property filter requires a node");
  if (options.propertyIndex.has_value() && !options.property.has_value())
    throw ExpectationError("a property index requires a property");
  if (options.length.has_value() && !options.offset.has_value())
    throw ExpectationError("a diagnostic length requires an offset");
  CstNodeView anchor;
  if (options.node) {
    anchor = anchorOf(document, options);
    if (!anchor)
      throw ExpectationError(
          "cannot find the requested node or property in the document");
  }

  const auto matches = [anchor, &text, &options](const Diagnostic& d) {
    if (anchor &&
        (d.range.begin != anchor.begin() || d.range.end != anchor.end()))
      return false;
    if (options.offset.has_value() && d.range.begin != *options.offset)
      return false;
    if (options.length.has_value() &&
        (d.range.end < d.range.begin ||
         d.range.end - d.range.begin != *options.length))
      return false;
    if (options.range.has_value() &&
        !isRangeEqual(*options.range,
                      text.rangeAt(d.range.begin, d.range.end, kNoCancel)))
      return false;
    if (options.source && d.source != *options.source) return false;
    const auto& details = d.details.read();
    if (options.tags &&
        !std::ranges::is_permutation(details.tags, *options.tags))
      return false;
    if (options.code.has_value() && d.code != options.code) return false;
    if (options.data.has_value() &&
        !(details.data && isDiagnosticDataEqual(*details.data, *options.data)))
      return false;
    if (options.message.has_value() && d.message != *options.message)
      return false;
    if (options.messageMatches && !options.messageMatches(d.message))
      return false;
    if (options.severity.has_value() && d.severity != *options.severity)
      return false;
    return true;
  };
  std::vector<Diagnostic> matched;
  std::ranges::copy_if(diagnostics, std::back_inserter(matched), matches);
  return matched;
}

}  // namespace

std::vector<Diagnostic> filterByOptions(
    const ValidationResult& validationResult,
    const ExpectDiagnosticOptions& options) {
  return matchingDiagnostics(*validationResult.document,
                             validationResult.diagnostics, options);
}

namespace {

void check_issues(const Document& doc, std::span<const Diagnostic> diagnostics,
                  const ExpectDiagnosticOptions& options, bool wantIssue,
                  const std::source_location& at) {
  detail::run_check(at, [&] {
    // Without validation there are no diagnostics to check, not no issue.
    if (doc.state.load() < DocumentState::Validated && !doc.buildFailed)
      throw ExpectationError("a document that is not validated: " + doc.uri);
    const auto matched = matchingDiagnostics(doc, diagnostics, options);
    const std::string wanted =
        wantIssue ? "a matching diagnostic" : "no matching diagnostic";
    std::string found = wanted;
    if (matched.empty() == wantIssue) {
      found = printDiagnostics(wantIssue ? diagnostics : matched);
      if (found.empty()) found = "no diagnostic";
    }
    expectedFunction(found, wanted, "diagnostics of '" + doc.uri + "'", at);
  });
}

}  // namespace

void expectNoIssues(const ValidationResult& result,
                    const ExpectDiagnosticOptions& options,
                    const std::source_location& at) {
  check_issues(*result.document, result.diagnostics, options, false, at);
}
void expectIssue(const ValidationResult& result,
                 const ExpectDiagnosticOptions& options,
                 const std::source_location& at) {
  check_issues(*result.document, result.diagnostics, options, true, at);
}
void expectNoIssues(const Document& doc, const ExpectDiagnosticOptions& options,
                    const std::source_location& at) {
  check_issues(doc, doc.diagnostics, options, false, at);
}
void expectIssue(const Document& doc, const ExpectDiagnosticOptions& options,
                 const std::source_location& at) {
  check_issues(doc, doc.diagnostics, options, true, at);
}

namespace {

void expectContent(const ValidationResult& validationResult,
                   ExpectDiagnosticOptions options, DiagnosticSeverity severity,
                   const std::source_location& at) {
  options.severity = severity;
  expectIssue(validationResult, options, at);
}

// Constructed, never assigned: copy-assigning the `JsonValue` payload walks
// the variant's assignment vtable, which g++ reads as a delete of an object it
// cannot see allocated.
ExpectDiagnosticOptions withFilters(
    const ExpectDiagnosticOptionsWithoutContent& filterOptions) {
  return ExpectDiagnosticOptions{.offset = filterOptions.offset,
                                 .length = filterOptions.length,
                                 .range = filterOptions.range,
                                 .code = filterOptions.code,
                                 .data = filterOptions.data,
                                 .node = filterOptions.node,
                                 .property = filterOptions.property,
                                 .propertyIndex = filterOptions.propertyIndex,
                                 .source = filterOptions.source,
                                 .tags = filterOptions.tags};
}

}  // namespace

void expectError(const ValidationResult& validationResult,
                 std::string_view message,
                 const ExpectDiagnosticOptionsWithoutContent& filterOptions,
                 const std::source_location& at) {
  ExpectDiagnosticOptions options = withFilters(filterOptions);
  options.message = std::string(message);
  expectContent(validationResult, std::move(options), DiagnosticSeverity::Error,
                at);
}

void expectError(const ValidationResult& validationResult,
                 std::function<bool(std::string_view)> messageMatches,
                 const ExpectDiagnosticOptionsWithoutContent& filterOptions,
                 const std::source_location& at) {
  ExpectDiagnosticOptions options = withFilters(filterOptions);
  options.messageMatches = std::move(messageMatches);
  expectContent(validationResult, std::move(options), DiagnosticSeverity::Error,
                at);
}

void expectWarning(const ValidationResult& validationResult,
                   std::string_view message,
                   const ExpectDiagnosticOptionsWithoutContent& filterOptions,
                   const std::source_location& at) {
  ExpectDiagnosticOptions options = withFilters(filterOptions);
  options.message = std::string(message);
  expectContent(validationResult, std::move(options),
                DiagnosticSeverity::Warning, at);
}

void expectWarning(const ValidationResult& validationResult,
                   std::function<bool(std::string_view)> messageMatches,
                   const ExpectDiagnosticOptionsWithoutContent& filterOptions,
                   const std::source_location& at) {
  ExpectDiagnosticOptions options = withFilters(filterOptions);
  options.messageMatches = std::move(messageMatches);
  expectContent(validationResult, std::move(options),
                DiagnosticSeverity::Warning, at);
}

std::string printDiagnostics(std::span<const Diagnostic> diagnostics) {
  std::string out;
  for (const Diagnostic& d : diagnostics) {
    if (!out.empty()) out += '\n';
    out += "offset " + std::to_string(d.range.begin) + ".." +
           std::to_string(d.range.end) + ": " + d.message;
  }
  return out;
}

}  // namespace cursiv::test
