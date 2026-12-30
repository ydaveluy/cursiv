#include "cursiv/completion/DefaultCompletionProvider.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "block/generated/Block/Module.hpp"
#include "caret/generated/Caret/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ExpectedCompletion.hpp"
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/completion/CompletionContext.hpp"
#include "cursiv/engine/completion/Caret.hpp"
#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/Editor.hpp"
#include "support/OffersEveryKeyword.hpp"
#include "support/Throws.hpp"
#include "support/UnicodeEscapeTranslator.hpp"
#include "support/WorkspaceWorld.hpp"
#include "wordslr/generated/Suite/Module.hpp"
#include "wordslr/generated/Suite/Table.hpp"

namespace lsp = cursiv::lsp;

namespace default_completion_provider {

namespace {

using cursiv::test::offers;
using support::offered;
using World = support::LspWorkspace;

// A caret that text touches is offered what may stand in the place of that
// text, up to the next gap.
void a_caret_before_a_word_is_offered_its_place() {
  const World world;
  for (const auto& [text, keyword] :
       {std::pair{"<|>entity E {}", "entity"},
        {"entity E {}\n<|>entity F {}", "entity"},
        {"entity E {}<|>entity F {}", "entity"},
        {"entity E {}\n<|>%9entity F {}", "entity"},
        {"entity E <|>extends F {}", "extends"}})
    CHECK(offers(offered(*world.ws, text), keyword));
}

struct PropertyScope final : cursiv::DefaultScopeProvider {
  using DefaultScopeProvider::DefaultScopeProvider;
  using DefaultScopeProvider::visitScopeEntries;
  mutable bool asked = false;

