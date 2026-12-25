// The formatter on the workspace language; a test that needs another rule
// installs its own formatter.

#include "cursiv/formatting/AbstractFormatter.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectFormatting.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectedCompletion.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/formatting/FormattingEngine.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/lsp/LspModule.hpp"
#include "workspace/lsp/LspServices.hpp"
#include "workspace/lsp/WorkspaceFormatter.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

struct World {
  ws::WorkspaceLanguage services = ws::create_lsp_services();
  ws::WorkspaceSharedServices& shared = *services.shared;
  int nextUri = 0;

  [[nodiscard]] const cursiv::Formatter& formatter() const {
    return *services.language.formatter;
  }

  // A new URI per text: some tests build the same source twice and need two
  // documents.
  cursiv::Document* built(std::string text) {
    return support::built(shared,
                          "file:///w/d" + std::to_string(nextUri++) + ".ws",
                          std::move(text));
  }
};

// Replaces the workspace formatter with a test formatter, for rules the
// language's own formatter does not use.
template <class FormatterT>
void install(World& world) {
  world.services.language.formatter =
      std::make_unique<const FormatterT>(world.services.language);
}

struct FitFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatFeature(cursiv::FormattingBuilder& builder,
                     const ws::ast::Feature* feature) const override {
    auto formatter = builder.getNodeFormatter(feature);
    formatter.keyword(":").prepend(fit(oneSpace({.priority = 5}), newLine));
    WorkspaceFormatter::formatFeature(builder, feature);
    formatter.keyword(":").append(fit(newLine, oneSpace, noSpace));
  }
};

// Two spaces after `entity`, a blank line between elements and one feature per
// line, all under the same options.
template <cursiv::FormattingActionOptions kOptions>
struct BoundedFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatWorkspace(cursiv::FormattingBuilder& builder,
                       const ws::ast::Workspace* workspace) const override {
    builder.getNodeFormatter(workspace)
        .properties<&ws::ast::Workspace::elements>()
        .slice(1)
        .prepend(newLines(2, kOptions));
  }
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    auto formatter = builder.getNodeFormatter(entity);
    formatter.keyword("entity").append(spaces(2, kOptions));
    const auto open = formatter.keyword("{");
    const auto close = formatter.keyword("}");
    formatBlock(open, close, formatter.interior(open, close), indent(kOptions));
  }
};

struct SurroundFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatFeature(cursiv::FormattingBuilder& builder,
                     const ws::ast::Feature* feature) const override {
    builder.getNodeFormatter(feature).keyword(":").surround(oneSpace);
  }
};

// A blank line and one indent level: tests prepend it to a selection to see
// which node it reaches.
[[nodiscard]] cursiv::FormattingAction blankLineIndented() {
  return {.move = cursiv::FormattingMove{.tabs = 1, .lines = 2}};
}

struct DeclarationOrderFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    WorkspaceFormatter::formatEntity(builder, entity);
    auto formatter = builder.getNodeFormatter(entity);
    formatter.properties<&ws::ast::Entity::features, &ws::ast::Entity::name>()
        .slice(0, 1)
        .prepend(blankLineIndented());
    formatter.keywords("}", "{").slice(0, 1).prepend(newLines(2));
  }
};

struct HeldRecordsFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    WorkspaceFormatter::formatEntity(builder, entity);
    auto formatter = builder.getNodeFormatter(entity);
    const std::vector<const cursiv::AstNode*> features(entity->features.begin(),
                                                       entity->features.end());
    formatter.nodes(features).prepend(blankLineIndented());
    formatter.cst(formatter.keyword("}").nodes()).prepend(newLines(2));
  }
};

// Handed no node, a formatter selects nothing, even between braces a
// formatter with a node found.
struct NodelessFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    WorkspaceFormatter::formatEntity(builder, entity);
    const auto own = builder.getNodeFormatter(entity);
    builder.getNodeFormatter(static_cast<const ws::ast::Entity*>(nullptr))
        .interior(own.keyword("{"), own.keyword("}"))
        .prepend(blankLineIndented());
  }
};

struct SelfTargetingFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    WorkspaceFormatter::formatEntity(builder, entity);
    builder.getNodeFormatter(entity).node(*entity).prepend(newLines(2));
  }
};

// Indents what follows a data type's name, and leaves a block comment as
// written.
struct AppendIndentFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatDataType(cursiv::FormattingBuilder& builder,
                      const ws::ast::DataType* dataType) const override {
    WorkspaceFormatter::formatDataType(builder, dataType);
    builder.getNodeFormatter(dataType)
        .property<&ws::ast::DataType::name>()
        .append(indent);
  }
  void formatMultilineComment(HiddenNodeFormatter&) const override {}
};

struct AppendLevelFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    auto formatter = builder.getNodeFormatter(entity);
    formatter.keyword("entity").append(oneSpace);
    formatter.keyword("{").prepend(oneSpace).append(indent);
    formatter.keyword("}").prepend(newLine);
  }
};

// An `append` on a node that has children: its gap is after the whole subtree.
// No other rule claims it, nor the gaps inside.
struct ContainerAppendFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatWorkspace(cursiv::FormattingBuilder&,
                       const ws::ast::Workspace*) const override {}
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    auto formatter = builder.getNodeFormatter(entity);
    formatter.keyword(":").prepend(noSpace);
    formatter.node(*entity).append(newLines(2));
  }
};

// An `append` on the last token of a node with children.
struct CloseAppendFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatWorkspace(cursiv::FormattingBuilder&,
                       const ws::ast::Workspace*) const override {}
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    builder.getNodeFormatter(entity).keyword("}").append(newLines(2));
  }
};

// Keeps the comments it is asked to shape.
struct RecordingFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  mutable std::vector<std::string> asked;
  void formatMultilineComment(HiddenNodeFormatter& comment) const override {
    asked.emplace_back(comment.text());
  }
};

// Shapes each comment, then runs a rule that has nothing to change.
struct TwoRulesFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatMultilineComment(HiddenNodeFormatter& comment) const override {
    comment.replace("/* shaped */");
    comment.replace("");
  }
};

