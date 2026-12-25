#include "cursiv/validation/ValidationAcceptor.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/Throws.hpp"

namespace {

struct CountingGrammar final : cursiv::Grammar {
  mutable std::size_t writes = 0;
  mutable std::size_t literals = 0;
  cursiv::CancellationTokenSource* cancelOnFirstWrite = nullptr;

  bool recordWrites(const cursiv::CstNode& node,
                    std::string_view feature) const noexcept override {
    if (++writes == 1 && cancelOnFirstWrite) cancelOnFirstWrite->request_stop();
    return ((feature == "items" || feature == "self") && node.element() < 3) ||
           (feature == "x" && node.element() == 2);
  }
  bool recordFills(const cursiv::CstNode& node,
                   std::string_view feature) const noexcept override {
    return feature == "self" && node.element() == 3;
  }
  std::string_view recordRule(const cursiv::CstNode&) const noexcept override {
    return {};
  }
  std::string_view recordProperty(
      const cursiv::CstNode&) const noexcept override {
    return {};
  }
  std::span<const std::string_view> terminalSpellings(
      std::uint16_t) const noexcept override {
    return {};
  }
  std::string_view terminalName(std::uint16_t) const noexcept override {
    return {};
  }
  std::string_view terminalDoc(std::uint16_t) const noexcept override {
    return {};
  }
  std::string_view spellingDoc(std::string_view) const noexcept override {
    return {};
  }
  bool spellingFolds(std::string_view) const noexcept override { return false; }
  std::string_view recordDoc(const cursiv::CstNode&) const noexcept override {
    return {};
  }
  bool recordIsDataRule(const cursiv::CstNode&) const noexcept override {
    return false;
  }
  bool recordIsLiteral(const cursiv::CstNode&) const noexcept override {
    ++literals;
    return true;
  }
};

std::string repeated_pairs(std::size_t pairs) {
  std::string text(pairs * 2, 'x');
  for (std::size_t i = 1; i < text.size(); i += 2) text[i] = 'y';
  return text;
}

struct Fixture {
  CountingGrammar grammar;
  cursiv::AstNode first;
  cursiv::AstNode second;
  cursiv::AstNode root;
  cursiv::Document document;

  explicit Fixture(std::uint32_t pairs)
      : document(cursiv::TextDocument::create("file:///anchors", "anchors", 0,
                                              repeated_pairs(pairs * 2))) {
    cursiv::Cst cst(document.textDocument().getText());
    cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
    const auto fill = [&](cursiv::AstNode& node, std::uint32_t begin) {
      for (std::uint32_t i = 0; i < pairs * 2; ++i)
        run.leaf(begin + i, begin + i + 1, i % 2 + 1);
      node.cstNodeId = run.records();
      run.close(begin, begin + pairs * 2, pairs * 2 + 1, 3);
      node.parent = &root;
    };
    fill(first, 0);
    fill(second, pairs * 2);
    root.cstNodeId = run.records();
    run.close(0, pairs * 4, root.cstNodeId + 1, 3);
    root.parent = &document;
    cursiv::ParseResult parsed(std::move(cst));
    parsed.value = &root;
    parsed.bindGrammar(grammar);
    document.parseResult = std::move(parsed);
  }
};

void check_span(std::optional<cursiv::TextRange> span, std::uint32_t begin,
                std::uint32_t end) {
  CHECK(span.has_value());
  if (span.has_value()) {
    CHECK(span->begin == begin);
    CHECK(span->end == end);
  }
}

void property_lookup_polls_during_a_long_walk() {
  cursiv::CancellationTokenSource source;
  Fixture fixture(1024);
  fixture.grammar.cancelOnFirstWrite = &source;
  const auto lookup = [&] {
    (void)cursiv::findNodesForProperty(fixture.first, "items",
                                       &fixture.document, source.get_token());
  };
  CHECK(support::throws<cursiv::OperationCancelled>(lookup));
  const auto visited = fixture.grammar.writes;
  CHECK(visited > 1 && visited < fixture.first.cstNodeId);
  CHECK(support::throws<cursiv::OperationCancelled>(lookup));
  CHECK(fixture.grammar.writes == visited);
}

void indexed_anchors_reuse_their_collections() {
  const auto discard = [](cursiv::Diagnostic&&) {};
  for (const std::uint32_t pairs : {128u, 1024u}) {
    Fixture fixture(pairs);
    cursiv::ValidationAcceptor accept(discard, fixture.document, "anchors");
    for (std::uint32_t i = 0; i < pairs; ++i) {
      check_span(accept.propertySpan(fixture.first, "items", i), i, i + 1);
      check_span(accept.keywordSpan(fixture.first, "x", i), i * 2, i * 2 + 1);
    }
    CHECK(fixture.grammar.writes <= pairs * 4);
    CHECK(fixture.grammar.literals <= pairs * 2);
    check_span(accept.propertySpan(fixture.first, "items", pairs * 4),
               pairs * 2 - 1, pairs * 2);
    check_span(accept.keywordSpan(fixture.first, "x", pairs * 4), pairs * 2 - 2,
               pairs * 2 - 1);
  }
}

void cached_anchors_keep_their_name_and_kind() {
  Fixture fixture(8);
  const auto discard = [](cursiv::Diagnostic&&) {};
  cursiv::ValidationAcceptor accept(discard, fixture.document, "anchors");
  std::string name = "items";
  check_span(accept.propertySpan(fixture.first, name, 1), 1, 2);
  const auto calls = fixture.grammar.writes;
  name.assign("other");
  check_span(accept.propertySpan(fixture.first, "items", 2), 2, 3);
  CHECK(fixture.grammar.writes == calls);
  check_span(accept.propertySpan(fixture.first, "x", 1), 3, 4);
  check_span(accept.keywordSpan(fixture.first, "x", 1), 2, 3);
  check_span(accept.propertySpan(fixture.first, "x", 0), 1, 2);
  check_span(accept.keywordSpan(fixture.first, "x", 0), 0, 1);
  check_span(accept.propertySpan(fixture.first, "self", 1), 0, 1);
  check_span(accept.propertySpan(fixture.first, "self", 0), 0, 16);
}

void switching_nodes_and_missing_anchors_preserve_ranges() {
  Fixture fixture(8);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, fixture.document, "anchors");
  check_span(accept.propertySpan(fixture.first, "items", 1), 1, 2);
  check_span(accept.propertySpan(fixture.second, "items", 1), 17, 18);
  check_span(accept.propertySpan(fixture.first, "items", 1), 1, 2);
  CHECK(!accept.propertySpan(fixture.first, "missing", 1).has_value());
  const auto calls = fixture.grammar.writes;
  CHECK(!accept.propertySpan(fixture.first, "missing", 5).has_value());
  CHECK(fixture.grammar.writes == calls);
  CHECK(!accept.keywordSpan(fixture.first, "missing", 5).has_value());
  CHECK(!accept.keywordSpan(fixture.first, "missing", 0).has_value());
  cursiv::AstNode detached;
  CHECK(!accept.propertySpan(detached, "items", 1).has_value());
  CHECK(!accept.keywordSpan(detached, "x", 1).has_value());
  // A missing anchor keeps the range the builder had: the node's own, or the
  // one it was given.
  accept.error(fixture.first, "on the node").keyword("missing");
  accept.error(fixture.first, "chosen").range({3, 4}).keyword("missing");
  accept.error(fixture.first, "chosen").range({3, 4}).keyword("missing", 2);
  CHECK(diagnostics.size() == 3);
  if (diagnostics.size() != 3) return;
  CHECK(diagnostics[0].range.begin == 0 && diagnostics[0].range.end == 16);
  CHECK(diagnostics[1].range.begin == 3 && diagnostics[1].range.end == 4);
  CHECK(diagnostics[2].range.begin == 3 && diagnostics[2].range.end == 4);
}