  bool visitScopeEntries(
      const cursiv::ReferenceInfo& context,
      cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
      const override {
    asked = true;
    CHECK(context.propertyName() == "superType");
    return DefaultScopeProvider::visitScopeEntries(context, visitor);
  }
};

void a_reference_context_names_the_member_being_completed() {
  const World world;
  auto scope = std::make_unique<PropertyScope>(*world.ws);
  const PropertyScope& observed = *scope;
  world.ws->scopeProvider = std::move(scope);
  const lsp::CompletionList list =
      offered(*world.ws, "entity Base {} entity E extends <|>");
  CHECK(offers(list, "Base"));
  CHECK(observed.asked);
}

}  // namespace

void run() {
  a_caret_before_a_word_is_offered_its_place();
  a_reference_context_names_the_member_being_completed();
}

}  // namespace default_completion_provider

namespace completion_provider {

namespace {

namespace ct = cursiv::test;

// The workspace language rather than a bare grammar: its members hold
// references, which completion offers from the scope.
struct World : support::LspWorkspace {
  explicit World(bool everyKeyword = false)
      : WorkspaceWorld([everyKeyword](cursiv::LspServices& language) {
          if (everyKeyword) support::offer_every_keyword(language);
        }) {
    support::take_both_ranges(shared);
  }
};

using cursiv::test::offers;
using support::offered;

[[nodiscard]] const lsp::CompletionItem* find(const lsp::CompletionList& list,
                                              std::string_view label) {
  const auto at = std::ranges::find_if(
      list.items,
      [label](const lsp::CompletionItem& i) { return i.label == label; });
  return at == list.items.end() ? nullptr : &*at;
}

void an_empty_document_offers_what_may_begin_it() {
  const World world;
  const lsp::CompletionList list = offered(*world.ws, "<|>");

  CHECK(offers(list, "datatype"));
  CHECK(offers(list, "entity"));
  CHECK(offers(list, "package"));
}

void a_half_typed_word_is_filtered_not_followed() {
  const World world;
  const lsp::CompletionList list = offered(*world.ws, "ent<|>");

  CHECK(offers(list, "entity"));
  CHECK(!offers(list, "datatype"));
  CHECK(!offers(list, "package"));
}

// Applies each range of the edit offered at the `<|>` and checks the document
// it gives. The insert range stops at the caret, the replace range at the end
// of the word.
void an_applied_edit_leaves_the_word_the_author_meant() {
  const World world;
  const auto check = [&world](const std::string& marked, std::string_view label,
                              std::string_view wantReplace,
                              std::string_view wantInsert) {
    const lsp::CompletionList list = offered(*world.ws, marked);
    const lsp::CompletionItem* const item = find(list, label);
    CHECK(item != nullptr && item->textEdit.has_value());
    if (item == nullptr || !item->textEdit.has_value()) return;
    const auto& edit = std::get<lsp::InsertReplaceEdit>(*item->textEdit);
    const auto document = cursiv::TextDocument::create(
        "file:///w/text.ws", "ws", 1,
        ct::replaceIndices({.text = marked}).output);
    const auto applied = [&](const cursiv::Range& range) {
      const cursiv::TextEdit edits[] = {{range, edit.newText}};
      return cursiv::TextDocument::applyEdits(document, edits);
    };
    CHECK(applied(edit.replace) == wantReplace);
    CHECK(applied(edit.insert) == wantInsert);
  };
  // Nothing follows the caret: both ranges are the word typed.
  check("ent<|>", "entity", "entity", "entity");
  // A keyword around the caret: insert repeats its tail.
  check("ent<|>ity E { }", "entity", "entity E { }", "entityity E { }");
  // A cross-reference candidate.
  check("datatype String\nentity E { f : Str<|>ng }", "String",
        "datatype String\nentity E { f : String }",
        "datatype String\nentity E { f : Stringng }");
  // A word the repair reads together with the keyword below it.
  check("entity E { }\ne<|>n\nentity F { }", "entity",
        "entity E { }\nentity\nentity F { }",
        "entity E { }\nentityn\nentity F { }");
}

void a_word_no_keyword_begins_offers_no_keyword() {
  const World world;
  const lsp::CompletionList list = offered(*world.ws, "zq<|>xw E {}");
  CHECK(!offers(list, "entity"));
  CHECK(!offers(list, "datatype"));
  CHECK(!offers(list, "package"));
}

// A keyword with no letter, such as `{`, is offered only when a language asks,
// as `offer_every_keyword` does.
void a_keyword_with_no_letter_is_left_out() {
  const World world;
  const lsp::CompletionList list = offered(*world.ws, "entity E <|>");
  CHECK(offers(list, "extends"));
  CHECK(!offers(list, "{"));
  const World every(true);
  const lsp::CompletionList all = offered(*every.ws, "entity E <|>");
  CHECK(offers(all, "extends"));
  CHECK(offers(all, "{"));
}

// `pkg` matches `package` as a subsequence from the start of the word.
void a_keyword_is_matched_like_a_name() {
  const World world;
  const lsp::CompletionList list = offered(*world.ws, "pkg<|>");
  CHECK(offers(list, "package"));
  CHECK(!offers(list, "entity"));
  CHECK(!offers(list, "datatype"));
}

void a_keyword_says_what_it_is_and_sorts_after_the_names() {
  const World world;
  {
    const lsp::CompletionList list = offered(*world.ws, "entity E <|>");
    const lsp::CompletionItem* const keyword = find(list, "extends");
    CHECK(keyword != nullptr);
    if (keyword == nullptr) return;
    CHECK(keyword->detail == "Keyword");
    CHECK(keyword->sortText == "1");
  }
  {
    const lsp::CompletionList list =
        offered(*world.ws, "datatype String\nentity E { f : <|>");
    const lsp::CompletionItem* const name = find(list, "String");
    CHECK(name != nullptr);
    if (name == nullptr) return;
    CHECK(name->sortText == "0");
  }
}

// After `entity E`, the name is still being typed: nothing is offered, even
// with every keyword enabled.
void a_word_that_answers_nothing_offers_nothing() {
  const World world(true);
  const lsp::CompletionList list = offered(*world.ws, "entity E<|>");
  CHECK(list.items.empty());
}

// `Feature::type` is a reference: the scope offers the visible declarations,
// not the terminal name `ID`.
void a_reference_offers_the_names_in_scope() {
  const World world;
  const lsp::CompletionList list =
      offered(*world.ws, "datatype String\ndatatype Int\nentity E { f : <|>");
  CHECK(offers(list, "String"));
  CHECK(offers(list, "Int"));
  CHECK(!offers(list, "ID"));
}

// The same caret with `}` after it: completion reads the state before the gap,
// not the one the repair reached.
void a_reference_offers_the_names_in_scope_mid_document() {
  const World world;
  const lsp::CompletionList list = offered(
      *world.ws, "datatype String\ndatatype Int\nentity E {\n  f : <|>\n}\n");
  CHECK(offers(list, "String"));
  CHECK(offers(list, "Int"));
}

// Nothing is offered inside a comment, whatever the grammar allows there.
void a_caret_inside_a_comment_is_offered_nothing() {
  const World world;
  // With a word under the caret and without one.
  lsp::CompletionList list =
      offered(*world.ws, "entity E {}\n/* aa<|>a */\nentity F {}");
  CHECK(list.items.empty());
  list = offered(*world.ws, "entity E {}\n/* --<|>- */\nentity F {}");
  CHECK(list.items.empty());
  // Inside the opening `/*`.
  list = offered(*world.ws, "entity E {}\n/<|>* aaa */\nentity F {}");
  CHECK(list.items.empty());
  list = offered(*world.ws, "entity E {}\n/*<|> aaa */\nentity F {}");
  CHECK(list.items.empty());
  // A line comment.
  list = offered(*world.ws, "entity E {}\n// aa<|>a\nentity F {}");
  CHECK(list.items.empty());
  // An unclosed comment matches no terminal, and the repair skips its text.
  list = offered(*world.ws, "entity E {}\n/* aa<|>a");
  CHECK(list.items.empty());
}

void the_edges_of_a_comment_still_answer() {
  const World world;
  lsp::CompletionList list =
      offered(*world.ws, "entity E {}\n/* aaa */<|>\nentity F {}");
  CHECK(!list.items.empty());
  list = offered(*world.ws, "entity E {}\n<|>/* aaa */\nentity F {}");
  CHECK(!list.items.empty());
}

// The repair reads `e` and the keyword below it as one misspelt `entity`.
void a_word_typed_above_a_construct_is_completed() {
  const World world;
  for (const char* marked :
       {"entity E { }\ne<|>\nentity F { }", "entity E { }\nen<|>\nentity F { }",
        "package p {\n  e<|>\n  entity F { }\n}"})
    CHECK(offers(offered(*world.ws, marked), "entity"));
}

void a_candidate_carries_its_documentation() {
  const World world;
  const lsp::CompletionList list = offered(
      *world.ws,
      "/** The string. */\ndatatype String\ndatatype Int\nentity E { f : <|>");
  const lsp::CompletionItem* const documented = find(list, "String");
  CHECK(documented != nullptr && documented->documentation.has_value());
  if (documented == nullptr || !documented->documentation.has_value()) return;
  const auto* const markup =
      std::get_if<lsp::MarkupContent>(&*documented->documentation);
  CHECK(markup != nullptr && markup->value == "The string.");
  const lsp::CompletionItem* const bare = find(list, "Int");
  CHECK(bare != nullptr && !bare->documentation.has_value());
}

void a_terminal_is_never_offered_by_name() {
  const World world;
  CHECK(!offers(offered(*world.ws, "entity <|>"), "ID"));
}

void a_reference_is_filtered_by_what_is_typed() {
  const World world;
  const lsp::CompletionList list =
      offered(*world.ws, "datatype String\ndatatype Int\nentity E { f : St<|>");
  CHECK(offers(list, "String"));
  CHECK(!offers(list, "Int"));
}

// The grammar reaches `datatype` by two paths, inside a package and outside
// one.
void the_same_answer_is_offered_once() {
  const World world;
  const lsp::CompletionList list = offered(*world.ws, "<|>");

  for (const lsp::CompletionItem& item : list.items) {
    const auto same = std::ranges::count_if(
        list.items, [&](const lsp::CompletionItem& other) {
          return other.label == item.label;
        });
    CHECK(same == 1);
  }
}

void two_homonyms_of_different_types_stay_two_offers() {
  const World world;
  const lsp::CompletionList list = offered(
      *world.ws, "datatype String\nentity String { }\nentity E { f : <|>");
  std::vector<std::string> details;
  for (const lsp::CompletionItem& item : list.items)
    if (item.label == "String" && item.detail.has_value())
      details.push_back(*item.detail);
  std::ranges::sort(details);
  CHECK(details.size() == 2);
  CHECK(details == std::vector<std::string>{"DataType", "Entity"});
}

void a_broken_document_still_answers() {
  const World world(true);
  const lsp::CompletionList list =
      offered(*world.ws, "entity E { f : String\nentity <|>");
  CHECK(!list.items.empty());
}

void a_cancelled_request_gives_up() {
  const World world;
  const std::shared_ptr<cursiv::Document> document =
      ct::parseDocument(*world.ws, "datatype String\nentity E { f : ");
  std::stop_source source;
  source.request_stop();

  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.ws->completionProvider->getCompletion(
        *document, lsp::CompletionParams{}, source.get_token());
  }));
}

}  // namespace