// An `append` on a node with children: its level starts past them.
struct CompositeAppendFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatWorkspace(cursiv::FormattingBuilder&,
                       const ws::ast::Workspace*) const override {}
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    builder.getNodeFormatter(entity).node(*entity).append(indent);
  }
  void formatFeature(cursiv::FormattingBuilder& builder,
                     const ws::ast::Feature* feature) const override {
    builder.getNodeFormatter(feature).node(*feature).prepend(newLine);
  }
};

// An `append` on a node, and one on a node inside it.
struct NestedAppendFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatWorkspace(cursiv::FormattingBuilder&,
                       const ws::ast::Workspace*) const override {}
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    builder.getNodeFormatter(entity).node(*entity).append(indent);
  }
  void formatFeature(cursiv::FormattingBuilder& builder,
                     const ws::ast::Feature* feature) const override {
    builder.getNodeFormatter(feature).node(*feature).append(indent);
  }
};

struct OnTypeFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  std::vector<cursiv::TextEdit> formatDocumentOnType(
      const cursiv::Document& doc,
      const lsp::DocumentOnTypeFormattingParams& params,
      const cursiv::CancellationToken&) const override {
    CHECK(params.textDocument.uri == doc.uri);
    return {{{params.position, params.position}, params.ch}};
  }
  [[nodiscard]] std::optional<lsp::DocumentOnTypeFormattingOptions>
  formatOnTypeOptions() const noexcept override {
    return lsp::DocumentOnTypeFormattingOptions{.firstTriggerCharacter = "}"};
  }
};

struct ClampedIndexFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    WorkspaceFormatter::formatEntity(builder, entity);
    builder.getNodeFormatter(entity)
        .property<&ws::ast::Entity::features>(7)
        .prepend(blankLineIndented());
  }
};

// Each gap claimed from both sides: `name`'s append and the colon's prepend,
// `entity`'s append and the name's prepend. The rule of higher priority is
// visited first in one pair and last in the other.
struct SidePriorityFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    WorkspaceFormatter::formatEntity(builder, entity);
    auto formatter = builder.getNodeFormatter(entity);
    formatter.keyword("entity").append(spaces(1, {.priority = 5}));
    formatter.property<&ws::ast::Entity::name>().prepend(spaces(3));
  }
  void formatFeature(cursiv::FormattingBuilder& builder,
                     const ws::ast::Feature* feature) const override {
    WorkspaceFormatter::formatFeature(builder, feature);
    builder.getNodeFormatter(feature)
        .property<&ws::ast::Feature::name>()
        .append(spaces(2, {.priority = 5}));
  }
};

// A gap kept from the token after it, at a priority above the space the
// colon before it asks for.
struct KeepPriorityFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatFeature(cursiv::FormattingBuilder& builder,
                     const ws::ast::Feature* feature) const override {
    WorkspaceFormatter::formatFeature(builder, feature);
    builder.getNodeFormatter(feature)
        .property<&ws::ast::Feature::type>()
        .prepend(keep({.priority = 9}));
  }
};

// Indents the features, not what stands between the braces, parts the elements
// with a blank line, and leaves a block comment as written.
struct ElementsFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatWorkspace(cursiv::FormattingBuilder& builder,
                       const ws::ast::Workspace* workspace) const override {
    builder.getNodeFormatter(workspace)
        .properties<&ws::ast::Workspace::elements>()
        .slice(1)
        .prepend(newLines(2));
  }
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    auto formatter = builder.getNodeFormatter(entity);
    formatBlock(formatter.keyword("{"), formatter.keyword("}"),
                formatter.properties<&ws::ast::Entity::features>());
  }
  void formatMultilineComment(HiddenNodeFormatter&) const override {}
};

// Asks for a blank line after all that stands between the braces.
struct SpreadFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    auto formatter = builder.getNodeFormatter(entity);
    formatter.interior(formatter.keyword("{"), formatter.keyword("}"))
        .append(newLines(2));
  }
};

// The indent is on the feature's first token, not on the feature.
struct FirstTokenFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatEntity(cursiv::FormattingBuilder&,
                    const ws::ast::Entity*) const override {}
  void formatFeature(cursiv::FormattingBuilder& builder,
                     const ws::ast::Feature* feature) const override {
    builder.getNodeFormatter(feature)
        .property<&ws::ast::Feature::name>()
        .prepend(indent);
  }
};

struct LeadingSpaceFormatter final : ws::WorkspaceFormatter {
  using WorkspaceFormatter::WorkspaceFormatter;
  void formatWorkspace(cursiv::FormattingBuilder&,
                       const ws::ast::Workspace*) const override {}
  void formatEntity(cursiv::FormattingBuilder& builder,
                    const ws::ast::Entity* entity) const override {
    builder.getNodeFormatter(entity).keyword("entity").prepend(spaces(2));
  }
};

// Two spaces per level, so tests can name the columns they expect.
[[nodiscard]] lsp::FormattingOptions options() {
  lsp::FormattingOptions chosen;
  chosen.tabSize = 2;
  chosen.insertSpaces = true;
  return chosen;
}

template <class W>
[[nodiscard]] std::vector<cursiv::TextEdit> format(
    const W& world, const cursiv::Document& document,
    const lsp::FormattingOptions& chosen = options()) {
  lsp::DocumentFormattingParams params;
  params.options = chosen;
  return world.formatter().formatDocument(document, params, cursiv::kNoCancel);
}

template <class W>
[[nodiscard]] std::vector<cursiv::TextEdit> formatRange(
    const W& world, const cursiv::Document& document, cursiv::Range range) {
  lsp::DocumentRangeFormattingParams params;
  params.options = options();
  params.range = range;
  return world.formatter().formatDocumentRange(document, params,
                                               cursiv::kNoCancel);
}

// `before` formats to `after`, and `after` is already in shape.
void shapes(World& world, const std::string& before, const std::string& after,
            const lsp::FormattingOptions& chosen = options(),
            const std::source_location& at = std::source_location::current()) {
  ct::expectFormatting(world.services.language,
                       {.before = before, .after = after, .options = chosen},
                       at);
  const auto edits = format(world, *world.built(after), chosen);
  ct::expectedFunction(std::to_string(edits.size()), "0",
                       "edits on the shaped text", at);
}

using support::kMessy;