void related_nodes_use_their_own_documents_cst() {
  Fixture source(2);
  Fixture target(8);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, source.document, "anchors");
  check_span(accept.spanOf(target.second), 16, 32);
  accept.error(source.first, "duplicate")
      .relatedInformation(target.second, "other declaration")
      .relatedInformation(source.second, "same document")
      .relatedInformation(
          {{"file:///a", "first", {2, 3}}, {"file:///b", "second", {4, 5}}});
  CHECK(diagnostics.size() == 1);
  const auto& rows = diagnostics.front().details.read().relatedInformation;
  CHECK(rows.size() == 4);
  CHECK(rows.back().message == "second");
  const auto& related = rows.front();
  CHECK(!related.uri.empty() && related.uri == target.document.uri);
  CHECK(related.range.begin == 16 && related.range.end == 32);
  CHECK(rows[1].uri.empty());
  check_span(accept.propertySpan(target.second, "items", 1), 17, 18);
  check_span(accept.keywordSpan(target.second, "x", 1), 18, 19);
  accept.error(target.second, "foreign name").keyword("x");
  CHECK(diagnostics.back().range.begin == 16 &&
        diagnostics.back().range.end == 17);
}

void anchor_caches_distinguish_documents_with_the_same_node_ids() {
  Fixture source(8);
  Fixture target(8);
  const auto discard = [](cursiv::Diagnostic&&) {};
  cursiv::ValidationAcceptor accept(discard, source.document, "anchors");
  CHECK(source.first.cstNodeId == target.first.cstNodeId);
  check_span(accept.propertySpan(source.first, "items", 1), 1, 2);
  CHECK(target.grammar.writes == 0);
  check_span(accept.propertySpan(target.first, "items", 1), 1, 2);
  CHECK(target.grammar.writes > 0);
}