void run() {
  an_empty_document_offers_what_may_begin_it();
  a_half_typed_word_is_filtered_not_followed();
  an_applied_edit_leaves_the_word_the_author_meant();
  a_word_no_keyword_begins_offers_no_keyword();
  a_keyword_with_no_letter_is_left_out();
  a_keyword_is_matched_like_a_name();
  a_keyword_says_what_it_is_and_sorts_after_the_names();
  a_word_that_answers_nothing_offers_nothing();
  a_terminal_is_never_offered_by_name();
  a_reference_offers_the_names_in_scope();
  a_reference_offers_the_names_in_scope_mid_document();
  a_caret_inside_a_comment_is_offered_nothing();
  the_edges_of_a_comment_still_answer();
  a_word_typed_above_a_construct_is_completed();
  a_candidate_carries_its_documentation();
  a_reference_is_filtered_by_what_is_typed();
  the_same_answer_is_offered_once();
  two_homonyms_of_different_types_stay_two_offers();
  a_broken_document_still_answers();
  a_cancelled_request_gives_up();
}

}  // namespace completion_provider

// A repair near the caret must not empty or widen what completion offers.
namespace caret_repaired {

namespace g = tcaret::generated::Caret;

namespace {

struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* lang = &support::add_language<cursiv::LspServices>(
      shared, {"caret", {".caret"}, {}}, g::createParser(),
      g::createAstReflection());
};

// The repair skips `emd`, so the leaf before the caret names the wrong lexer
// mode; reading the caret in that mode would reject every candidate.
void a_repair_behind_the_caret_does_not_silence_it(const World& world) {
  for (const char* marked : {"fn f() { emd; }<|>", "fn f() { end; }<|>",
                             "fn f() { emd; } <|>", "fn f() { emd; }<|> "}) {
    CHECK(cursiv::test::offers(support::offered(*world.lang, marked), "fn"));
  }
}

// A misspelt keyword first reads as the name of a call. Once repaired,
// the caret must offer the two operators of EitherR.
void a_repaired_keyword_keeps_its_continuations() {
  const auto parser = g::createParser();
  for (std::string_view text :
       {"fn f() { either x + }", "fn f() { eithxr x + }"}) {
    const auto r = parser->parse(text, cursiv::kNoCancel);
    if (text.find("eithxr") != text.npos)
      CHECK(r.diagnostics.size() == 1 &&
            r.diagnostics.front().kind == cursiv::DiagnosticKind::Replaced &&
            r.diagnostics.front().begin == text.find("eithxr"));
    const auto at = static_cast<cursiv::TextOffset>(text.find('+'));
    std::vector<cursiv::NextFeature> next;
    parser->nextFeaturesAt(r.cst(), at, at, next, cursiv::kNoCancel);
    std::vector<std::string_view> words;
    for (const auto& f : next)
      for (auto word : parser->getGrammar().terminalSpellings(f.feature))
        words.push_back(word);
    std::ranges::sort(words);
    CHECK(words.size() == 2 && words[0] == "+" && words[1] == "-");
  }
}

// An unexpected name is dropped whole: a keyword inside it is no token.
void an_unexpected_name_is_not_cut_at_a_keyword() {
  const std::string_view text = "fn a() { } ) fnfn fn b() { }";
  const auto r = g::createParser()->parse(text, cursiv::kNoCancel);
  CHECK(r.diagnostics.size() == 1 && r.diagnostics.front().begin == 11 &&
        r.diagnostics.front().end == 17);
}

// A keyword typed whole is still the word under way: nothing follows it yet.
void a_whole_keyword_at_the_caret_offers_nothing_after_it() {
  const auto parser = g::createParser();
  const auto r = parser->parse("fn", cursiv::kNoCancel);
  std::vector<cursiv::NextFeature> next;
  parser->nextFeaturesAt(r.cst(), 2, 2, next, cursiv::kNoCancel);
  CHECK(next.empty());
}

// After `@~`, `DeclR` and `UseR` are both still possible. A repair nearby may
// drop one of them, never add another feature.
void a_repair_beside_a_two_token_cell_offers_nothing_new() {
  const std::unique_ptr<cursiv::Parser> engine = g::createParser();
  const auto after_tilde = [&engine](const std::string& text) {
    const cursiv::ParseResult r = engine->parse(text, cursiv::kNoCancel);
    const auto at = static_cast<cursiv::TextOffset>(text.find('~') + 1);
    std::vector<cursiv::NextFeature> out;
    engine->nextFeaturesAt(r.cst(), at, at, out, cursiv::kNoCancel);
    std::vector<cursiv::ElementId> ids;
    for (const cursiv::NextFeature& f : out) ids.push_back(f.feature);
    std::ranges::sort(ids);
    return ids;
  };
  const std::vector<cursiv::ElementId> clean =
      after_tilde("fn f() { end; @~!; }");
  CHECK(clean.size() == 2);
  for (const char* broken :
       {"fn f() { emd; @~!; }", "fn f() { emd; @~?; }", "fn f() { end; @~!, }",
        "fn f() { end; @~; }", "fn f() { @~!; "}) {
    const std::vector<cursiv::ElementId> got = after_tilde(broken);
    if (!std::ranges::includes(clean, got)) {
      std::printf(
          "FAIL %s: the caret offers a feature the clean reading"
          " does not\n",
          broken);
      ++cursiv::test::failures;
    }
  }
}

// Replaying an unwind copies an ancestor frame; at these sizes the copy grows
// the frame arena, and walking that ancestor's parents must still offer `fn`.
void an_unwind_keeps_its_parents_when_the_arena_grows(const World& world) {
  for (unsigned count = 0; count < 8; ++count) {
    std::string text = "fn f() { ";
    for (unsigned i = 0; i < count; ++i) text += "end; ";
    text += "alpha }<|> fn g() { end; }";
    CHECK(cursiv::test::offers(support::offered(*world.lang, text), "fn"));
  }
}

// A keyword typed with an escape is matched by the text the parser read.
void an_escaped_prefix_matches_the_decoded_keyword() {
  struct Translated : support::World<cursiv::SharedLspServices> {
    cursiv::LspServices* lang = nullptr;
  } world;
  world.lang = &support::add_language<cursiv::LspServices>(
      world.shared, {"caret", {".caret"}, {}}, g::createParser(),
      g::createAstReflection(), [](cursiv::LspServices& services) {
        services.sourceTranslator =
            std::make_unique<support::UnicodeEscapeTranslator>();
      });
  CHECK(
      cursiv::test::offers(support::offered(*world.lang, "f\\u006e<|>"), "fn"));
}

}  // namespace