void formatting_twice_is_formatting_once() {
  World world;
  shapes(world, std::string(kMessy),
         "entity Person {\n"
         "  name: String\n"
         "  age: String\n"
         "}\n"
         "datatype String\n");
}

// The workspace language reads its keywords in any case.
void a_keyword_rule_shapes_every_case_of_the_word() {
  World world;
  shapes(world, "ENTITY   Person{}\nDataType     String\n",
         "ENTITY Person {}\nDataType String\n");
}

void a_rule_can_shape_the_gap_before_the_first_token() {
  World world;
  install<LeadingSpaceFormatter>(world);
  shapes(world, "entity Person {}\n", "  entity Person {}\n");
}

// A level past what a count can hold is refused, not wrapped.
void indentation_counts_do_not_wrap() {
  const std::string text = "ab";
  cursiv::Cst cst(text);
  cursiv::CstBuilder builder(cst);
  builder.stream().reserveRecords(3);
  builder.stream().leaf(0, 1, 1);
  builder.stream().leaf(1, 2, 1);
  builder.stream().close(0, 2, 3, 1);
  builder.finish(2, true);
  const cursiv::Document document(
      cursiv::TextDocument::create("file:///w/text.ws", "ws", 1, text));
  using Limits = std::numeric_limits<std::int32_t>;
  for (const auto level : {Limits::max(), Limits::max() / 2 + 1}) {
    cursiv::detail::FormattingActions actions(cst.size(), cursiv::kNoCancel);
    for (const cursiv::NodeId id : {cst.entryRoot(), cursiv::NodeId{1}})
      actions.collect({&id, 1}, cursiv::detail::FormattingMode::Prepend,
                      {.move = cursiv::FormattingMove{.tabs = level}});
    CHECK(support::throws<std::length_error>([&] {
      (void)cursiv::detail::run_formatting(
          document, cst, options(), std::nullopt, actions,
          [](cursiv::HiddenNodeFormatter&) {}, cursiv::kNoCancel);
    }));
  }
}

// A selection keeps the edits whose lines overlap the selected lines; the gap
// closing the last line is kept whole. No edit begins past the selection.
void a_range_format_keeps_the_edits_on_its_lines() {
  World world;
  const cursiv::Document* const messy = world.built(std::string(kMessy));
  const cursiv::Range head{{0, 0}, {0, 16}};
  const std::vector<cursiv::TextEdit> ranged = formatRange(world, *messy, head);
  CHECK(!ranged.empty());
  bool pastTheEnd = false;
  for (const cursiv::TextEdit& edit : ranged) {
    CHECK(edit.range.start.line >= head.start.line);
    CHECK(edit.range.start.line <= head.end.line);
    pastTheEnd = pastTheEnd || edit.range.end.line > head.end.line;
  }
  CHECK(pastTheEnd);
  CHECK(ranged.size() < format(world, *messy).size());
}

void a_range_ending_at_column_zero_excludes_the_next_line() {
  for (const std::string newline : {"\n", "\r\n"}) {
    World world;
    const auto* doc = world.built("datatype     A" + newline +
                                  "entity   B    {  f  :A }" + newline);
    const auto head = formatRange(world, *doc, {{0, 0}, {1, 0}});
    CHECK(!head.empty());
    CHECK(ct::applyEdits(*doc, head) ==
          ct::applyEdits(*doc, formatRange(world, *doc, {{0, 0}, {0, 14}})));
    CHECK(!formatRange(world, *doc, {{1, 0}, {1, 0}}).empty());
    const auto* broken = world.built("datatype     A" + newline + "entity {");
    CHECK(!broken->parseResult.diagnostics.empty());
    CHECK(!formatRange(world, *broken, {{0, 0}, {1, 0}}).empty());
    CHECK(formatRange(world, *broken, {{0, 0}, {1, 1}}).empty());
  }
}

// A selection of several lines: the gap that only reaches its first line stays,
// the gaps within it are formatted -- inside a construction that starts before
// the selection too.
void a_range_format_leaves_what_only_reaches_its_start() {
  World world;
  const cursiv::Document* const messy = world.built(std::string(kMessy));
  CHECK(ct::applyEdits(*messy, formatRange(world, *messy, {{1, 0}, {2, 5}})) ==
        "entity   Person{\n"
        "name: String\n"
        "  age: String\n"
        "}\n"
        "datatype     String\n");
  CHECK(ct::applyEdits(*messy, formatRange(world, *messy, {{2, 0}, {4, 5}})) ==
        "entity   Person{\n"
        "name   :String\n"
        "     age: String\n"
        "}\n"
        "datatype String\n");
}

// The document's own rules apply to any selection, even one that runs past the
// last line of the document's text.
void a_range_format_always_applies_the_root_rules() {
  World world;
  const cursiv::Document* const messy =
      world.built("datatype A\ndatatype B    datatype C\n\n\n");
  CHECK(ct::applyEdits(*messy, formatRange(world, *messy, {{1, 0}, {3, 0}})) ==
        "datatype A\ndatatype B\ndatatype C\n\n\n");
}

// A repaired parse holds text the author did not write, so no edits are
// given.
void a_document_with_a_parse_error_is_not_formatted() {
  World world;
  const cursiv::Document* const broken =
      world.built("entity   Person{\nname   :\n}\n");
  CHECK(!broken->parseResult.diagnostics.empty());
  CHECK(format(world, *broken).empty());
  // The error stands at the end of the text, past the line that is formatted.
  for (const std::string comment : {"// only\n", "/* only */\n"}) {
    const cursiv::Document* const alone = world.built(comment);
    CHECK(!alone->parseResult.diagnostics.empty());
    CHECK(formatRange(world, *alone, {{0, 0}, {0, 3}}).empty());
  }
}

// `fit` carries no options of its own: a candidate's priority does not survive
// the combination, so a later rule of priority zero on the same gap wins.
void a_fit_carries_no_options() {
  World world;
  install<FitFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "  name   : String\n"
         "}\n",
         "entity Person {\n"
         "  name: String\n"
         "}\n");
}

// The order of the candidates does not matter. A gap takes the first one at
// least as wide, or the widest.
void a_fit_keeps_the_shape_already_written() {
  World world;
  install<FitFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "  a:String\n"
         "  b: String\n"
         "  c:   String\n"
         "  d:\n"
         "String\n"
         "  e:\n"
         "\n"
         "\n"
         "String\n"
         "}\n",
         "entity Person {\n"
         "  a:String\n"
         "  b: String\n"
         "  c: String\n"
         "  d:\n"
         "  String\n"
         "  e:\n"
         "  String\n"
         "}\n");
}