void moved_builder_keeps_its_owned_message_and_emits_once() {
  Fixture fixture(2);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, fixture.document, "owned");
  const std::string expected(80, 'm');
  {
    auto pending = [&] {
      std::string message = expected;
      return accept.warning(fixture.first, std::move(message));
    }();
    {
      auto moved = std::move(pending);
      moved.range({2, 4}).code("moved");
      CHECK(diagnostics.empty());
    }
    CHECK(diagnostics.size() == 1);
  }
  CHECK(diagnostics.size() == 1);
  if (diagnostics.size() != 1) return;
  CHECK(diagnostics.front().message == expected);
  CHECK(diagnostics.front().severity == cursiv::DiagnosticSeverity::Warning);
  CHECK(diagnostics.front().range.begin == 2);
  CHECK(diagnostics.front().range.end == 4);
  CHECK(diagnostics.front().code == "moved");
  CHECK(diagnostics.front().source == "owned");

  std::string borrowed = expected;
  {
    auto pending = accept.information({1, 2}, borrowed);
    CHECK(borrowed == expected);
    borrowed.clear();
  }
  CHECK(diagnostics.size() == 2 && diagnostics.back().message == expected);

  // A diagnostic that has a source keeps it.
  cursiv::Diagnostic foreign;
  foreign.source = "other";
  accept.accept(std::move(foreign));
  CHECK(diagnostics.back().source == "other");
}

void assigning_an_enriched_builder_emits_each_pending_value_once() {
  Fixture fixture(2);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, fixture.document, "moves");
  const std::string message(80, 'm');
  const std::string description(80, 'd');
  const std::string related(80, 'r');
  const std::string payload(80, 'p');
  {
    auto pending =
        accept.warning(cursiv::TextRange{6, 4}, std::string(message));
    pending.code("enriched", std::string_view(description))
        .tags({cursiv::DiagnosticTag::Unnecessary,
               cursiv::DiagnosticTag::Deprecated})
        .relatedInformation(cursiv::TextRange{1, 3}, related, "file:///related")
        .data(cursiv::JsonValue(payload));
    auto previous = accept.error({1, 2}, {"previous!", 8});
    previous.code("first", description).code(std::int64_t{7});
    previous = std::move(pending);
    CHECK(diagnostics.size() == 1);
    if (diagnostics.size() != 1) return;
    CHECK(diagnostics.front().message == "previous");
    CHECK(diagnostics.front().code == std::int64_t{7});
    CHECK(!diagnostics.front().details.read().codeDescription);
    auto moved = std::move(previous);
    auto& same = moved;
    moved = std::move(same);
    CHECK(diagnostics.size() == 1);
  }
  CHECK(diagnostics.size() == 2);
  if (diagnostics.size() != 2) return;
  const auto& next = diagnostics.back();
  CHECK(next.message == message);
  CHECK(next.severity == cursiv::DiagnosticSeverity::Warning);
  CHECK(next.range.begin == 6 && next.range.end == 6);
  CHECK(next.source == "moves");
  CHECK(next.code == "enriched");
  const auto& details = next.details.read();
  CHECK(details.codeDescription == description);
  const std::vector<cursiv::DiagnosticTag> tags{
      cursiv::DiagnosticTag::Unnecessary, cursiv::DiagnosticTag::Deprecated};
  CHECK(details.tags == tags);
  CHECK(details.relatedInformation.size() == 1);
  if (details.relatedInformation.size() == 1) {
    const auto& other = details.relatedInformation.front();
    CHECK(other.uri == "file:///related");
    CHECK(other.message == related);
    CHECK(other.range.begin == 1 && other.range.end == 3);
  }
  CHECK(details.data && details.data->isString() &&
        details.data->string() == payload);

  auto copy = next;
  copy.details.edit().tags.clear();
  CHECK(details.tags == tags);
  CHECK(copy.details.read().tags.empty());
  copy = next;
  setDataCode(copy, "replacement");
  CHECK(dataCode(copy) == "replacement");
  CHECK(details.data && details.data->isString());
  copy = cursiv::Diagnostic{};
  CHECK(!copy.details.read().data);
  CHECK(copy.details.read().relatedInformation.empty());
}

void throwing_sinks_are_not_retried_after_builder_moves() {
  Fixture fixture(2);
  unsigned emitted = 0;
  const auto fail = [&](cursiv::Diagnostic&&) {
    ++emitted;
    throw std::runtime_error("sink failed");
  };
  cursiv::ValidationAcceptor accept(fail, fixture.document, "throwing");
  {
    auto pending = accept.warning(fixture.first, "new");
    auto previous = accept.error(fixture.first, "previous");
    previous = std::move(pending);
    CHECK(emitted == 1);
  }
  CHECK(emitted == 2);
  CHECK(support::throws<std::logic_error>([&] {
    auto pending = accept.hint(fixture.first, "during unwinding");
    throw std::logic_error("check failed");
  }));
  CHECK(emitted == 3);
}

}  // namespace

int main() {
  property_lookup_polls_during_a_long_walk();
  indexed_anchors_reuse_their_collections();
  cached_anchors_keep_their_name_and_kind();
  switching_nodes_and_missing_anchors_preserve_ranges();
  related_nodes_use_their_own_documents_cst();
  anchor_caches_distinguish_documents_with_the_same_node_ids();
  moved_builder_keeps_its_owned_message_and_emits_once();
  assigning_an_enriched_builder_emits_each_pending_value_once();
  throwing_sinks_are_not_retried_after_builder_moves();
  return cursiv::test::report("ValidationAcceptor_test");
}