void run() {
  const World world;
  an_escaped_prefix_matches_the_decoded_keyword();
  a_repair_behind_the_caret_does_not_silence_it(world);
  an_unexpected_name_is_not_cut_at_a_keyword();
  a_whole_keyword_at_the_caret_offers_nothing_after_it();
  a_repaired_keyword_keeps_its_continuations();
  a_repair_beside_a_two_token_cell_offers_nothing_new();
  an_unwind_keeps_its_parents_when_the_arena_grows(world);
}

}  // namespace caret_repaired

// In `CaretLane.cpp`.
namespace caret_lane {

void run();

}  // namespace caret_lane

// A word may span lines, while the protocol keeps both ranges of a completion
// edit on one line: each stops at the caret's line.
namespace multiline_word {

namespace g = tblock::generated::Block;

namespace {

struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* lang = &support::add_language<cursiv::LspServices>(
      shared, {"block", {".block"}, {}}, g::createParser(),
      g::createAstReflection());

  World() { support::take_both_ranges(shared); }
};

// The ranges offered for `entity` at the marked caret, as
// `{insert start, insert end, replace start, replace end}`, line and column
// each.
[[nodiscard]] std::vector<std::uint32_t> ranges_of_entity(const World& world,
                                                          std::string text) {
  const auto list = support::offered(*world.lang, std::move(text));
  const auto item =
      std::ranges::find(list.items, "entity", &lsp::CompletionItem::label);
  if (item == list.items.end() || !item->textEdit) return {};
  const auto& edit = std::get<lsp::InsertReplaceEdit>(*item->textEdit);
  return {edit.insert.start.line,  edit.insert.start.character,
          edit.insert.end.line,    edit.insert.end.character,
          edit.replace.start.line, edit.replace.start.character,
          edit.replace.end.line,   edit.replace.end.character};
}

// `begin\nend` is one token: the ranges cover only the caret's line of it. At
// its start, nothing is replaced.
void a_word_spanning_lines_is_replaced_on_the_carets_line() {
  const World world;
  CHECK(ranges_of_entity(world, "<|>begin\nend") ==
        std::vector<std::uint32_t>{0, 0, 0, 0, 0, 0, 0, 0});
  CHECK(ranges_of_entity(world, "begin\nen<|>d") ==
        std::vector<std::uint32_t>{1, 0, 1, 2, 1, 0, 1, 3});
}

void a_word_on_one_line_keeps_its_ranges() {
  const World world;
  CHECK(ranges_of_entity(world, "en<|>tity") ==
        std::vector<std::uint32_t>{0, 0, 0, 2, 0, 0, 0, 6});
}

}  // namespace

void run() {
  a_word_spanning_lines_is_replaced_on_the_carets_line();
  a_word_on_one_line_keeps_its_ranges();
}

}  // namespace multiline_word