// `allowMore` keeps a gap wider than the rule asks, `allowLess` a narrower one;
// the other gaps take the size asked.
void allow_more_keeps_a_wider_gap_and_allow_less_a_narrower_one() {
  const std::string text =
      "datatype A\n"
      "entity B {\n"
      "\n"
      "\n"
      "  c: A\n"
      "}\n"
      "\n"
      "\n"
      "entity    D {}\n";
  World atLeast;
  install<BoundedFormatter<cursiv::FormattingActionOptions{.allowMore = true}>>(
      atLeast);
  shapes(atLeast, text,
         "datatype A\n"
         "\n"
         "entity  B {\n"
         "\n"
         "\n"
         "  c: A\n"
         "}\n"
         "\n"
         "\n"
         "entity    D {}\n");
  World atMost;
  install<BoundedFormatter<cursiv::FormattingActionOptions{.allowLess = true}>>(
      atMost);
  shapes(atMost, text,
         "datatype A\n"
         "entity B {\n"
         "  c: A\n"
         "}\n"
         "\n"
         "entity  D {}\n");
  // No break is none too many: the tokens stay apart on their line.
  shapes(atMost, "datatype A   datatype B entity C { d: A e: B }\n",
         "datatype A   datatype B entity C { d: A e: B\n}\n");
}

void a_surround_shapes_both_sides() {
  World world;
  install<SurroundFormatter>(world);
  shapes(world, "entity Person {\n  name:String\n}\n",
         "entity Person {\n  name : String\n}\n");
}

void a_gap_claimed_from_both_sides_keeps_the_higher_priority() {
  World world;
  install<SidePriorityFormatter>(world);
  shapes(world,
         "entity   Person {\n"
         "  name:String\n"
         "}\n",
         "entity Person {\n"
         "  name  : String\n"
         "}\n");
}

// `keep` claims a gap like any other rule, by priority.
void a_kept_gap_holds_against_the_other_side() {
  World world;
  install<KeepPriorityFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "  name :   String\n"
         "}\n",
         "entity Person {\n"
         "  name:   String\n"
         "}\n");
}

// `properties` and `keywords` list their matches name by name in the order
// the rule gives them, not in document order: the first of `features, name`
// is the first feature, the first of `}`, `{` is the closing brace.
void a_multi_name_selection_keeps_the_order_given() {
  World world;
  install<DeclarationOrderFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "  name: String\n"
         "  age: String\n"
         "}\n",
         "entity Person {\n"
         "\n"
         "  name: String\n"
         "  age: String\n"
         "\n"
         "}\n");
}

// A rule may target AST nodes it holds and CST nodes it already selected,
// without `property` or `keyword`.
void a_rule_targets_the_records_it_holds() {
  World world;
  install<HeldRecordsFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "  name: String\n"
         "  age: String\n"
         "}\n",
         "entity Person {\n"
         "\n"
         "  name: String\n"
         "\n"
         "  age: String\n"
         "\n"
         "}\n");
}

void a_cancelled_rule_stops_selecting_and_applying_actions() {
  World world;
  const auto& document = *world.built("datatype T\nentity E {}\n");
  std::stop_source request;
  cursiv::detail::FormattingActions actions(document.parseResult.cst().size(),
                                            request.get_token());
  const cursiv::FormattingBuilder builder(document, actions);
  const auto formatter = builder.getNodeFormatter(
      static_cast<const ws::ast::Workspace*>(document.parseResult.value));
  auto elements = formatter.properties<&ws::ast::Workspace::elements>();
  CHECK(elements.nodes().size() == 2);
  request.request_stop();
  CHECK(builder.cancelToken().stop_requested());
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)formatter.properties<&ws::ast::Workspace::elements>(); }));
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { elements.prepend(cursiv::FormattingAction{}); }));
}

void a_formatter_without_a_node_selects_nothing() {
  World world;
  install<NodelessFormatter>(world);
  const std::string text = "entity Person {\n  name: String\n}\n";
  shapes(world, text, text);
}

// The root's rule on its elements and an element's rule on itself claim the
// same boundary; the walk visits the root first, so the element's own rule is
// the one that stays.
void a_descendant_rule_wins_over_an_ancestor_rule() {
  World world;
  install<SelfTargetingFormatter>(world);
  shapes(world,
         "datatype String\n"
         "entity Person {}\n",
         "datatype String\n"
         "\n"
         "entity Person {}\n");
}

// An `append` carrying a level reaches the comment that follows the token:
// the comment's margin takes the level, and takes it once.
void an_append_shapes_the_margin_of_the_comment_after_it() {
  World world;
  install<AppendIndentFormatter>(world);
  shapes(world,
         "datatype String\n"
         "// c\n"
         "entity Person {}\n",
         "datatype String\n"
         "  // c\n"
         "entity Person {}\n");
}

void formatting_preserves_ignored_comments() {
  World world;
  install<AppendIndentFormatter>(world);
  constexpr std::string_view kKept = "datatype(*keep*)Text\n";
  CHECK(!world.built(std::string(kKept))->parseRecovered());
  shapes(world, std::string(kKept), std::string(kKept));
  shapes(world, "datatype A\n(*keep*) //note\nentity E {}\n",
         "datatype A\n(*keep*) // note\nentity E {}\n");
  shapes(world, "datatype\u00a0Text\n", "datatype Text\n");
}

void comment_margins_follow_all_text_document_line_breaks() {
  World world;
  install<AppendIndentFormatter>(world);
  for (const std::string newline : {"\n", "\r\n", "\r"}) {
    const std::string prefix = "datatype String" + newline;
    const std::string suffix = newline + "entity Person {}" + newline;
    shapes(world, prefix + "/* c" + newline + " * d" + newline + " */" + suffix,
           prefix + "  /* c" + newline + "   * d" + newline + "   */" + suffix);
  }
}

// A block comment moves as a block over a mixed margin too: every later line
// loses the columns the first one loses, so the inner `*` stays under the
// opening one.
void a_block_comment_keeps_its_alignment_over_a_mixed_margin() {
  World world;
  install<AppendIndentFormatter>(world);
  shapes(world, "datatype String\n\t /* c\n\t  * d\n\t  */\nentity Person {}\n",
         "datatype String\n  /* c\n   * d\n   */\nentity Person {}\n");
}

// A comment's margin is measured and taken off in columns: at a tab size of
// two, "\t " is three, and taking one off does not take the whole tab.
void mixed_comment_margins_reach_their_shape_in_one_pass() {
  lsp::FormattingOptions tabs;
  tabs.tabSize = 4;
  tabs.insertSpaces = false;
  World world;
  for (const auto& [chosen, indent] :
       {std::pair<lsp::FormattingOptions, std::string>{options(), "  "},
        {tabs, "\t"}})
    for (const std::string comment : {"/* one */\n", "// one\n"})
      for (const std::string margin :
           {"\t ", "\t\t", "    \t", "        ", "     "})
        shapes(world, "entity A {\n" + margin + comment + "name:String\n}\n",
               "entity A {\n" + indent + comment + indent + "name: String\n}\n",
               chosen);
}

// An `append` targets the next node, and its level holds until that node's
// parent closes: `{`.append(indent) indents the first feature and the closing
// brace, and leaves the second feature alone.
void an_append_level_stays_while_its_target_is_a_construction() {
  World world;
  install<AppendLevelFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "name: String\n"
         "age: String\n"
         "}\n",
         "entity Person {\n"
         "  name: String\n"
         "age: String\n"
         "  }\n");
}

void a_property_index_clamps_to_the_last_occurrence() {
  World world;
  install<ClampedIndexFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "  name: String\n"
         "  age: String\n"
         "}\n",
         "entity Person {\n"
         "  name: String\n"
         "\n"
         "  age: String\n"
         "}\n");
}

// A keystroke formats the caret's whole line, as a selection would. The
// default formatter names no trigger character, so a language must name one.
void a_format_on_type_stays_on_the_carets_line() {
  World world;
  CHECK(!world.formatter().formatOnTypeOptions().has_value());
  const cursiv::Document* const messy = world.built(std::string(kMessy));
  lsp::DocumentOnTypeFormattingParams params;
  params.options = options();
  params.position = {1, 2};
  params.ch = "a";
  const std::vector<cursiv::TextEdit> typed =
      world.formatter().formatDocumentOnType(*messy, params, cursiv::kNoCancel);
  CHECK(!typed.empty());
  bool pastTheCaret = false;
  bool intoTheLine = false;
  for (const cursiv::TextEdit& edit : typed) {
    CHECK(edit.range.start.line <= 1);
    CHECK(edit.range.end.line >= 1);
    pastTheCaret = pastTheCaret || (edit.range.start.line == 1 &&
                                    edit.range.start.character > 2);
    intoTheLine = intoTheLine || edit.range.start.line < 1;
  }
  CHECK(pastTheCaret);
  CHECK(intoTheLine);
  // The columns of a range do not narrow it: the caret's range and the whole
  // line answer the same edits.
  const auto whole =
      ct::applyEdits(*messy, formatRange(world, *messy, {{1, 0}, {1, 14}}));
  ct::expectFormatting(world.services.language,
                       {.before = "entity   Person{\n"
                                  "na<|>me   :String\n"
                                  "     age:String\n"
                                  "}\n"
                                  "datatype     String\n",
                        .after = whole,
                        .options = options(),
                        .onType = "a"});
  CHECK(ct::applyEdits(*messy, formatRange(world, *messy, {{1, 0}, {1, 2}})) ==
        whole);
  CHECK(typed.size() < format(world, *messy).size());

  install<OnTypeFormatter>(world);
  const auto advertised = world.formatter().formatOnTypeOptions();
  CHECK(advertised.has_value() && advertised->firstTriggerCharacter == "}");
  ct::expectFormatting(
      world.services.language,
      {.before = "entity É {}<|>\n", .after = "entity É {}}\n", .onType = "}"});
  ct::expectFormatting(world.services.language,
                       {.before = "entity É {}^ // <|>\n",
                        .after = "entity É {}} // <|>\n",
                        .onType = "}",
                        .markers = {.indexStart = "^", .indexEnd = {}}});
}

// A conversion error leaves the tree intact: only a syntax error withholds
// formatting, whole or by range.
void a_conversion_error_does_not_withhold_formatting() {
  World world;
  cursiv::Document* const document =
      world.built("entity   Person{ name   :String }\n");
  // The workspace language has no conversion that can fail, so the test adds
  // the diagnostic itself.
  cursiv::ParseDiagnostic failed;
  failed.kind = cursiv::DiagnosticKind::ConversionError;
  failed.begin = 17;
  failed.end = 21;
  document->parseResult.diagnostics.push_back(failed);
  CHECK(!document->parseRecovered());
  CHECK(!format(world, *document).empty());
  CHECK(!formatRange(world, *document, {{0, 0}, {0, 33}}).empty());
}

// A comment is anchored by the newlines around it and re-indented with its
// block; its text is kept, never reprinted from the tree.
void a_multiline_comment_is_reindented() {
  World world;
  shapes(world,
         "entity Person {\n"
         "/* a comment\n"
         "   over two lines */\n"
         "name: String\n"
         "}\n",
         "entity Person {\n"
         "  /*\n"
         "  a comment\n"
         "  over two lines\n"
         "  */\n"
         "  name: String\n"
         "}\n");
}

// A rewritten comment after code on its line has its later lines where the
// comment would start on a line of its own, in one pass.
void a_rewritten_trailing_comment_is_reindented() {
  World world;
  shapes(world,
         "entity Person {\n"
         "      name: String /** a\n"
         "                    * b */\n"
         "}\n",
         "entity Person {\n"
         "  name: String /**\n"
         "   * a\n"
         "   * b\n"
         "   */\n"
         "}\n");
}

void an_empty_replacement_changes_nothing() {
  World world;
  install<TwoRulesFormatter>(world);
  shapes(world, "/* a */\nentity Person {}\n",
         "/* shaped */\nentity Person {}\n");
}