namespace word_terminals {

namespace g = twords::generated::Suite;

namespace {

// Overrides each hook as a language would: a value the grammar cannot name, a
// candidate filtered out, a name made for one visit, an item detail, and every
// way of reading the caret tried.
struct Hooked final : cursiv::DefaultCompletionProvider {
  using DefaultCompletionProvider::DefaultCompletionProvider;
  void completionFor(const cursiv::CompletionContext& context,
                     const cursiv::NextFeature& next,
                     cursiv::CompletionAcceptor accept) const override {
    if (next.propertyName() == "size" && context.node() != nullptr) {
      cursiv::CompletionValueItem item;
      item.label = "huge";
      (void)accept(context, std::move(item));
      return;
    }
    DefaultCompletionProvider::completionFor(context, next, accept);
  }
  void visitReferenceCandidates(
      const cursiv::ReferenceInfo& reference,
      const cursiv::CompletionContext& context,
      cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
      const override {
    std::string name;
    DefaultCompletionProvider::visitReferenceCandidates(
        reference, context, [&](cursiv::AstNodeDescription candidate) {
          if (candidate.name == "Z") return true;
          name = candidate.name;
          candidate.name = name;
          return visitor(candidate);
        });
  }
  cursiv::CompletionValueItem createReferenceCompletionItem(
      const cursiv::AstNodeDescription& candidate,
      const cursiv::ReferenceInfo& reference,
      const cursiv::CompletionContext& context) const override {
    cursiv::CompletionValueItem item =
        DefaultCompletionProvider::createReferenceCompletionItem(
            candidate, reference, context);
    item.detail = "target";
    return item;
  }
  bool continueCompletion(
      const std::vector<lsp::CompletionItem>&) const override {
    return true;
  }
};

// Records what the hooks see: the node of each keyword, the span of each
// context, and the reference's container.
struct SeesNode final : cursiv::DefaultCompletionProvider {
  using DefaultCompletionProvider::DefaultCompletionProvider;
  mutable std::vector<std::string> nodes;
  mutable std::vector<std::pair<unsigned, unsigned>> spans;
  mutable std::string container;
  void buildContexts(const cursiv::Document& document,
                     const lsp::CompletionParams& params,
                     const cursiv::CancellationToken& cancelToken,
                     cursiv::FunctionRef<bool(const cursiv::CompletionContext&)>
                         visit) const override {
    DefaultCompletionProvider::buildContexts(
        document, params, cancelToken,
        [&](const cursiv::CompletionContext& context) {
          spans.emplace_back(context.tokenOffset, context.tokenEndOffset);
          return visit(context);
        });
  }
  void visitReferenceCandidates(
      const cursiv::ReferenceInfo& reference,
      const cursiv::CompletionContext& context,
      cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
      const override {
    const cursiv::AstNode* const node = reference.container;
    container = std::string(node->type->name);
    container += node->cstNodeId == cursiv::kNoNode ? "+new" : "+read";
    if (node->parent != nullptr) {
      container += " in ";
      container += node->parent->type->name;
    }
    DefaultCompletionProvider::visitReferenceCandidates(reference, context,
                                                        visitor);
  }
  bool filterKeyword(const cursiv::CompletionContext& context,
                     std::string_view) const override {
    const cursiv::AstNode* const node = context.node();
    nodes.emplace_back(node != nullptr ? std::string(node->type->name)
                                       : "none");
    return true;
  }
};

struct World : support::World<cursiv::SharedLspServices> {
  const cursiv::LspServices* lr = &support::add_language<cursiv::LspServices>(
      shared, {"words-lr", {".wlr"}, {}}, g::createParser(),
      g::createAstReflection());
  const cursiv::LspServices* hooked =
      &support::add_language<cursiv::LspServices>(
          shared, {"words-hooked", {".whk"}, {}}, g::createParser(),
          g::createAstReflection(), [](cursiv::LspServices& language) {
            language.completionProvider = std::make_unique<Hooked>(language);
          });
  const SeesNode* sees = nullptr;
  const cursiv::LspServices* seeing =
      &support::add_language<cursiv::LspServices>(
          shared, {"words-seeing", {".wse"}, {}}, g::createParser(),
          g::createAstReflection(), [this](cursiv::LspServices& language) {
            auto provider = std::make_unique<SeesNode>(language);
            sees = provider.get();
            language.completionProvider = std::move(provider);
          });
};

// Each item as an editor reads it -- what it shows, how it sorts, what it
// writes and where -- in label order.
std::vector<std::string> items_at(const cursiv::LspServices& language,
                                  std::string text) {
  std::vector<std::string> out;
  const auto list = support::offered(language, std::move(text));
  for (const lsp::CompletionItem& item : list.items) {
    std::string shown = item.label;
    shown += '|' +
             std::to_string(item.kind ? static_cast<unsigned>(*item.kind) : 0u);
    shown += '|' + item.detail.value_or("");
    shown += '|' + item.sortText.value_or("");
    shown += item.documentation ? "|doc" : "|";
    if (item.textEdit)
      if (const auto* edit = std::get_if<cursiv::TextEdit>(&*item.textEdit))
        shown += '|' + edit->newText + '@' +
                 std::to_string(edit->range.start.line) + ':' +
                 std::to_string(edit->range.start.character) + '-' +
                 std::to_string(edit->range.end.line) + ':' +
                 std::to_string(edit->range.end.character);
    out.push_back(std::move(shown));
  }
  std::ranges::sort(out);
  return out;
}

using Labels = std::vector<std::string>;

Labels labels_at(const cursiv::LspServices& language, std::string text) {
  Labels out = items_at(language, std::move(text));
  for (std::string& item : out) item.resize(item.find('|'));
  std::ranges::sort(out);
  return out;
}

// Opening the rule that writes a reference, a scope sees a new node of its
// class under the node at the caret, even one of that class. Past a token of
// the rule, it sees the node read.
void a_scope_sees_the_node_of_the_rule_entered() {
  const World world;
  const auto container_at = [&](std::string text) {
    world.sees->container.clear();
    (void)items_at(*world.seeing, std::move(text));
    return world.sees->container;
  };
  CHECK(container_at("new:\n<|>") == "Item+new in Items");
  CHECK(container_at("new:\na; <|>") == "Item+new in Item");
  CHECK(container_at("cap:\nz: <|>") == "Item+read in Items");
}

// Word alternatives offer matching spellings at a value, including converted
// branches. Names and comments keep their own completions.
void a_data_rule_offers_its_words_and_a_terminal_none() {
  const World world;
  for (const std::string form : {"rule:\n", "branch:\n"}) {
    CHECK(labels_at(*world.lr, form + "a <|>") == (Labels{"FALSE", "TRUE"}));
    CHECK(labels_at(*world.lr, form + "a t<|>") == Labels{"TRUE"});
    CHECK(labels_at(*world.lr, form + "a<|> TRUE;").empty());
    CHECK(labels_at(*world.lr, form + "a // c<|>").empty());
    CHECK(labels_at(*world.lr, form + "<|>").empty());
  }
  cursiv::test::expectHover(*world.lr, {.text = "branch:\na T<|>rue;",
                                        .hover = "Enables the feature."});
  const auto documented = items_at(*world.lr, "branch:\na t<|>");
  CHECK(documented.size() == 1 &&
        documented.front().find("|doc|") != std::string::npos);
  for (const std::string form : {"whole:\n", "size:\n"}) {
    CHECK(labels_at(*world.lr, form + "a <|>").empty());
    CHECK(labels_at(*world.lr, form + "a t<|>").empty());
  }
}

// Reference names stop at 1 000, and the keyword `none` is still offered.
void the_cap_on_names_leaves_the_keywords() {
  const World world;
  std::string text = "cap:\n";
  for (unsigned i = 0; i < 1100; ++i)
    text += "n" + std::to_string(i) + ": none;\n";
  const std::vector<std::string> labels = labels_at(*world.lr, text + "z: <|>");
  CHECK(labels.size() == 1001);
  CHECK(std::ranges::find(labels, "none") != labels.end());
}

// The names nearest to what is typed are kept, wherever they are declared.
void the_nearest_names_are_offered() {
  const World world;
  std::string text = "cap:\n";
  for (unsigned i = 0; i < 1100; ++i)
    text += "my_item" + std::to_string(i) + ": none;\n";
  text += "item_list: none;\nitem: none;\n";
  const std::vector<std::string> labels =
      labels_at(*world.lr, text + "z: it<|>");
  CHECK(labels.size() == 1000);
  CHECK(std::ranges::find(labels, "item") != labels.end());
  CHECK(std::ranges::find(labels, "item_list") != labels.end());
}

// A caret inside a data rule is completed from the rule's start; past a
// comment inside it, only the keyword of its next part is offered.
void a_data_rule_is_completed_from_its_start() {
  const World world;
  const std::string names =
      "path:\nJohn.Miller -> Z;\nJohn.Smith.Junior -> Z;\n"
      "John.Smith.Senior -> Z;\nZ -> ";
  const Labels john{"John.Miller", "John.Smith.Junior", "John.Smith.Senior"};
  const Labels smith{"John.Smith.Junior", "John.Smith.Senior"};
  Labels all = john;
  all.emplace_back("Z");
  CHECK(labels_at(*world.lr, names + "<|>John.Smith.Junior;") == all);
  CHECK(labels_at(*world.lr, names + "John<|>.Smith.Junior;") == john);
  CHECK(labels_at(*world.lr, names + "John.Smi<|>th.Junior;") == smith);
  CHECK(labels_at(*world.lr, names + "John.Smith.Jun<|>ior;") ==
        Labels{"John.Smith.Junior"});
  CHECK(labels_at(*world.lr, names + "John.<|>") == john);
  CHECK(labels_at(*world.lr, names + "Smi<|>") == smith);
  CHECK(labels_at(*world.lr, names + "<|>John.// c\nMiller;") == all);
  CHECK(labels_at(*world.lr, names + "John.// c\n<|>Miller;") == Labels{"in"});
}

// A data rule of one token is still read whole: a caret anywhere in it
// replaces it all, and is asked about once even when no candidate fits. At the
// start of a plain terminal, the caret replaces nothing.
void a_data_rule_of_one_token_is_read_whole() {
  const World world;
  using Spans = std::vector<std::pair<unsigned, unsigned>>;
  const auto spans = [&](std::string text) {
    world.sees->spans.clear();
    (void)items_at(*world.seeing, std::move(text));
    return world.sees->spans;
  };
  //                       0123456 7890123456
  const std::string path = "path:\nZ -> ";
  CHECK(spans(path + "<|>John;") == Spans{{11, 15}});
  CHECK(spans(path + "Jo<|>hn;") == Spans{{11, 15}});
  CHECK(spans(path + "John<|>;") == Spans{{11, 15}});
  CHECK(spans(path + "<|>John.Smith;") == Spans{{11, 21}});
  CHECK(spans("size:\n<|>abc s;") == Spans{{6, 6}});
  CHECK(labels_at(*world.seeing, "rule:\na <|>TRUE;") ==
        (std::vector<std::string>{"FALSE", "TRUE"}));
}

// The node of a context is that of the last token begun before the caret, and
// none where no token stands: nothing else tells a hook it is at the very
// start.
void a_context_names_the_node_of_its_token() {
  const World world;
  const auto nodes_at = [&](std::string text) {
    world.sees->nodes.clear();
    (void)items_at(*world.seeing, std::move(text));
    return world.sees->nodes;
  };
  const std::vector<std::string> atStart = nodes_at("<|>");
  CHECK(!atStart.empty());
  for (const std::string& node : atStart) CHECK(node == "none");
  const std::vector<std::string> behind = nodes_at("path:\na <|>");
  CHECK(!behind.empty());
  for (const std::string& node : behind) CHECK(node == "Item");
}

// What `tables` offer at `at` of `text`, which resumes at `resume`. The tables
// as generated read the text: a hook sees the completion alone.
std::vector<cursiv::NextFeature> features_at(
    std::string_view text, cursiv::TextOffset at, cursiv::TextOffset resume,
    const cursiv::engine::Tables& tables = g::kTables) {
  const auto parsed = cursiv::test::expectCleanParse(
      support::parser_of<&g::createParser>(), text);
  std::vector<cursiv::NextFeature> features;
  cursiv::engine::next_features({tables, g::kAst, g::kGrammar}, parsed.cst(),
                                at, resume, features, cursiv::kNoCancel);
  return features;
}

[[nodiscard]] bool offers_property(
    const std::vector<cursiv::NextFeature>& features, std::string_view name) {
  return std::ranges::any_of(features, [&](const cursiv::NextFeature& feature) {
    return feature.propertyName() == name;
  });
}

void a_word_terminal_offers_its_property_if_any_spelling_fits() {
  const auto parser = g::createParser();
  constexpr std::string_view text = "masked:small:";
  const auto parsed = cursiv::test::expectCleanParse(*parser, text);
  std::vector<cursiv::NextFeature> features;
  parser->nextFeaturesAt(parsed.cst(), 7, 12, features, cursiv::kNoCancel);
  CHECK(offers_property(features, "size"));

  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    parser->nextFeaturesAt(parsed.cst(), text.size(), text.size(), features,
                           stop.get_token());
  }));
}

// The trivia before the caret stays trivia once the candidate is written: a
// space that `a` would make a token refuses it, a line end does not.
void a_candidate_keeps_the_trivia_before_it() {
  const World world;
  CHECK(labels_at(*world.lr, "spaced:\n<|>") == Labels{"a"});
  CHECK(labels_at(*world.lr, "spaced: <|>").empty());
}

// What is typed of the symbol that opens a keyword is not written again.
void an_opening_symbol_is_written_once() {
  const World world;
  const auto written = [&world](const std::string& typed) {
    Labels out;
    for (const lsp::CompletionItem& item :
         support::offered(*world.lr, "symbol: " + typed + "<|>").items)
      out.push_back(item.label + ' ' +
                    std::get<cursiv::TextEdit>(*item.textEdit).newText + ' ' +
                    item.filterText.value_or(item.label));
    std::ranges::sort(out);
    return out;
  };
  const std::string dollar = "$done $done $done";
  const std::string at = "@-done @-done @-done";
  CHECK(written("") == (Labels{dollar, at}));
  CHECK(written("d") == (Labels{dollar, at}));
  CHECK(written("$") == (Labels{"$done done done", at}));
  CHECK(written("$d") == (Labels{"$done done done", at}));
  CHECK(written("@") == (Labels{dollar, "@-done -done -done"}));
  CHECK(written("@-d") == (Labels{dollar, "@-done done done"}));
  // This one ends another token.
  CHECK(written("~~$d") == (Labels{dollar, at}));
}

// The repair skips the quote alone, and `do` would complete to a keyword.
void a_word_in_an_open_string_is_offered_nothing() {
  const World world;
  CHECK(labels_at(*world.lr, "quoted:do<|>") == Labels{"done"});
  CHECK(labels_at(*world.lr, "quoted:\"do<|>").empty());
  CHECK(labels_at(*world.lr, "quoted:\"a\";\"do<|>\ndone;").empty());
  // Nor is the `;` behind it, once the string reads a word and a blank.
  const auto parser = g::createParser();
  const auto offered = [&](std::string_view text, cursiv::TextOffset at) {
    std::vector<cursiv::NextFeature> features;
    const auto parsed = parser->parse(text, cursiv::kNoCancel);
    parser->nextFeaturesAt(parsed.cst(), at, at, features, cursiv::kNoCancel);
    return features.size();
  };
  CHECK(offered("quoted:\"do ", 11) == 0);
  CHECK(offered("quoted:\"do \ndone;", 11) == 0);
  // A quote above tokens the parse reads opens no string at the caret.
  CHECK(labels_at(*world.lr, "quoted:done\";\ndne<|>;") == Labels{"done"});
  CHECK(labels_at(*world.lr, "quoted:dne<|> ;") == Labels{"done"});
}

// The state that ends a rule reads a word as another token than the state
// after it does.
void a_word_the_state_before_reads_otherwise_is_offered() {
  const World world;
  CHECK(labels_at(*world.lr, "kind:- int <|>") == (Labels{"FALSE", "TRUE"}));
  CHECK(labels_at(*world.lr, "kind:- int[] <|>") == (Labels{"FALSE", "TRUE"}));
}

// Without its `{` the text up to the caret reads as a name no word goes on.
void a_word_behind_a_forgotten_brace_is_completed() {
  const World world;
  CHECK(labels_at(*world.lr, "style:p { a: <|>; }") == Labels{"done"});
  CHECK(labels_at(*world.lr, "style:p a: <|>done; }") == Labels{"done"});
  CHECK(labels_at(*world.lr, "style:p a: d<|>one; }") == Labels{"done"});
}

// A token that ends only where the text does is offered where what follows the
// caret lets it end.
void a_token_the_end_of_the_text_ends_is_offered_there() {
  const auto& grammar = support::parser_of<&g::createParser>().getGrammar();
  const auto offered = [&](std::string_view text, cursiv::TextOffset at,
                           cursiv::TextOffset resume,
                           std::string_view terminal) {
    return std::ranges::any_of(
        features_at(text, at, resume), [&](const auto& feature) {
          return grammar.terminalName(feature.feature) == terminal;
        });
  };
  CHECK(offered("tail:ww", 5, 7, "TAIL"));
  CHECK(offered("tail:ww", 5, 5, "TAIL"));
  CHECK(offered("tail:;", 5, 6, "TAIL"));
  CHECK(!offered("tail:;", 5, 5, "TAIL"));
  CHECK(offered("guardend:#;", 9, 10, "END_GUARD"));
  CHECK(offered("guardend:ww;", 9, 9, "END_GUARD"));
  CHECK(!offered("guardend:#;", 9, 11, "END_GUARD"));
  CHECK(offered("guardpairs:#;;", 11, 12, "END_PAIRS"));
  CHECK(offered("guardpairs:wxwx;;", 11, 11, "END_PAIRS"));
  CHECK(!offered("guardpairs:wx;;", 11, 14, "END_PAIRS"));
  CHECK(offered("guardelect:\n#;;", 12, 13, "END_OTHER"));
  CHECK(offered("guardelect:\nwx;;", 12, 12, "END_OTHER"));
  // What is written may be the head of a token the text after it ends.
  CHECK(offered("guardpairs:wxwx;;", 11, 12, "END_PAIRS"));
  CHECK(offered("guardelect:\nwx;;", 12, 13, "END_OTHER"));
  CHECK(!offered("guardelect:\nwx;;", 12, 13, "END_PAIRS"));
  CHECK(!offered("guardelect: #;;", 12, 13, "END_OTHER"));
  CHECK(offered("guardutf8:#→", 10, 11, "END_UTF8"));
  CHECK(offered("guardutf8:éé→", 10, 10, "END_UTF8"));
  CHECK(!offered("guardutf8:#→", 10, 14, "END_UTF8"));
}

std::uint64_t exploredSteps = 0;

cursiv::engine::Exit counted_explore(cursiv::engine::Explorer& x) {
  ++exploredSteps;
  return g::kTables.explore(x);
}

// The steps that completing at the end of `text` explores.
std::uint64_t steps_at_the_end(const std::string& text) {
  auto tables = g::kTables;
  tables.explore = counted_explore;
  exploredSteps = 0;
  const auto at = static_cast<cursiv::TextOffset>(text.size());
  CHECK(!features_at(text, at, at, tables).empty());
  return exploredSteps;
}

// A token before the caret that only a terminal of another mode reads on is
// not held: readings that split on each range and meet again go on as one.
void readings_that_meet_again_share_their_steps() {
  const auto steps = [](unsigned ranges) {
    std::string text = "ranges:";
    for (unsigned i = 0; i < ranges; ++i) text += "a-f";
    return steps_at_the_end(text);
  };
  CHECK(steps(12) < 4 * steps(6));
}

// Readings that part in a group and meet again as it closes share the stacks
// below them: each level of groups adds steps, it does not multiply them.
void nested_readings_share_their_stacks() {
  const auto steps = [](unsigned depth) {
    return steps_at_the_end("nested:" + std::string(depth, '(') + "a" +
                            std::string(depth, ')'));
  };
  CHECK(steps(8) < 4 * steps(4));
}

std::uint64_t scannedBytes = 0;

const char* counted_scan(const std::uint8_t* in, const char* from,
                         const char* end) {
  const auto scan = g::kTables.runScanners[(in - g::kTables.runSets) / 256];
  const auto next = scan(in, from, end);
  scannedBytes += static_cast<std::uint64_t>(next - from);
  return next;
}

void held_tokens_share_their_lexical_suffixes() {
  auto tables = g::kTables;
  std::vector<cursiv::engine::RunScanner> scanners;
  for (auto scan = tables.runScanners; *scan; ++scan)
    scanners.push_back(counted_scan);
  scanners.push_back(nullptr);
  tables.runScanners = scanners.data();
  const auto count = [&](unsigned size, bool replace) {
    const std::string prefix = "crossing:";
    const auto text = prefix + std::string(size, 'a') + (replace ? "bx" : "x");
    const auto at = static_cast<cursiv::TextOffset>(prefix.size());
    const auto end = static_cast<cursiv::TextOffset>(text.size());
    scannedBytes = 0;
    const auto features = features_at(text, replace ? at : end - 1,
                                      replace ? end - 1 : end, tables);
    if (replace) CHECK(features.size() == 3);
    CHECK(offers_property(features, "name"));
    return scannedBytes;
  };
  const auto small = count(256, false);
  const auto large = count(512, false);
  CHECK(large < 3 * small);
  CHECK(large < 256 * 512);

  // All three candidates share the scan of the token being replaced.
  CHECK(count(4096, true) <= 4096);
}

// A literal `a` read only before `;c` turns the name before the caret into it:
// `c` is refused after the name, and offered where the literal's path reads it.
void a_guard_before_the_caret_is_read_again_with_the_candidate() {
  const World world;
  CHECK(labels_at(*world.lr, "guard:a;<|>") == Labels{"e"});
  CHECK(labels_at(*world.lr, "guard2:a;:<|>") == (Labels{"c", "e"}));
}

// A member hides an inherited one of its name: the text `target` of `Named`
// is no reference, so its keyword is offered.
void a_member_hides_an_inherited_one_of_its_name() {
  const World world;
  CHECK(labels_at(*world.lr, "hide:foo:d<|>one") == Labels{"done"});
}

void the_replaced_token_is_a_spelling_only_over_its_whole_span() {
  CHECK(offers_property(features_at("case:ACTIVE:", 5, 11), "name"));
  CHECK(!offers_property(features_at("case:ACTIVE:", 5, 7), "name"));
}

// A token is still typed where its last unit is a whole letter: a stray
// continuation byte or a cut sequence after one ends it.
void a_token_ending_in_a_whole_letter_is_still_typed() {
  struct Asks final : cursiv::DefaultCompletionProvider {
    using DefaultCompletionProvider::DefaultCompletionProvider;
    using DefaultCompletionProvider::performNextTokenCompletion;
  };
  const World world;
  const Asks provider(*world.lr);
  const cursiv::Document document(
      cursiv::TextDocument::create("file:///t.wlr", "words-lr", 0, ""));
  for (const auto& [token, next] :
       {std::pair<std::string_view, bool>{"a", false},
        {"\xC3\xA9", false},
        {"9", true},
        {"a;", true},
        {"a\x80", true},
        {"\xC3\xA9\x80", true},
        {"a\xC3", true}})
    CHECK(provider.performNextTokenCompletion(
              document, token, 0,
              static_cast<cursiv::TextOffset>(token.size())) == next);
}

// A language overrides what one feature offers, which candidates a reference
// has and their form, and whether the next way of reading the caret is tried.
void the_hooks_shape_what_is_offered() {
  const World world;
  CHECK(labels_at(*world.hooked, "size:\na <|>") == Labels{"huge"});
  CHECK(labels_at(*world.hooked, "size:\na h<|>") == Labels{"huge"});
  const std::string names = "path:\nJohn.Miller -> Z;\nZ -> ";
  const std::vector<std::string> items = items_at(*world.hooked, names + "<|>");
  CHECK(items.size() == 1);
  CHECK(items.front().starts_with("John.Miller|") &&
        items.front().find("|target|") != std::string::npos);
  CHECK(labels_at(*world.hooked, names + "John.<|>") ==
        (Labels{"John.Miller", "in"}));
  CHECK(labels_at(*world.lr, names + "John.<|>") == Labels{"John.Miller"});
}

}  // namespace