// Blanks right after the opening marker are not a line of the comment.
void a_doc_comment_reaches_its_shape_in_one_pass() {
  World world;
  const std::string entity = "\nentity Person {}\n";
  for (const std::string comment :
       {"/** \n * Text\n */", "/**\t\n *  Text\n */", "/**\n\n * Text */"})
    shapes(world, comment + entity, "/**\n * Text\n */" + entity);
  shapes(world, "/**  Text\n */" + entity, "/**\n * Text\n */" + entity);
}

void a_one_line_comment_keeps_the_stars_it_starts_with() {
  World world;
  const std::string entity = "\nentity Person {}\n";
  for (const auto& [text, shaped] : {std::pair<std::string, std::string>{
                                         "/** **bold** */", "/** **bold** */"},
                                     {"/** * item */", "/** * item */"},
                                     {"/**  *x */", "/** *x */"}})
    shapes(world, text + entity, shaped + entity);
}

// What the author laid out inside a comment stays: only the margin, the line
// prefix and the blanks that end a line are rewritten.
void a_rewritten_comment_keeps_the_layout_of_its_text() {
  World world;
  const std::string entity = "\nentity Person {}\n";
  shapes(world,
         "/** Reads  it.\n"
         "   *\n"
         "   *\n"
         "   *   code \n"
         "   *     more\n"
         "   * @param x  the\n"
         "   *           value */" +
             entity,
         "/**\n"
         " * Reads  it.\n"
         " *\n"
         " *\n"
         " *   code\n"
         " *     more\n"
         " * @param x  the\n"
         " *           value\n"
         " */" +
             entity);
  // A line without the prefix is aligned with the others.
  shapes(world, "/**\n *one\n * two\n     three\n       four\n */" + entity,
         "/**\n * one\n * two\n * three\n *   four\n */" + entity);
  shapes(world, "/* a   b\n     1   2\n       x */" + entity,
         "/*\na   b\n1   2\n  x\n*/" + entity);
  // Margins are compared in columns, a tab reaching the next stop.
  shapes(world, "/*\n\tone\n  two\n \t  three\n*/" + entity,
         "/*\none\ntwo\n  three\n*/" + entity);
  lsp::FormattingOptions wide = options();
  wide.tabSize = 4;
  shapes(world, "/**\n *\tone\n *  two\n */" + entity,
         "/**\n * one\n * two\n */" + entity, wide);
  // The prefix is only stripped from a comment that uses it.
  shapes(world, "/**\n  Items:\n  * one\n  **two** words\n */" + entity,
         "/**\n * Items:\n * * one\n * **two** words\n */" + entity);
  // A prefix written longer is text.
  shapes(world, "/**\n  **one** two\n  three\n */" + entity,
         "/**\n * **one** two\n * three\n */" + entity);
  shapes(world, "/**\n * one\n **two** three\n */" + entity,
         "/**\n * one\n * **two** three\n */" + entity);
}

void a_line_comment_keeps_its_text() {
  World world;
  const std::string entity = "\nentity Person {}\n";
  for (const auto& [text, shaped] :
       {std::pair<std::string, std::string>{"//own", "// own"},
        {"//own  note \t", "// own  note"},
        {"//     name: String", "//     name: String"},
        {"/// Doc", "/// Doc"},
        {"////////", "////////"},
        {"//  ", "//"}})
    shapes(world, text + entity, shaped + entity);
  // One that holds a line break moves as a block.
  shapes(world, "entity Person {\n//own\r  more\nname: String\n}\n",
         "entity Person {\n  //own\r    more\n  name: String\n}\n");
}

// A marker written longer than the language's is a banner.
void a_banner_comment_moves_without_being_rewritten() {
  World world;
  shapes(world,
         "entity Person {\n"
         "/*****\n"
         " * Name\n"
         " *****/\n"
         "name: String\n"
         "    /** Age **/\n"
         "age: String\n"
         "}\n",
         "entity Person {\n"
         "  /*****\n"
         "   * Name\n"
         "   *****/\n"
         "  name: String\n"
         "  /** Age **/\n"
         "  age: String\n"
         "}\n");
}

// The text asked for is the one written, but its later lines are misplaced.
void a_comment_is_aligned_under_a_margin_already_right() {
  World world;
  shapes(world,
         "entity Person {\n"
         "  /**\n"
         " * Name\n"
         " */\n"
         "  name: String\n"
         "}\n",
         "entity Person {\n"
         "  /**\n"
         "   * Name\n"
         "   */\n"
         "  name: String\n"
         "}\n");
}

// A comment that is not rewritten keeps its lines where they are under its
// first one, with margins written as the options ask.
void a_comment_left_as_written_moves_as_a_block() {
  World world;
  install<ElementsFormatter>(world);
  lsp::FormattingOptions chosen = options();
  chosen.tabSize = 4;
  const std::string head = "entity Person {\n";
  const std::string tail = "name: String\n}\n";
  shapes(world, head + "\t/* a\n\t   b\n\n  \n\tc */\n    " + tail,
         head + "    /* a\n       b\n\n\n    c */\n    " + tail, chosen);
  shapes(world, head + "        /* a\n         b\n  c */\n    " + tail,
         head + "    /* a\n     b\nc */\n    " + tail, chosen);
  chosen.insertSpaces = false;
  shapes(world, head + "  /* a\n     b */\n\t" + tail,
         head + "\t/* a\n\t   b */\n\t" + tail, chosen);
}

void a_range_format_moves_a_comment_whole() {
  World world;
  const std::string name = "  name: String\n}\n";
  const cursiv::Document* const source =
      world.built("entity Person {\n/**\n * Name\n */\n" + name);
  for (const std::uint32_t line : {1u, 2u, 3u})
    CHECK(ct::applyEdits(*source,
                         formatRange(world, *source, {{line, 0}, {line, 3}})) ==
          "entity Person {\n  /**\n   * Name\n   */\n" + name);
  // A range past the text moves nothing, even a comment that ends the text.
  const cursiv::Document* const last =
      world.built("datatype A\n    /* a\n b */");
  CHECK(!formatRange(world, *last, {{2, 0}, {2, 1}}).empty());
  CHECK(formatRange(world, *last, {{3, 0}, {3, 1}}).empty());
}

// The gap before the range's first token also belongs to the construction that
// ends there.
void a_range_format_applies_the_rules_of_what_ends_before_it() {
  World level;
  install<AppendIndentFormatter>(level);
  World gap;
  install<ContainerAppendFormatter>(gap);
  World close;
  install<CloseAppendFormatter>(close);
  for (const auto& [world, before, after] :
       {std::tuple<World*, std::string, std::string>{
            &level, "datatype A\n// c\nentity B {}\n",
            "datatype A\n  // c\nentity B {}\n"},
        {&gap, "entity A {}\nentity B {}\n", "entity A {}\n\nentity B {}\n"},
        {&close, "entity A {}\nentity B {}\n",
         "entity A {}\n\nentity B {}\n"}}) {
    const cursiv::Document* const source = world->built(before);
    CHECK(ct::applyEdits(*source, format(*world, *source)) == after);
    CHECK(ct::applyEdits(*source, formatRange(*world, *source,
                                              {{1, 0}, {1, 3}})) == after);
  }
}

// Formatting a line costs what the line holds: no comment is shaped but those
// between the tokens around it, and the line gets the edits it would get.
void a_range_format_leaves_the_rest_of_the_document_unread() {
  World world;
  install<RecordingFormatter>(world);
  const auto& formatter =
      static_cast<const RecordingFormatter&>(world.formatter());
  const auto entity = [](const std::string& name) {
    return "/* " + name + " */\nentity " + name + " {\n/* in " + name +
           " */\nx: String\n}\n";
  };
  const cursiv::Document* const source =
      world.built("/* head */\n" + entity("A") + "package p {\n" + entity("B") +
                  entity("C") + "}\n" + entity("D"));
  // The line of `x` in `C`, two levels deep.
  const auto edits = formatRange(world, *source, {{15, 0}, {15, 3}});
  CHECK(formatter.asked == std::vector<std::string>{"/* in C */"});
  CHECK(edits.size() == 2);
  if (edits.size() != 2) return;
  CHECK(edits[0].newText == "\n    ");
  CHECK(edits[1].newText == "\n  ");
}

// Without a rule of its own, a comment that starts a line is indented like the
// token after it, and one after code stays where it is.
void a_comment_takes_the_level_of_the_next_token() {
  World world;
  install<ElementsFormatter>(world);
  shapes(world,
         "entity Person {\n"
         "// one\n"
         "      /* two */\n"
         "name: String // own\n"
         "// three\n"
         "age: String\n"
         "  // last\n"
         "}\n"
         "  // end\n",
         "entity Person {\n"
         "  // one\n"
         "  /* two */\n"
         "  name: String // own\n"
         "  // three\n"
         "  age: String\n"
         "// last\n"
         "}\n"
         "// end\n");
  install<FirstTokenFormatter>(world);
  shapes(world, "entity Person {\n// one\nname: String\n}\n",
         "entity Person {\n  // one\n  name: String\n}\n");
  // The token's rules count for a selection that ends before it.
  const cursiv::Document* const source =
      world.built("entity Person {\n// one\nname: String\n}\n");
  CHECK(
      ct::applyEdits(*source, formatRange(world, *source, {{1, 0}, {1, 6}})) ==
      "entity Person {\n  // one\n  name: String\n}\n");
}

// Blanks that end the token before a comment are the token's: the comment does
// not start its line, and nothing of the token is rewritten.
void a_comment_after_a_token_that_ends_with_blanks_stays() {
  const std::string text = "ab\n   /* c */d";
  cursiv::Cst cst(text);
  cursiv::CstBuilder builder(cst);
  builder.stream().reserveRecords(4);
  builder.stream().leaf(0, 6, 1);
  builder.stream().hidden(6, 13, 1);
  builder.stream().leaf(13, 14, 1);
  builder.stream().close(0, 14, 4, 1);
  builder.finish(3, true);
  const cursiv::Document document(
      cursiv::TextDocument::create("file:///w/text.ws", "ws", 1, text));
  cursiv::detail::FormattingActions actions(cst.size(), cursiv::kNoCancel);
  CHECK(cursiv::detail::run_formatting(
            document, cst, options(), std::nullopt, actions,
            [](cursiv::HiddenNodeFormatter&) {}, cursiv::kNoCancel)
            .empty());
}

// A declaration may open with an empty record, such as its optional modifiers:
// the comment above it still starts the gap, so no blank line parts the two.
void a_range_format_sees_the_comment_before_an_empty_record() {
  const std::string text = "a\n\n// c\nb\n";
  cursiv::Cst cst(text);
  cursiv::CstBuilder builder(cst);
  auto& stream = builder.stream();
  stream.reserveRecords(6);
  stream.leaf(0, 1, 1);
  stream.hidden(3, 7, 1);
  stream.leaf(8, 8, 1);
  stream.leaf(8, 9, 1);
  stream.close(8, 9, 3, 1);
  stream.close(0, 9, 6, 1);
  builder.finish(5, true);
  const cursiv::Document document(
      cursiv::TextDocument::create("file:///w/text.ws", "ws", 1, text));
  cursiv::detail::FormattingActions actions(cst.size(), cursiv::kNoCancel);
  const cursiv::NodeId declaration = 4;
  actions.collect({&declaration, 1}, cursiv::detail::FormattingMode::Prepend,
                  {.move = cursiv::FormattingMove{.lines = 2}});
  const cursiv::detail::RangeLines line(cst, document.textDocument(),
                                        {{3, 0}, {3, 1}}, cursiv::kNoCancel);
  for (const auto& range :
       {std::optional<cursiv::detail::RangeLines>{}, std::optional{line}})
    CHECK(cursiv::detail::run_formatting(
              document, cst, options(), range, actions,
              [](cursiv::HiddenNodeFormatter&) {}, cursiv::kNoCancel)
              .empty());
}

// The comments after an `append` are aligned with the first of them.
void an_append_shapes_every_comment_after_it() {
  World world;
  install<AppendIndentFormatter>(world);
  shapes(world, "datatype String\n// a\n// b\nentity Person {}\n",
         "datatype String\n  // a\n  // b\nentity Person {}\n");
}

// Each `append` reaches its own comment, one inside the other's source too.
void nested_appends_shape_the_comment_after_each() {
  World world;
  install<NestedAppendFormatter>(world);
  shapes(world, "entity A {\na: String\n// in\n}\n// out\nentity B {}\n",
         "entity A {\na: String\n  // in\n}\n  // out\nentity B {}\n");
}