void run() {
  a_data_rule_offers_its_words_and_a_terminal_none();
  the_cap_on_names_leaves_the_keywords();
  the_nearest_names_are_offered();
  a_scope_sees_the_node_of_the_rule_entered();
  a_data_rule_is_completed_from_its_start();
  a_data_rule_of_one_token_is_read_whole();
  the_hooks_shape_what_is_offered();
  a_word_terminal_offers_its_property_if_any_spelling_fits();
  a_candidate_keeps_the_trivia_before_it();
  an_opening_symbol_is_written_once();
  a_word_in_an_open_string_is_offered_nothing();
  a_word_the_state_before_reads_otherwise_is_offered();
  a_word_behind_a_forgotten_brace_is_completed();
  a_token_the_end_of_the_text_ends_is_offered_there();
  held_tokens_share_their_lexical_suffixes();
  readings_that_meet_again_share_their_steps();
  nested_readings_share_their_stacks();
  a_guard_before_the_caret_is_read_again_with_the_candidate();
  a_member_hides_an_inherited_one_of_its_name();
  the_replaced_token_is_a_spelling_only_over_its_whole_span();
  a_context_names_the_node_of_its_token();
  a_token_ending_in_a_whole_letter_is_still_typed();
}

}  // namespace word_terminals

int main() {
  cursiv::test::countExpectations();
  default_completion_provider::run();
  completion_provider::run();
  caret_repaired::run();
  caret_lane::run();
  multiline_word::run();
  word_terminals::run();
  return cursiv::test::report("DefaultCompletionProvider_test");
}