// A rule that asks for blank lines adds none after a comment that starts its
// line, and still removes those in excess.
void a_comment_stays_with_the_token_after_it() {
  World world;
  install<ElementsFormatter>(world);
  shapes(world,
         "datatype A // own\n"
         "datatype B\n"
         "// c\n"
         "datatype C\n"
         "// d\n"
         "\n\n\n"
         "datatype D\n",
         "datatype A // own\n"
         "\n"
         "datatype B\n"
         "// c\n"
         "datatype C\n"
         "// d\n"
         "\n"
         "datatype D\n");
  shapes(world, "datatype A\n/* b */ /* c */\ndatatype B\n",
         "datatype A\n/* b */ /* c */\ndatatype B\n");
  install<SpreadFormatter>(world);
  shapes(world, "entity Person {\n// one\nname: String\nage: String\n}\n",
         "entity Person {\n// one\nname: String\n\nage: String\n\n}\n");
}

// Line ends follow the document, not the platform: a CRLF file gets CRLF in
// every inserted line break, those of a rewritten comment included.
void a_crlf_document_keeps_its_terminators() {
  World world;
  shapes(world,
         "entity   Person{\r\n"
         "/* a comment\r\n"
         "   over two lines */\r\n"
         "name   :String\r\n"
         "}\r\n",
         "entity Person {\r\n"
         "  /*\r\n"
         "  a comment\r\n"
         "  over two lines\r\n"
         "  */\r\n"
         "  name: String\r\n"
         "}\r\n");
}

// A line comment holding the '\r' of a CRLF ends before it: the comment is
// rewritten without it, the line after it is shaped once, and a shaped file
// answers no edit.
void a_comment_holding_half_a_crlf_ends_its_line() {
  World world;
  shapes(world,
         "entity Person { //own\r\n"
         "//\r\n"
         "// a comment\r\n"
         "  name: String\r\n"
         "}\r\n",
         "entity Person { // own\r\n"
         "  //\r\n"
         "  // a comment\r\n"
         "  name: String\r\n"
         "}\r\n");
}

// The edit of a rule on a container comes after those of its content.
void the_edits_of_a_container_are_in_document_order() {
  World world;
  install<ContainerAppendFormatter>(world);
  shapes(world,
         "entity A { a : String }\n"
         "entity B { b : String }\n",
         "entity A { a: String }\n"
         "\n"
         "entity B { b: String }\n");
  const auto edits = format(
      world,
      *world.built("entity A { a : String }\nentity B { b : String }\n"));
  CHECK(edits.size() == 3);
  CHECK(std::ranges::is_sorted(edits, {}, [](const cursiv::TextEdit& edit) {
    return std::pair(edit.range.start.line, edit.range.start.character);
  }));
}

// The level an `append` sets reaches its target and what follows, not the
// source's own inside.
void an_append_level_starts_past_its_source() {
  World world;
  install<CompositeAppendFormatter>(world);
  shapes(world,
         "entity A { a: String }\n"
         "entity B { b: String }\n",
         "entity A {\n"
         "a: String }\n"
         "  entity B {\n"
         "  b: String }\n");
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_edits_of_a_container_are_in_document_order();
  an_append_level_starts_past_its_source();
  formatting_twice_is_formatting_once();
  a_keyword_rule_shapes_every_case_of_the_word();
  a_rule_can_shape_the_gap_before_the_first_token();
  indentation_counts_do_not_wrap();
  a_range_format_keeps_the_edits_on_its_lines();
  a_range_ending_at_column_zero_excludes_the_next_line();
  a_range_format_leaves_what_only_reaches_its_start();
  a_range_format_always_applies_the_root_rules();
  a_format_on_type_stays_on_the_carets_line();
  a_document_with_a_parse_error_is_not_formatted();
  a_conversion_error_does_not_withhold_formatting();
  a_fit_carries_no_options();
  a_fit_keeps_the_shape_already_written();
  allow_more_keeps_a_wider_gap_and_allow_less_a_narrower_one();
  a_surround_shapes_both_sides();
  a_gap_claimed_from_both_sides_keeps_the_higher_priority();
  a_kept_gap_holds_against_the_other_side();
  a_multi_name_selection_keeps_the_order_given();
  a_rule_targets_the_records_it_holds();
  a_cancelled_rule_stops_selecting_and_applying_actions();
  a_formatter_without_a_node_selects_nothing();
  a_descendant_rule_wins_over_an_ancestor_rule();
  an_append_shapes_the_margin_of_the_comment_after_it();
  formatting_preserves_ignored_comments();
  comment_margins_follow_all_text_document_line_breaks();
  a_block_comment_keeps_its_alignment_over_a_mixed_margin();
  mixed_comment_margins_reach_their_shape_in_one_pass();
  an_append_level_stays_while_its_target_is_a_construction();
  a_property_index_clamps_to_the_last_occurrence();
  a_multiline_comment_is_reindented();
  a_rewritten_trailing_comment_is_reindented();
  an_empty_replacement_changes_nothing();
  a_doc_comment_reaches_its_shape_in_one_pass();
  a_one_line_comment_keeps_the_stars_it_starts_with();
  a_rewritten_comment_keeps_the_layout_of_its_text();
  a_line_comment_keeps_its_text();
  a_banner_comment_moves_without_being_rewritten();
  a_comment_is_aligned_under_a_margin_already_right();
  a_comment_left_as_written_moves_as_a_block();
  a_range_format_moves_a_comment_whole();
  a_range_format_applies_the_rules_of_what_ends_before_it();
  a_range_format_leaves_the_rest_of_the_document_unread();
  a_comment_takes_the_level_of_the_next_token();
  a_comment_after_a_token_that_ends_with_blanks_stays();
  a_range_format_sees_the_comment_before_an_empty_record();
  an_append_shapes_every_comment_after_it();
  nested_appends_shape_the_comment_after_each();
  a_comment_stays_with_the_token_after_it();
  a_crlf_document_keeps_its_terminators();
  a_comment_holding_half_a_crlf_ends_its_line();
  return cursiv::test::report("AbstractFormatter_test");
}
