// The conformance cases of the grammar reference.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <source_location>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "conformancelr/generated/Suite/Table.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Repairer.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/engine/recovery/Repair.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/ConformanceGrammars.hpp"
#include "engine/ConformanceTest.hpp"
#include "support/CaretOffers.hpp"
#include "support/Checks.hpp"
#include "support/Slowdown.hpp"

namespace condition_contract_cases {
void run();
}
namespace template_tail_cases {
void run();
}
namespace predicate_cases {
void run();
}
namespace branch_values_cases {
void run();
}
namespace recalled_cases {
void run();
}

namespace conformance_test {
namespace {

namespace ast = tconformance::ast;
namespace engine = cursiv::engine;
using enum cursiv::DiagnosticKind;
using Words = std::vector<std::string>;
using Range = std::pair<std::size_t, std::size_t>;

// Whether a `Won` holds these two texts.
auto holds(std::string_view token, std::string_view name) {
  return [=](const ast::Won& n) { return n.token == token && n.name == name; };
}
void won(const Entry& entry, std::string_view text, std::string_view token,
         std::string_view name,
         std::source_location at = std::source_location::current()) {
  tree<ast::Won>(entry, text, holds(token, name), at);
}
void pick(const Entry& entry, std::string_view text, std::string_view literal,
          std::string_view keyword,
          std::source_location at = std::source_location::current()) {
  tree<ast::Pick>(
      entry, text,
      [=](const ast::Pick& n) {
        return n.literal == literal && n.keyword == keyword;
      },
      at);
}

bool calls_a_name(const ast::Call& n) {
  return cursiv::ast_cast<ast::Name>(n.callee) != nullptr;
}
template <class T>
bool argument_is(const ast::Call& n) {
  return cursiv::ast_cast<T>(n.argument) != nullptr;
}

// A name, or a call as `callee(argument)`.
std::string spelled(const ast::Expression* e) {
  if (const auto* name = cursiv::ast_cast<ast::Name>(e))
    return std::string(name->name);
  const auto* call = cursiv::ast_cast<ast::Call>(e);
  if (call == nullptr) return "?";
  return spelled(call->callee) + '(' + spelled(call->argument) + ')';
}
// Whether a program holds these statements, each ended by `;`.
auto statements(std::string_view want) {
  return [=](const ast::Program& n) {
    std::string got;
    for (const auto* statement : n.statements) got += spelled(statement) + ';';
    return got == want;
  };
}

// The offsets in `text` of the hidden leaves its reading keeps; it reads clean.
std::vector<std::size_t> hidden(const Entry& entry, std::string_view text) {
  const std::string source = entry.source(text);
  const auto r = parser().parse(source, cursiv::kNoCancel);
  CHECK(clean(r));
  std::vector<std::size_t> at;
  for (const cursiv::NodeId leaf : hidden_leaves(r))
    at.push_back(r.cst()[leaf].begin - entry.prefix.size());
  return at;
}

// The places in `text` of the tokens its repair inserts or replaces.
std::vector<Range> recovered(const Entry& entry, std::string_view text) {
  const std::string source = entry.source(text);
  const auto r = parser().parse(source, cursiv::kNoCancel);
  std::vector<Range> places;
  r.cst().visitLeaves([&](const cursiv::CstLeaf& leaf) {
    if (leaf.recovered)
      places.emplace_back(leaf.begin - entry.prefix.size(),
                          leaf.end - entry.prefix.size());
  });
  return places;
}

// What a caret at `at` in `text` is offered.
Words offered(const Entry& entry, std::string_view text, std::size_t at) {
  return caret_offers::offered(
      parser(), entry.source(text),
      static_cast<cursiv::TextOffset>(entry.prefix.size() + at));
}

// The parser's machine on a text, without a repair or an AST.
struct Run {
  cursiv::Cst cst;
  cursiv::CstBuilder builder{cst};
  engine::Repairer machine{tconformance::generated::Suite::kTables, cst.text(),
                           builder.stream(), cursiv::kNoCancel};
};

// The steps the states take ahead to read `text`, or to repair it once they
// refuse it.
std::uint64_t steps(std::string_view text) {
  Run run{cursiv::Cst(text)};
  engine::Machine& m = run.machine;
  engine::reserve_for(run.builder.stream(), text.size());
  if (engine::run(m) == engine::Exit::accepted) return m.explored;
  const auto before = m.explored;
  CHECK(engine::repair(run.machine, run.builder,
                       {tconformance::generated::Suite::kTables,
                        tconformance::generated::Suite::kAst,
                        tconformance::generated::Suite::kGrammar}));
  return m.explored - before;
}

void a_first_bound_may_be_left_out() {
  tree<ast::Binary>({"bounds:"}, "x", [](const ast::Binary& n) {
    return !n.left && cursiv::ast_cast<ast::Name>(n.right);
  });
  tree<ast::Binary>({"bounds:"}, "x..x+x", [](const ast::Binary& n) {
    return cursiv::ast_cast<ast::Name>(n.left) &&
           cursiv::ast_cast<ast::Binary>(n.right);
  });
}

void an_arm_that_reads_nothing_comes_first() {
  tree<ast::Tally>({"nullablearm:"}, ":a;",
                   [](const ast::Tally& n) { return !n.tail; });
  tree<ast::Tally>({"nullablearm:"}, ":aa;",
                   [](const ast::Tally& n) { return n.tail; });
}

void a_mark_left_out_at_the_end_is_inserted_there() {
  const Entry constructors{"constructors:"};
  expect(constructors, "data red | blue green |", true);
  expect(constructors, "data box data item | |", true);
  repaired<ast::Stated>(constructors, "data red | blue green",
                        {{Inserted, 21, 21, "|"}});
  const Entry declarations{"decls:"};
  expect(declarations, "data red; data blue: green;", true);
  repaired<ast::Doc>(declarations, "data red; data blue: green",
                     {{Inserted, 26, 26, ";"}});
}

void a_repaired_tree_finds_each_leaf_from_its_first_byte() {
  const auto r =
      parser().parse("decls:data red; data blue: green", cursiv::kNoCancel);
  for (cursiv::NodeId i = 0; i < r.cst().size(); ++i) {
    const auto& node = r.cst()[i];
    if (node.subtreeSize == 1 && node.begin < node.end)
      CHECK(r.cst().leafAfter(node.begin) == i);
  }
}

// A record that reads nothing waits with the trivia for the token it closed on,
// and the records it ends with it. Read again, the text places them anew.
void an_empty_record_waits_for_the_token_shifted() {
  Run run{cursiv::Cst("a  b")};
  engine::Repairer& m = run.machine;
  const auto& records = run.builder.stream();
  const auto word = [&](cursiv::TextOffset begin, cursiv::TextOffset end) {
    m.shift(0, cursiv::kNoElement, engine::token(begin, m.src + end, 0));
  };
  const auto stands = [&](cursiv::NodeCount id, cursiv::TextOffset begin,
                          cursiv::TextOffset end, cursiv::NodeCount size,
                          bool hidden = false) {
    const auto& node = records.at(id);
    return node.begin == begin && node.end == end && node.subtreeSize == size &&
           node.isHidden() == hidden;
  };
  word(0, 1);
  m.hide(1, m.src + 3, cursiv::kNoElement);
  m.close<engine::kRecordEmpty>(1, cursiv::kNoElement, m.src + 3);
  m.close<engine::kRecordSeveral>(0, cursiv::kNoElement, nullptr);
  CHECK(records.records() == 3);
  engine::Machine::Checkpoint mark;
  m.checkpoint(mark);
  m.forget(m.src + 1);
  m.hide(1, m.src + 2, cursiv::kNoElement);
  word(2, 4);
  CHECK(records.records() == 5 && m.pending.empty());
  CHECK(stands(1, 1, 2, 1, true) && stands(2, 2, 2, 1) && stands(3, 0, 2, 4) &&
        stands(4, 2, 4, 1));
  m.rewind(mark);
  word(3, 4);
  CHECK(records.records() == 5 && m.pending.empty());
  CHECK(stands(1, 1, 3, 1, true) && stands(2, 3, 3, 1) && stands(3, 0, 3, 4) &&
        stands(4, 3, 4, 1));
  // Read again as a token, the trivia leaves none.
  m.rewind(mark);
  m.forget(m.src + 1);
  word(1, 2);
  CHECK(records.records() == 4);
  CHECK(stands(1, 1, 1, 1) && stands(2, 0, 1, 3) && stands(3, 1, 2, 1));
}

void consecutive_deletions_share_their_prefix_until_a_token() {
  const std::string source(4096, ' ');
  Run run{cursiv::Cst(source)};
  engine::Machine& m = run.machine;
  engine::Machine::Checkpoint mark;
  for (cursiv::TextOffset i = 0; i < source.size(); ++i) {
    m.hide(i, m.src + i + 1, cursiv::kSkippedElement);
    CHECK(m.keptPending == i);
    m.checkpoint(mark);
  }
  m.hide(4096, m.end, cursiv::kNoElement);
  m.forget(m.end);
  CHECK(m.keptPending == source.size());
  m.settle(4096);
  CHECK(run.builder.stream().records() == source.size());
  m.rewind(mark);
  CHECK(m.pending.size() == source.size() &&
        m.pending.back().end == source.size());
  m.rewind({});
  CHECK(m.pending.empty());
}

void a_keyword_ends_with_its_word() {
  expect({"keyword:"}, "if", true);
  expect({"keyword:"}, "ifx", false);
}

// A keyword and a literal of one spelling tie.
void a_tie_goes_to_the_arm_written_first() {
  pick({"keywordtie:"}, "if(", "if", "");
  pick({"keywordtieboundary:"}, "if x", "if", "");
  pick({"keywordtieboundary:"}, "ifx", "if", "");
  tree<ast::First>({"firstarm:"}, "if then");
}

// The word that tells two statements apart, misspelt after the head and the
// name they share, is read as the keyword of either.
void a_misspelt_word_elects_the_statement_it_ends() {
  const Entry sharedHead{"sharedhead:"};
  won(sharedHead, "ev a.b early", "a.b", "");
  won(sharedHead, "ev a.b late", "", "a.b");
  repaired<ast::Won>(sharedHead, "ev a.b eirly", {{Replaced, 7, 12}},
                     holds("a.b", ""));
  repaired<ast::Won>(sharedHead, "ev a.b lite", {{Replaced, 7, 11}},
                     holds("", "a.b"));
  repaired<ast::Won>(sharedHead, "ev a eirly", {{Replaced, 5, 10}},
                     holds("a", ""));
  repaired<ast::Won>(sharedHead, "ev a lite", {{Replaced, 5, 9}},
                     holds("", "a"));
}

// The token refused is the one deleted, though the readings before it part on
// an earlier one.
void a_token_too_many_after_a_split_is_deleted() {
  const Entry angled{"angled:"};
  tree<ast::First>(angled, "a < (b);");
  tree<ast::Second>(angled, "a < b > c;");
  repaired<ast::First>(angled, "a < b);", {{Deleted, 5, 6}});
}

// With names allowed before that word, its misspelling reads as one more name
// and the end of the text is refused.
void a_misspelt_word_read_as_a_name_elects_its_statement() {
  const Entry sharedTags{"sharedtags:"};
  won(sharedTags, "ev a.b x early", "a.b", "");
  won(sharedTags, "ev a.b late", "", "a.b");
  tree<ast::First>(sharedTags, "ev never");
  repaired<ast::Won>(sharedTags, "ev a.b x eirly", {{Replaced, 9, 14}},
                     holds("a.b", ""));
  repaired<ast::Won>(sharedTags, "ev a.b x lste", {{Replaced, 9, 13}},
                     holds("", "a.b"));
  // The first statement reads `late` as a name, its own reading, and the
  // keyword it waits for is inserted at the end.
  repaired<ast::Won>(sharedTags, "ev a.b eirly x late late",
                     {{Inserted, 24, 24, "early"}}, holds("a.b", ""));
  // The misspelt keyword of the third reads as the name the two others begin
  // with: no statement is chosen when it is refused.
  repaired<ast::First>(sharedTags, "ev nevre", {{Replaced, 3, 8}});
}

// Two statements read a text alike up to the token refused past it, a third
// another way: the second reads it whole once a name is read as the keyword it
// misspells.
void statements_that_read_alike_are_repaired_as_one() {
  const Entry convergedArms{"convergedarms:"};
  won(convergedArms, "ev a b ;", "a", "");
  won(convergedArms, "ev a upto b ; c end ;", "", "a");
  tree<ast::First>(convergedArms, "ev a b ; done");
  repaired<ast::Won>(convergedArms, "ev a x upxo b ; c end ;",
                     {{Replaced, 7, 11}}, holds("", "a"));
  // A name that reads as `done` misspelt, past the split the statements part
  // at: the states set back before it stand in the statement read furthest.
  repaired<ast::Won>(convergedArms, "ev a b dnoe upto ; d e f end ; g",
                     {{Deleted, 31, 32}}, holds("", "a"));
}

// The states set back before a misspelt word choose at the splits before it as
// the parse did, which read past that word.
void a_misspelt_word_is_mended_in_the_statement_read_furthest() {
  const Entry furtherArms{"furtherarms:"};
  won(furtherArms, "ev a b ;", "a", "");
  won(furtherArms, "ev a b ; p q r s", "", "a");
  won(furtherArms, "ev a b done ; p q r s end", "", "a");
  repaired<ast::Won>(furtherArms, "ev a b dnoe ; p q r s end",
                     {{Replaced, 7, 11}}, holds("", "a"));
}

void a_keyword_that_was_read_is_completed_before_it_is_read_again() {
  const Entry names{"keywordnames:"};
  won(names, "{ call run() }", "run", "");
  won(names, "{ run call }", "", "call");
  repaired<ast::Won>(names, "{ call }", {{Inserted, 6, 6}}, holds("", ""));
}

void a_block_left_open_ends_at_the_keyword_of_the_next_member() {
  repaired<ast::Stated>({"members:"}, "void f(){ a b void g(){ c }",
                        {{Inserted, 13, 13}}, [](const ast::Stated& n) {
                          return n.body.size() == 2 && n.body[0]->name == "f" &&
                                 n.body[0]->body.size() == 2 &&
                                 n.body[1]->name == "g" &&
                                 n.body[1]->body.size() == 1;
                        });
}

// Whether a list holds these items, each as `token/name`.
auto items(std::string want) {
  return [want = std::move(want)](const ast::Wons& n) {
    std::string got;
    for (const ast::Won* item : n.all)
      got += std::string(item->token) + '/' + std::string(item->name) + ' ';
    return got == want;
  };
}

// One choice between the same readings is made in each place its own way.
void the_same_choice_is_made_as_its_place_tells() {
  const Entry ways{"ways:"};
  tree<ast::Wons>(ways, "[a)2 [b)23 [c)233 [d,", items("a/ b/ c/ /d "));
  tree<ast::Wons>(ways, "(a)1 (b)2 (c,", items("a/ /b c/ "));
  tree<ast::Wons>(ways, "(a)2 [a)2 (a)1", items("/a a/ a/ "));
}

// Whichever terminal reads the end of the clause, the word before it goes to
// the first option that reads it.
void a_word_joins_the_mark_before_it() {
  for (const std::string_view text : {"a! a a", "a! a a !"})
    tree<ast::Stated>({"markedword:"}, text, [](const ast::Stated& n) {
      const auto& held = *n.body.front()->body.front();
      return held.body.size() == 1 && held.body.front()->body.size() == 1;
    });
}

// The last word of a list chooses its branch, and each item keeps its own
// derivation.
void a_shared_list_is_read_by_the_branch_its_last_word_ends() {
  const Entry list{"ambiguouslist:"};
  tree<ast::Wons>(list, "a early", items("a/ "));
  tree<ast::Wons>(list, "a b early", items("a/ b/ "));
  tree<ast::Wons>(list, "a b ! early", items("a/ /b "));
  tree<ast::Wons>(list, "a b ! c early", items("a/ /b c/ "));
  tree<ast::Wons>(list, "a late", items("/a "));
  tree<ast::Wons>(list, "a b late", items("/a b/ "));
  tree<ast::Wons>(list, "a b ! late", items("/a /b "));
  tree<ast::Wons>(list, "a b ! c late", items("/a /b c/ "));
  repaired<ast::Wons>(list, "a ! early", {{Inserted, 1, 1}}, items("a/ / "));
  repaired<ast::Wons>(list, "a ! ! late", {{Deleted, 2, 5}}, items("/a "));
  // However far behind a repair that word stands.
  std::string names, read;
  for (int i = 0; i < 2000; ++i) {
    names += " b";
    read += "b/ ";
  }
  repaired<ast::Wons>(list, "a !" + names + " early", {{Inserted, 1, 1}},
                      items("a/ / " + read));
  repaired<ast::Wons>(list, "a !" + names + " late", {{Inserted, 1, 1}},
                      items("/a / " + read));
}

// Where a text refuses every reading of a choice, a repair reads on past the
// one that went furthest.
void a_repair_passes_every_reading_of_a_choice() {
  const Entry calls{"callorlabel:"};
  repaired<ast::Program>(calls, "a,ab;", {{Inserted, 3, 3}, {Replaced, 4, 5}});
  repaired<ast::Program>(calls, "a,a@b;", {{Replaced, 3, 4}, {Replaced, 5, 6}});
}

// A fault leaves the choice made before it, though the other reading cuts the
// text into more tokens.
void a_fault_leaves_the_choice_before_it() {
  const auto called = [](const ast::Program& n) {
    return std::ranges::all_of(n.statements, [](const auto& item) {
      return cursiv::ast_cast<ast::Call>(&*item) != nullptr;
    });
  };
  tree<ast::Program>({"cutmark:"}, "a>>b;", called);
  repaired<ast::Program>({"cutmark:"}, "a>>b@;", {{Deleted, 4, 5}}, called);
}

// A repair that goes back before a word reads what stands before it as the
// parse did, though a token there looks past the word.
void a_repair_goes_back_over_no_token_that_looks_past_it() {
  const Entry counting{"counting:"};
  tree<ast::Wons>(counting, "{2b", items("2/ /b "));
  repaired<ast::Wons>(counting, "{2b)", {{Deleted, 3, 4}}, items("2/ /b "));
  repaired<ast::Wons>(counting, "{2b)c", {{Deleted, 3, 4}}, items("2/ /b /c "));
}

// A repair that goes back over a hidden comment and the empty node behind it
// leaves the comment once.
void a_repair_keeps_a_comment_before_an_empty_node_once() {
  const std::string source =
      Entry{"marked:"}.source("set a = b; /*c*/ set x = ; set y = z;");
  const auto r = parser().parse(source, cursiv::kNoCancel);
  CHECK(r.accepted && r.diagnostics.size() == 1);
  const std::string fault = cursiv::test::detail::tree_fault(r, source);
  if (!fault.empty()) std::printf("  %s\n", fault.c_str());
  CHECK(fault.empty());
}

// Behind a word the repair invents, a token stops at the end of its line.
void an_invented_word_lets_no_token_take_the_next_lines() {
  const std::string source = "(\nabc";
  const auto r = parser().parse(source, cursiv::kNoCancel);
  CHECK(!r.accepted || !r.diagnostics.empty());
  r.cst().visitLeaves([](const cursiv::CstLeaf& leaf) {
    CHECK(leaf.begin != 0 || leaf.end <= 1);
  });
}

void completion_behind_a_shared_list_costs_its_length() {
  std::string names;
  for (int i = 0; i < 8192; ++i) names += "x ";
  const auto begin = std::chrono::steady_clock::now();
  const Words offers = offered({"ambiguouslist:"}, names, names.size());
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::seconds(8 * support::kSlowdown));
  CHECK((offers == Words{"!", "ID", "early", "late"}));
}

// Two readings that go on alike at each level are one behind it, whatever the
// token the caret touches.
void completion_behind_readings_that_meet_costs_their_depth() {
  const Entry levels{"alikelevels:"};
  std::string text = "a";
  for (int i = 0; i < 64; ++i) text += "=a";
  CHECK((offered(levels, text + "=", text.size() + 1) == Words{"a"}));
  CHECK(offered(levels, text + ";", text.size() + 1).empty());
}

// Conditions in a row, or nested, are answered by each token offered: none is
// lost however many there are.
void completion_behind_conditions_offers_what_any_allows() {
  std::string items;
  for (int i = 0; i < 40; ++i) items += "a ";
  CHECK(
      (offered({"markedlist:"}, items, items.size()) == Words{"!", ";", "ID"}));
  const std::string groups = std::string(30, '(') + "a";
  CHECK((offered({"markedlist:"}, groups, groups.size()) == Words{"!", ";"}));
  const std::string open(20, '{');
  CHECK((offered({"braces:"}, open, open.size()) == Words{"ID", "{", "}"}));
}

// The token a caret touches stays with each state that read it.
void a_token_at_the_caret_is_kept_by_each_of_its_readers() {
  CHECK((offered({"tworeaders:"}, "x y+", 4) == Words{"-"}));
  CHECK((offered({"onereader:"}, "x;get", 5) == Words{"("}));
}

// A fault repaired before the caret takes nothing from its offers.
void a_repair_before_a_caret_leaves_its_offers() {
  const Entry qualified{"qualified:"};
  const Words after{"(", ".", ";", "{"};
  CHECK(offered(qualified, "t(1);t.l", 8) == after);
  CHECK(offered(qualified, "t(1)t.l", 7) == after);
  CHECK((offered({"recalled:"}, "<a b<a b ", 9) == Words{")", ",", "ID"}));
  // Nor from what each of its readings allows.
  CHECK((offered({"bounds:"}, "..x+", 4) == Words{"x"}));
  CHECK((offered({"splitline:"}, "a bb", 3) == Words{"b"}));
  // Nor one that invents the first token of the text.
  CHECK((offered({""}, "a;", 1) == Words{"(", ";"}));
}

// A caret inside text a repair without work left drops at once is offered what
// the text before that allows.
void a_caret_in_dropped_text_reads_no_further_than_the_cut() {
  std::string text;
  for (int i = 0; i < 64; ++i) text += "<a b";
  text += ' ';
  const std::size_t dropped = text.size();
  text += "@@@@ )";
  for (std::size_t at = dropped; at < text.size(); ++at)
    CHECK((offered({"recalled:"}, text, at) == Words{")", ",", "ID"}));
}

// The readings refused at the end of a chain share the choice of its head:
// finding it costs the chain's length.
void choosing_the_head_of_a_chain_costs_its_length() {
  const Entry forkedChain{"forkedchain:"};
  std::string links = "s";
  for (int i = 0; i < 40; ++i) links += " a";
  tree<ast::First>(forkedChain, links + " z");
  tree<ast::Second>(forkedChain, links + " b a !");
  for (int i = 40; i < 20000; ++i) links += " a";
  const std::string source = forkedChain.source(links);
  Run run{cursiv::Cst(source)};
  engine::reserve_for(run.builder.stream(), source.size());
  const auto begin = std::chrono::steady_clock::now();
  CHECK(engine::run(run.machine) == engine::Exit::refused);
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::seconds(support::kSlowdown));
}

// The tokens of two readings are compared in the length of the text, however
// deep the lists that hold them are nested.
void nested_lists_are_compared_in_their_length() {
  const Entry spelt{"spelt:"};
  tree<ast::Second>(spelt, "xcab xcab");
  tree<ast::First>(spelt, "xca b xcab");
  std::string text = "xcab";
  for (int i = 0; i < 8000; ++i) text += " xcab";
  const auto begin = std::chrono::steady_clock::now();
  tree<ast::Second>(spelt, text);
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::milliseconds(500 * support::kSlowdown));
}

// Lists that may end at each item are told apart in the length of the text.
void a_list_that_may_end_at_each_item_costs_its_length() {
  std::string text = "a, a";
  for (int i = 0; i < 8000; ++i) text += " a";
  const auto begin = std::chrono::steady_clock::now();
  tree<ast::First>({"commaed:"}, text + " !");
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::milliseconds(500 * support::kSlowdown));
}

// The lexer chooses among the tokens two readings took, not by one that a
// reading already out took.
void a_token_only_one_reading_takes_is_no_choice() {
  const Entry blanks{"blanks:"};
  for (const std::string_view text : {"xcd", "xc d", "xc  d"})
    tree<ast::First>(blanks, text);
}

// In a chain whose readings part at the first suffix, a repair that takes an
// action at each split before a name left out reads no text ahead at them again
// as it writes its path.
void a_repair_reads_ahead_once_at_each_split() {
  std::string text = "chain:a";
  for (int i = 0; i < 40; ++i) text += i == 20 ? "." : ".b";
  CHECK(steps(text) < 17500);
}

// Two readings that part at each suffix of a chain and go on alike are one
// behind it, in a text the states read as in one they repair.
void a_chain_costs_its_length() {
  const auto chain = [](int suffixes, std::string_view last) {
    std::string text = "chain:a";
    for (int i = 0; i < suffixes; ++i) text += ".b";
    return text += last;
  };
  for (const std::string_view last : {"", "."})
    CHECK(steps(chain(1024, last)) < 3 * steps(chain(512, last)));
}

// Behind a group or a fault one long group wins over several, however the
// readings that part at each letter meet on the way.
void the_longest_group_is_read() {
  const auto one = [](const ast::Program& n) {
    const auto* pair = n.statements.size() == 1
                           ? cursiv::ast_cast<ast::Binary>(n.statements[0])
                           : nullptr;
    return pair != nullptr && !cursiv::ast_cast<ast::Binary>(pair->left);
  };
  for (const int letters : {5, 9, 40}) {
    const std::string run = std::string(letters, 'a') + ";";
    tree<ast::Program>({"regrouped:"}, "b" + run, one);
    repaired<ast::Program>({"regrouped:"}, "aa~" + run, {{Deleted, 2, 3}}, one);
  }
}

// The search for a fault among readings that stay apart leaves work for the
// text behind it, however short the text.
void a_costly_fault_keeps_the_text_behind_it() {
  for (const int suffixes : {32, 128, 512}) {
    std::string text = "chain:a";
    for (int i = 0; i < suffixes; ++i) text += ".b";
    text += '.';
    const auto fault = text.size();
    for (int i = 0; i < suffixes; ++i) text += ".b";
    const auto r = parser().parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && !r.diagnostics.empty());
    for (const cursiv::ParseDiagnostic& d : r.diagnostics)
      CHECK(d.kind != Deleted && d.end <= fault);
  }
}

// Each level reads its block by either of two rules and goes on alike: the
// first rule is elected at each level, and the readings that part there meet
// again, so a level costs no more than the levels it closes.
void readings_that_part_at_each_level_meet_again() {
  const Entry levels{"levels:"};
  const auto deep = [](int depth) {
    std::string text;
    for (int i = 0; i < depth; ++i) text += "r {} ";
    return text + "r e";
  };
  const auto nested = [](int depth) {
    return [=](const ast::Level& n) {
      int firsts = 0;
      const ast::Level* at = &n;
      for (; at->next != nullptr; at = at->next)
        firsts += at->first != nullptr && at->second == nullptr;
      return firsts == depth && at->first == nullptr && at->second == nullptr;
    };
  };
  tree<ast::Level>(levels, deep(4), nested(4));
  CHECK(steps(levels.source(deep(16))) < 5 * steps(levels.source(deep(8))));
  // A missing innermost level completes through the open stack.
  std::string open = deep(128);
  open.resize(open.size() - 4);
  const std::string source = levels.source(open);
  const auto r = parser().parse(source, cursiv::kNoCancel);
  const auto* root = exactly<ast::Level>(r);
  CHECK(r.accepted && root != nullptr && nested(128)(*root));
  CHECK(!r.diagnostics.empty() && r.diagnostics[0].kind == Inserted &&
        r.diagnostics[0].begin == source.size() &&
        r.diagnostics[0].end == source.size());
  CHECK(recovered(levels, open) ==
        std::vector<Range>(2, {open.size(), open.size()}));
}

// A token refused only below every level is asked about once at each, not once
// down each way the readings that part there go on.
void a_token_refused_below_the_levels_costs_their_number() {
  const Entry levels{"refusedlevels:"};
  const auto deep = [&](int depth, std::string_view end) {
    std::string text;
    for (int i = 0; i < depth; ++i) text += "r {} ";
    return levels.source(text + "r e" + std::string(end));
  };
  for (const std::string_view end : {"++!", " ++;"}) {
    const std::string source = deep(4, end);
    CHECK(parser().parse(source, cursiv::kNoCancel).diagnostics.empty());
    CHECK(steps(deep(16, end)) < 5 * steps(deep(8, end)));
  }
  const std::string text = deep(24, "").substr(levels.prefix.size());
  const auto begin = std::chrono::steady_clock::now();
  CHECK(offered(levels, text, text.size()) == Words{"+", "-"});
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::milliseconds(500 * support::kSlowdown));
}

void a_rule_that_only_tests_the_gap_builds_a_node() {
  tree<ast::Stated>({"splitline:"}, "a\nb",
                    [](const ast::Stated& n) { return n.body.size() == 1; });
  expect({"splitline:"}, "a b", false);
}

// A text behind a many opens before its first token the levels it closes:
// reading it costs its length, and a repair or a caret there comes to an end.
void a_text_behind_a_many_closes_the_levels_it_opens() {
  const Entry behind{"behind:"};
  tree<ast::Stated>(behind, "c c a d d d", [](const ast::Stated& n) {
    return n.body.size() == 3 && n.body[0]->name == "c" &&
           n.body[1]->name == "c" && n.body[2]->body.size() == 1 &&
           n.body[2]->body[0]->body.size() == 1 &&
           n.body[2]->body[0]->body[0]->name == "a";
  });
  const auto closed = [&](int levels) {
    std::string text = "c a";
    for (int i = 0; i < levels; ++i) text += " d";
    return behind.source(text);
  };
  CHECK(steps(closed(16)) < 3 * steps(closed(8)));
  repaired<ast::Stated>(behind, "c a d d e", {{Deleted, 8, 9}});
  CHECK(offered(behind, "c a", 3) == Words{"d"});
}

// A name is no number and no capitalised word, whatever its length; one that
// only begins as either is a name.
void a_condition_before_a_name_reads_all_of_it() {
  const Entry name{"unboundedname:"};
  for (const std::string_view text : {"abc", "Abc9", "12x"})
    tree<ast::List>(name, text, [=](const ast::List& n) {
      return n.items.size() == 1 && n.items[0] == text;
    });
  tree<ast::List>(name, "abc 12x Abc9",
                  [](const ast::List& n) { return n.items.size() == 3; });
  for (const std::string_view text : {"12", "Abc", "abc 12"})
    expect(name, text, false);
}

// Each word's condition reads to the end of the text, which a parse reads once.
void a_condition_that_reads_far_costs_its_length() {
  const Entry ended{"endedahead:"};
  const auto words = [&](int count) {
    std::string text;
    for (int i = 0; i < count; ++i) text += "a ";
    return text + ";";
  };
  tree<ast::List>(ended, words(64),
                  [](const ast::List& n) { return n.items.size() == 64; });
  CHECK(steps(ended.source(words(2048))) <
        3 * steps(ended.source(words(1024))));
}

// A fault behind many choices has little of the text read again, and no choice
// read ahead twice.
void a_fault_behind_choices_costs_a_few_parses() {
  std::string text = "blocks:a { ";
  for (int choice = 0; choice < 24; ++choice) {
    for (int word = 0; word < 400; ++word) text += "b ";
    text += "? a { } { } ";
  }
  const auto cost = [](const std::string& read, engine::Exit end) {
    Run run{cursiv::Cst(read)};
    engine::reserve_for(run.builder.stream(), read.size());
    CHECK(engine::run(run.machine, true) == end);
    return run.machine.explored;
  };
  const auto once = cost(text + "}", engine::Exit::accepted);
  CHECK(once > 0 && cost(text + "} }", engine::Exit::refused) < 3 * once);

  const std::string stars = "stars:a" + std::string(80, '*') + " a ~ ;";
  Run whole{cursiv::Cst(stars)}, ahead{cursiv::Cst(stars)};
  CHECK(engine::run(whole.machine, true) == engine::Exit::refused &&
        engine::run(ahead.machine) == engine::Exit::refused &&
        whole.machine.explored <= ahead.machine.explored);
}

// An arm whose own test fails is left out with no reading ahead.
void a_test_tells_the_arms_apart() {
  constexpr std::string_view kText = "braced:go go";
  Run run{cursiv::Cst(kText)};
  engine::reserve_for(run.builder.stream(), kText.size());
  CHECK(engine::run(run.machine, true) == engine::Exit::accepted);
  CHECK(run.machine.explored == 0);
}

// Each block is first read as its name's, which the end of the outer one
// refuses: a level costs no more than the levels it holds.
void nested_blocks_cost_their_depth() {
  constexpr int kDepth = 24;
  std::string text;
  for (int i = 0; i < kDepth; ++i) text += "? a { ";
  for (int i = 0; i < kDepth; ++i) text += "} ";
  const auto begin = std::chrono::steady_clock::now();
  tree<ast::Stated>({"blocks:"}, text, [](const ast::Stated& n) {
    int levels = 0;
    for (const ast::Stated* at = &n; at != nullptr; ++levels) {
      if (at->body.size() != 2 || !at->body[0]->body.empty()) return false;
      at = at->body[1]->body.empty() ? nullptr : at->body[1]->body[0];
    }
    return levels == kDepth;
  });
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::milliseconds(500 * support::kSlowdown));
}

// A keyword with a letter left out or written wrong is read as itself, though
// other keywords of the same first letter come before it.
void a_misspelt_keyword_is_found_among_its_neighbours() {
  const Entry faultEdges{"faultedges:"};
  tree<ast::First>(faultEdges, "i64");
  tree<ast::Second>(faultEdges, "include");
  repaired<ast::Second>(faultEdges, "iclude", {{Replaced, 0, 6}});
  repaired<ast::Second>(faultEdges, "ixclude", {{Replaced, 0, 7}});
  // A letter past ASCII is one letter wrong.
  repaired<ast::First>(faultEdges, "ï64", {{Replaced, 0, 4}});
  repaired<ast::Second>(faultEdges, "inclüde", {{Replaced, 0, 8}});
  // Any letter but its own is wrong, whatever bytes the two share.
  for (const std::string_view text : {"dΩbut", "døbut"})
    repaired<ast::Second>(faultEdges, text, {{Replaced, 0, 6}});
  repaired<ast::Second>(faultEdges, "d字but", {{Replaced, 0, 7}});
  CHECK(recovered(faultEdges, "dΩbux") == recovered(faultEdges, "døbux"));
}

// The mark is read again as two where no arm takes it whole, however much text
// was read twice before it.
void a_mark_is_read_as_its_arm_reads_it_whatever_stands_before() {
  for (const std::size_t names : {0, 3, 1100, 5000}) {
    std::string text = "{";
    for (std::size_t i = 0; i < names; ++i) text += " a";
    tree<ast::Wons>({"sharedmark:"}, text + " ? P b >>Z",
                    [](const ast::Wons& n) {
                      return n.all.size() == 2 && n.all[1]->name == "P";
                    });
  }
}

// A block that lost its heading gets one whole, and loses none of its tokens.
void a_missing_heading_is_inserted() {
  CHECK(recovered({"headed:"}, "Y Z } block b { X }.") ==
        std::vector<Range>{{0, 0}, {0, 0}, {0, 0}});
  // One brace too many costs less than a heading.
  CHECK(recovered({"headed:"}, "block a { X } Y Z } block b { X }.") ==
        std::vector<Range>{{12, 13}});
}

// No mark is invented to read the rest of the text as one token.
void a_stray_brace_leaves_the_statements_after_it() {
  tree<ast::Doc>({"scripted:"}, "<?a; ?>b;\nc;");
  repaired<ast::Doc>({"scripted:"}, "<?a;\n}\nb;\nc;", {{Deleted, 5, 6}});
  tree<ast::Doc>({"islands:"}, "<?a; ?>x<?d;");
  repaired<ast::Doc>({"islands:"}, "<?a;\n}\nb;\nc; ?>x<?d;",
                     {{Deleted, 5, 6}});
  repaired<ast::Doc>({"islands:"}, "<?a; } b; c; ?>x<?d;", {{Deleted, 5, 6}});
}

// A rule ends on a test that names the next token: misspelt, it is read as the
// keyword, and left out, it is inserted where the rule after the test reads it.
void one_edit_mends_the_token_a_test_names() {
  tree<ast::Doc>({"namedahead:"}, "a then b");
  repaired<ast::Doc>({"namedahead:"}, "a thn b", {{Replaced, 2, 5}});
  tree<ast::Doc>({"namedahead:"}, "@ on b");
  repaired<ast::Doc>({"namedahead:"}, "@ zzz b", {{Replaced, 2, 5}});
  tree<ast::Doc>({"insertedahead:"}, "a . b;");
  repaired<ast::Doc>({"insertedahead:"}, "a b;", {{Inserted, 1, 1, "."}});
}

void two_implied_tokens_stand_at_one_place() {
  const Entry pair{"impliedpair:"};
  expect(pair, "loop\nx", true);
  expect(pair, "loop:;x", true);
  expect(pair, "loop:x", false);
  expect(pair, "loop x", false);
}

// A statement begins on its own line: after `go` on the same line, `go` can
// only be the name it takes, unless a repair ends the statement between them.
void a_keyword_is_a_name_where_no_statement_begins() {
  const Entry braced{"braced:"};
  tree<ast::Doc>(braced, "go go");
  tree<ast::Doc>(braced, "{ go go }\ngo\ngo go\na");
  repaired<ast::Doc>(braced, "go go a", {{Inserted, 2, 2, ";"}});
}

void a_repair_keeps_statements_in_their_block() {
  const Entry braced{"braced:"};
  tree<ast::Doc>(braced, "{ a\n go b }");
  // Two statements on one line are parted by a semicolon, which costs no more
  // than a brace that would close the block early.
  repaired<ast::Doc>(braced, "{ a b\n  c\n  d\n}", {{Inserted, 3, 3, ";"}});
  repaired<ast::Doc>(braced, "{ a b\n  c\n  d e\n}",
                     {{Deleted, 4, 5}, {Inserted, 13, 13, ";"}});
  // A block the text leaves open is closed at its end.
  repaired<ast::Doc>(braced, "{\n  go a\n  b", {{Inserted, 12, 12, "}"}});
}

// An implied token is left out only where the text says so: a token invented
// after a statement costs as much as the semicolon, and twenty open blocks
// repair well within the bound, every statement kept.
void open_blocks_repair_within_the_bound() {
  std::string source = "braced:";
  for (int i = 0; i < 20; ++i) source += "{a ";
  for (int i = 0; i < 20; ++i) source += "~ ";
  const auto r = parser().parse(source, cursiv::kNoCancel);
  CHECK(r.accepted && std::ranges::none_of(r.diagnostics, [](const auto& d) {
          return d.kind == Bounded || d.kind == Deleted;
        }));
}

// A field invented before a value past the last part completes nothing of the
// text, so its tokens are not free: the search does not wander through every
// field it could invent.
void a_value_past_the_last_part_is_dropped() {
  const std::string source = "slots:{ o ka kb kc kd a optional = \"x\" }";
  const auto r = parser().parse(source, cursiv::kNoCancel);
  CHECK(r.accepted && r.value != nullptr && r.diagnostics.size() == 1 &&
        r.diagnostics[0].kind != Bounded &&
        r.diagnostics[0].begin == source.find('='));
}

// A test past the token in hand reads an inserted token as itself: the text cut
// after the postfix name is closed.
void a_test_reads_the_token_a_repair_inserts() {
  tree<ast::Doc>({"postfixed:"}, "(a b);");
  repaired<ast::Doc>({"postfixed:"}, "(a b", {{Inserted, 4, 4}});
}

// Thirty tokens missing deep in a production of nine hundred symbols are one
// run of insertions, cheaper than three apart in the other branch, though more
// than five hundred tokens still complete the text.
void a_long_run_of_insertions_is_one_edit() {
  std::string text;
  for (int i = 0; i < 270; ++i) text += "x ";
  text += ";";
  for (int i = 0; i < 600; ++i) text += " n";
  repaired<ast::Doc>({"longrun:"}, text, {{Inserted, 539, 539}});
}

// A comment left open at the end is read as one and the brace inserted, over
// however many lines and whatever mode reaches it: a name invented before it
// would leave more to insert, at the end or on the next lines.
void a_comment_left_open_is_read_as_one() {
  const Entry divided{"divided:"};
  for (const std::string& text :
       {std::string("{ a ; /* b"), std::string("{ a ; /* b\nb\nb"),
        "{ a ; /* " + std::string(1 << 18, 'b')})
    repaired<ast::Doc>(divided, text, {{Replaced, 6, text.size()}});
  // A brace that ends the text closes the block.
  std::string lines = "{ a ; /* b";
  for (int i = 0; i < 1 << 18; ++i) lines += "\n}";
  repaired<ast::Doc>(divided, lines, {{Replaced, 6, lines.size() - 2}});
}

// A `/` is read by the byte behind it: an operator before a name, a comment
// before a `*`. The walk reads it where the text or a watched stretch ends.
void a_slash_is_read_by_the_byte_behind_it() {
  const Entry divided{"divided:"};
  const auto parsed = [&](std::string_view text,
                          const cursiv::CancellationToken& stop) {
    // The text ends where its buffer does.
    const std::string source = divided.source(text);
    const std::vector<char> exact(source.begin(), source.end());
    return parser().parse({exact.data(), exact.size()}, stop);
  };
  CHECK(clean(parsed("{ a/b ; a / b ; a/*c*/ ; a/ *b ; a/**//b ; a//**/b ; }",
                     cursiv::kNoCancel)));
  const auto ended = parsed("{ a/", cursiv::kNoCancel);
  CHECK(ended.accepted && ended.diagnostics.size() == 1 &&
        ended.diagnostics[0].kind == Inserted &&
        ended.diagnostics[0].begin == divided.source("{ a/").size());
  constexpr std::size_t kStretch = std::size_t{1} << 20;
  std::stop_source stop;
  for (const std::string_view tail : {"/b ; }", "/*c*/ ; }", "/ *b ; }"})
    for (const std::size_t at : {kStretch - 2, kStretch - 1, kStretch}) {
      std::string text = "{ a";
      text.append(at - divided.prefix.size() - text.size(), ' ');
      CHECK(clean(parsed(text + std::string(tail), stop.get_token())));
    }
}

// Stars read many ways up to a fault at the end: a repair out of work follows
// the reading that read furthest and drops the text at the fault.
void a_repair_out_of_work_follows_the_furthest_reading() {
  for (const std::size_t n : {40, 80}) {
    const std::string stars = "a" + std::string(n, '*');
    const std::string source = "stars:" + stars + " a ~ ;";
    const auto r = parser().parse(source, cursiv::kNoCancel);
    const auto fault = source.find('~');
    CHECK(r.accepted && std::ranges::any_of(r.diagnostics, [&](const auto& d) {
            return (d.kind == Deleted || d.kind == Replaced) &&
                   d.begin == fault;
          }));
    for (const auto& d : r.diagnostics)
      CHECK(d.kind != Deleted || d.begin >= fault);
    // Out of work at the end of the text, it still finds what closes the lines.
    const std::string lines = "starlines:" + stars + " a ~";
    CHECK(parser().parse(lines, cursiv::kNoCancel).accepted);
  }
  // Up to a keyword misspelt as a name, out of work at the split the stars part
  // at, a way back to the word follows that reading too.
  for (const std::size_t n : {20, 40}) {
    const std::string source =
        "misspeltstars:a" + std::string(n, '*') + " dnoe";
    const auto r = parser().parse(source, cursiv::kNoCancel);
    CHECK(r.accepted && exactly<ast::Doc>(r) != nullptr &&
          std::ranges::any_of(r.diagnostics, [&](const auto& d) {
            return d.kind == Replaced && d.begin == source.find("dnoe");
          }));
    for (const std::string& longer : {source + " *", source + " * a"}) {
      const auto more = parser().parse(longer, cursiv::kNoCancel);
      CHECK(more.accepted && exactly<ast::Doc>(more) != nullptr);
    }
  }
}

void a_run_of_insertions_costs_one_edit() {
  // `alpha gamma` is inserted rather than `tango` read as `tangy`.
  repaired<ast::Doc>({"deferred:"}, "tango x x x", {{Inserted, 0, 0}});
  // Of two runs that cost alike, the shorter: `papa sierra`.
  repaired<ast::Doc>({"tiedrun:"}, "victor x x x", {{Inserted, 0, 0}});
  CHECK(recovered({"tiedrun:"}, "victor x x x") ==
        std::vector<Range>(2, {0, 0}));
}

// A line break starts at its first byte: a string left open ends before a
// `\r\n` as before a `\n`, and a comment left open counts a `\r\n` as one line
// end.
void a_line_break_starts_at_its_first_byte() {
  for (const std::string eol : {"\n", "\r\n"}) {
    repaired<ast::Doc>({"linebreaks:"}, "x = \"ab + c;" + eol + "y = d;",
                       {{Replaced, 4, 11}});
    repaired<ast::Doc>({"linebreaks:"},
                       "x = y; /* c" + eol + "@" + eol + "z = w;",
                       {{Replaced, 7, 12 + eol.size()}});
  }
}

// A string left open ends before the one behind it on the line, a quote too
// many goes alone, and one left open does not take the lines up to the next.
void a_faulty_quote_costs_one_repair() {
  repaired<ast::Doc>({"linebreaks:"}, "x = \"ab; y = \"cd\";\nz = \"ef\";",
                     {{Replaced, 4, 7}});
  repaired<ast::Doc>({"linebreaks:"}, "x\" = \"ab\";\ny = d;",
                     {{Deleted, 1, 2}});
  repaired<ast::Doc>({"longtexts:"}, "x = ab';\ny = c;\nz = 'd';\nw = e;",
                     {{Replaced, 6, 7}});
}

// The words of a long line leave the search enough to end the comment there.
void a_comment_left_open_ends_with_its_long_line() {
  std::string line = "a=/* ";
  for (int i = 0; i < 6000; ++i) line += "b c ";
  repaired<ast::Doc>({"linebreaks:"}, line + "\nc=d;e=f;",
                     {{Replaced, 2, line.size()}});
}

// A gap beside a token a repair invents holds: the names `go` takes are
// inserted at the end of the text.
void a_gap_beside_an_inserted_token_holds() {
  expect({"apart:"}, "go a b", true);
  for (const std::string_view text : {"apart:go a", "apart:go"})
    CHECK(cursiv::test::expectValidTree(parser(), text).accepted);
}

void an_election_reads_the_condition_of_each_arm() {
  const Entry elected{"elected:"};
  tree<ast::First>(elected, "1 if;");
  tree<ast::Second>(elected, "1 if:");
  won(elected, "2 if", "if", "");
  won(elected, "2 iff", "", "iff");
  won(elected, "3 if(", "if", "");
  won(elected, "3 if (", "", "if");
  tree<ast::Tally>(elected, "4 if if", [](const ast::Tally& n) {
    return n.turns.size() == 2 && !n.tail;
  });
  // A split keeps the reading whose condition gives the token back to the
  // text, or fails and reads it otherwise, however far the others part.
  won(elected, "7 if . . . ?", "", "if");
  won(elected, "7 if . . . !", "if", "");
  won(elected, "8 x++?", "", "x");
  won(elected, "8 x ++ (;", "x", "");
  won(elected, "8 x ++ (: . . . !", "", "x");
  won(elected, "8 x ++ (: . . . ?", "x", "");
  won(elected, "9 x + ab . . . ?", "", "x");
  won(elected, "9 x + ab . . . !", "x", "");
  const Entry narrowed{"narrowedcondition:"};
  expect(narrowed, "1 = + ; . . . !", true);
  expect(narrowed, "1 = #foo + ; . . . !", true);
  expect(narrowed, "1 = #foo + ; . . . ?", true);
}

void an_election_is_made_before_repairs_and_conversions() {
  const Entry elected{"elected:"};
  // Both repairs cost two edits. Only the second branch keeps the final '!'.
  repaired<ast::Second>(elected, "6 1 2 3 stpo !",
                        {{Inserted, 1, 1, "right"}, {Inserted, 3, 3, ":"}});
  // A token a repair inserts is the terminal it names, though others read the
  // same text: the text cut after `1` ends with one.
  repaired<ast::Second>(elected, "1", {{Inserted, 1, 1}});
  // A refused conversion is reported and no other reading is tried.
  repaired<ast::Kept>(elected, "5 if", {{ConversionError, 2, 4}},
                      [](const ast::Kept& n) { return n.value == "kept"; });
}

void a_literal_ranks_before_a_name() {
  const Entry literalsRank{"literalsrank:"};
  won(literalsRank, "if", "if", "");
  won(literalsRank, "while", "while", "");
  won(literalsRank, "iff", "", "iff");
  const Entry refuses{"literalsrankrefuses:"};
  expect(refuses, "if", false);
  expect(refuses, "if;", true);
  expect(refuses, "x", true);
  const Entry literalConditionRank{"literalconditionrank:"};
  won(literalConditionRank, "if;", "if", "");
  won(literalConditionRank, "if ;", "", "if");
  won(literalConditionRank, "x;", "", "x");
  won({"endrank:"}, "if", "if", "");
  won({"endrank:"}, "iff", "", "iff");
  for (const std::string lead : {"", "<", ">", "="}) {
    won({"mixedrefused:"}, lead + "if;", "if", "");
    won({"mixedrefused:"}, lead + "x;", "", "x");
  }
  won({"mixedleading:"}, "if;", "if", "");
  won({"mixedleading:"}, "x;", "", "x");
  won({"literalbesideguard:"}, "if", "if", "");
  won({"literalbesideguard:"}, "iff", "", "iff");
}

void a_literal_ranks_before_a_terminal_that_mixes_both() {
  const Entry mixedRank{"mixedrank:"};
  pick(mixedRank, "if(", "if", "");
  pick(mixedRank, "x(", "", "x");
  expect(mixedRank, ":{", true);
  expect(mixedRank, ":A", true);
  repaired<ast::Pick>(mixedRank, ":(", {{Replaced, 1, 2}});
  CHECK(recovered(mixedRank, ":(") == std::vector<Range>{{1, 1}, {1, 2}});
}

void terminals_of_one_rank_go_by_the_order_of_the_arms() {
  pick({"conditionedrank:"}, "if;", "if", "");
  pick({"conditionedrank:"}, "if:", "if", "");
  pick({"conditionedrankswapped:"}, "if;", "", "if");
  pick({"conditionedrankswapped:"}, "if:", "", "if");
  won({"patternstie:"}, "if", "if", "");
  won({"patternstieswapped:"}, "if", "", "if");
}

void trivia_gives_way_to_what_the_state_reads() {
  won({"keywordtrivia:"}, "if", "", "if");
  won({"keywordtrivia:"}, "iff", "", "iff");
  won({"literaltrivia:"}, "if", "", "if");
  won({"literaltrivia:"}, "iff", "", "iff");
  won({"conditionedtrivia:"}, "if;", "", "if");
  won({"guardedliteral:"}, "if;", "if", "");
  won({"guardedliteral:"}, "if(", "", "if");
  expect({"fallbackkeyword:"}, "x/**/", true);
  expect({"fallbackkeyword:"}, "x/", true);
}

// The lexer tries what the readings take, not what the state merged from its
// callers would: `TEXT` is no competitor of `.` where a path is a key.
void the_lexer_tries_what_the_readings_take() {
  const Entry merged{"mergedlookahead:"};
  expect(merged, "a.b", true);
  expect(merged, "a.b: [@c.d e.f]", true);
  // A caret reads the path as the parse does, behind it and in what is typed
  // there.
  for (std::size_t at = 1; at <= 4; ++at)
    CHECK(!offered(merged, " a.b", at).empty());
  CHECK(offered(merged, " a.b", 3) == Words{"ID"});
}

void a_keyword_is_read_where_it_is_expected() {
  const Entry expectedKeyword{"expectedkeyword:"};
  won(expectedKeyword, "REM ; REM junk\nabc", "REM", "abc");
  won(expectedKeyword, "1REM ; REM junk\nabc", "REM", "abc");
  won(expectedKeyword, "2REM ; REM junk\nabc", "REM", "abc");
  won(expectedKeyword, "3REM ; REM junk\nabc", "REM", "abc");
  won(expectedKeyword, "3? ; abc", "?", "abc");
  // Beyond ASCII too, where `ÿ` and `Ÿ` start on different bytes.
  const Entry foldedKeyword{"foldedkeyword:"};
  won(foldedKeyword, "HAŸ ; haÿ junk\nabc", "HAŸ", "abc");
  won(foldedKeyword, "Haÿ ; abc", "Haÿ", "abc");
  expect(foldedKeyword, "haÿ ; HAŸ", false);
  expect(foldedKeyword, "HAY ; abc", false);
}

// What may replace `text` from its second byte up to `resume`: the member a
// terminal fills, or else its spellings.
std::vector<std::string_view> guarded_offers(std::string_view text,
                                             cursiv::TextOffset resume) {
  const Entry guarded{"caretguards:"};
  const std::string source = guarded.source(text);
  const auto parsed = parser().parse(source, cursiv::kNoCancel);
  CHECK(clean(parsed));
  const auto prefix = static_cast<cursiv::TextOffset>(guarded.prefix.size());
  std::vector<cursiv::NextFeature> next;
  parser().nextFeaturesAt(parsed.cst(), prefix + 1, prefix + resume, next,
                          cursiv::kNoCancel);
  std::vector<std::string_view> out;
  for (const auto& f : next) {
    if (!f.propertyName().empty())
      out.push_back(f.propertyName());
    else
      for (auto word : parser().getGrammar().terminalSpellings(f.feature))
        out.push_back(word);
  }
  std::ranges::sort(out);
  return out;
}

void a_caret_is_offered_what_the_guards_before_it_let_stand() {
  using Offers = std::vector<std::string_view>;
  CHECK((guarded_offers("x;", 2) == Offers{"!!", ";"}));
  CHECK((guarded_offers("x!!", 3) == Offers{"!!", ";"}));
  won({"caretguards:"}, "p!b+", "", "!b+");
  CHECK((guarded_offers("@12;", 3) == Offers{"token"}));
  CHECK((guarded_offers("@aa:", 3) == Offers{"name", "token"}));
}

void a_word_is_read_by_the_arm_its_mark_ends() {
  tree<ast::Arms>({"arms:"}, "abc:", [](const ast::Arms& n) {
    return n.name == "abc" && n.low.empty();
  });
  tree<ast::Arms>({"arms:"}, "abc;", [](const ast::Arms& n) {
    return n.low == "abc" && n.name.empty();
  });
}

void a_field_is_told_from_a_word_by_its_operator() {
  const Entry fields{"fields:"};
  // Each clause: conjunction, modifier, field, operator, value.
  using Row = std::array<std::string_view, 5>;
  const auto query = [&](std::string_view text, std::vector<Row> rows,
                         std::source_location at =
                             std::source_location::current()) {
    tree<ast::Query>(
        fields, text,
        [&](const ast::Query& n) {
          return std::ranges::equal(n.clauses, rows, {},
                                    [](const ast::Clause* c) {
                                      return Row{c->conjunction, c->modifier,
                                                 c->field, c->op, c->value};
                                    });
        },
        at);
  };
  query("foo*", {{"", "", "", "", "foo*"}});
  query("foo:bar", {{"", "", "foo", ":", "bar"}});
  query("age<18", {{"", "", "age", "<", "18"}});
  query("a OR b AND c", {{"", "", "", "", "a"},
                         {"OR", "", "", "", "b"},
                         {"AND", "", "", "", "c"}});
  query("+foo -bar", {{"", "+", "", "", "foo"}, {"", "-", "", "", "bar"}});
  expect(fields, "18:x", false);
}

// The run of children crosses a cancellation check during the fill.
void a_long_list_of_nodes_is_filled_in_order() {
  constexpr std::size_t count = (1u << 16) + 1;
  std::string source = "fields:";
  for (std::size_t i = 0; i < count; ++i) source += i % 2 ? " 1" : " 2";
  const auto parsed = parser().parse(source, cursiv::kNoCancel);
  const auto* root = exactly<ast::Query>(parsed);
  CHECK(clean(parsed) && root && root->clauses.size() == count);
  for (std::size_t i = 0; i < count; ++i) {
    const auto* clause = root->clauses[i];
    CHECK(clause && clause->parent == root &&
          clause->value == (i % 2 ? "1" : "2") &&
          parsed.cst()[clause->cstNodeId].holdsNode());
  }
}

// A branch, or an optional item, that reads what an earlier one reads is
// dropped: each case reads as the rule written without it.
void a_branch_that_reads_what_an_earlier_one_reads_is_dropped() {
  const Entry twins{"twins:"};
  const auto unchanged = [&](const std::string& twin, const std::string& text) {
    const std::string with = twins.source(twin + ' ' + text);
    const std::string without = twins.source(twin + ". " + text);
    const auto a = parser().parse(with, cursiv::kNoCancel);
    const auto b = parser().parse(without, cursiv::kNoCancel);
    const auto* x = exactly<ast::Won>(a);
    const auto* y = exactly<ast::Won>(b);
    const bool ok = clean(a) && clean(b) && x != nullptr && y != nullptr &&
                    x->token == y->token && x->name == y->name;
    if (!ok)
      std::printf("[%s]: reads unlike the rule without its twin\n",
                  with.c_str());
    CHECK(ok);
  };
  for (const char* id : {"1", "2", "3", "4"}) unchanged(id, "x");
  unchanged("4", "x;");
  for (const char* text : {"", "x", "x y"}) unchanged("5", text);
  won(twins, "2 x", "x", "");
  won(twins, "3 x", "x", "");
  won(twins, "4 x", "x", "");
  won(twins, "5 x", "x", "");
  won(twins, "5 x y", "x", "y");
  won(twins, "6 x;", "x", "");
  won(twins, "6 x", "", "x");
  // A text both branches read goes to the first; the rest to the second.
  won(twins, "7 x", "x", "");
  won(twins, "7 x;", "", "x");
}

void a_separator_stands_between_two_items() {
  const auto count = [](std::size_t want) {
    return [=](const ast::List& n) {
      return n.items.size() == want &&
             std::ranges::all_of(
                 n.items, [](std::string_view item) { return item == "a"; });
    };
  };
  const Entry separated{"separated:"};
  tree<ast::List>(separated, "", count(0));
  tree<ast::List>(separated, "a , a", count(2));
  std::string text = "a";
  for (unsigned i = 0; i < 256; ++i) text += ",a";
  tree<ast::List>(separated, text, count(257));
  expect(separated, ",", false);
  expect(separated, "a ,", false);
  const Entry trailing{"trailing:"};
  tree<ast::List>(trailing, "", count(0));
  tree<ast::List>(trailing, "a", count(1));
  tree<ast::List>(trailing, "a,", count(1));
  tree<ast::List>(trailing, "a , a ,", count(2));
  expect(trailing, ",", false);
  expect(trailing, "a,,", false);
  expect(trailing, ",a", false);
  const Entry leading{"leading:"};
  tree<ast::List>(leading, "", count(0));
  tree<ast::List>(leading, "a , a", count(2));
  tree<ast::List>(leading, ", a , a", count(2));
  expect(leading, ",", false);
  expect(leading, ",,a", false);
  expect(leading, "a,", false);
  const Entry both{"both ends:"};
  tree<ast::List>(both, "", count(0));
  tree<ast::List>(both, "a", count(1));
  tree<ast::List>(both, ", a , a ,", count(2));
  expect(both, ",", false);
  expect(both, ",,", false);
}

void a_shared_first_rule_is_read_as_its_arm_reads_it() {
  tree<ast::S>({"grouped:"}, "x y z", [](const ast::S& n) {
    return n.a != nullptr && n.a->letters.size() == 2 && n.b == nullptr &&
           n.c != nullptr;
  });
  tree<ast::S>({"repeated:"}, "x y z", [](const ast::S& n) {
    return n.a != nullptr && n.a->letters.size() == 1 && n.b != nullptr &&
           n.b->letters.size() == 2 && n.c == nullptr;
  });
}

void the_first_option_that_reads_the_text_is_present() {
  tree<ast::S>({"options:"}, "x;", [](const ast::S& n) {
    return n.a != nullptr && n.b == nullptr;
  });
  tree<ast::S>({"optionsswapped:"}, "x;", [](const ast::S& n) {
    return n.a == nullptr && n.b != nullptr;
  });
}

// The decision on the nested type comes first: it reads the `?`.
void a_nested_type_reads_its_option_first() {
  for (const Entry entry : {Entry{"nested:"}, Entry{"chosen:"}})
    tree<ast::Call>(entry, "( ) -> t ? . f", [](const ast::Call& n) {
      const auto* fn = cursiv::ast_cast<ast::Binary>(n.callee);
      const auto* right =
          fn != nullptr ? cursiv::ast_cast<ast::Binary>(fn->right) : nullptr;
      return fn != nullptr && fn->op == "->" && right != nullptr &&
             right->op == "?";
    });
  tree<ast::Call>({"looped:"}, "t ? . f", [](const ast::Call& n) {
    const auto* loop = cursiv::ast_cast<ast::Binary>(n.callee);
    return loop != nullptr && loop->op == "?";
  });
  tree<ast::Binary>({"merged:"}, "a : t ?", [](const ast::Binary& n) {
    const auto* type = cursiv::ast_cast<ast::Binary>(n.right);
    return n.op == ":" && type != nullptr && type->op == "?";
  });
  // The argument, the base of the outer fold, reads its own turns first.
  tree<ast::Call>({"inloop:"}, "@ a b . c", [](const ast::Call& n) {
    const auto* arg = cursiv::ast_cast<ast::Binary>(n.argument);
    return arg != nullptr && arg->op == ".";
  });
}

void the_first_arm_that_reads_the_text_wins_over_a_shared_prefix() {
  tree<ast::Call>({"ordered:"}, "t ? . ;", argument_is<ast::Name>);
  tree<ast::Call>({"inner:"}, "t ? . ;", argument_is<ast::Binary>);
  tree<ast::Call>({"optional:"}, "t ? . ;", argument_is<ast::Call>);
  tree<ast::Call>({"inoption:"}, "t ? . ;", argument_is<ast::Name>);
  tree<ast::Call>({"ingroup:"}, "t ? . ;", argument_is<ast::Call>);
  tree<ast::Call>({"counted:"}, "t ? ? ;", [](const ast::Call& n) {
    const auto* outer = cursiv::ast_cast<ast::Binary>(n.argument);
    return outer != nullptr &&
           cursiv::ast_cast<ast::Binary>(outer->left) != nullptr;
  });
  tree<ast::Call>({"present:"}, "t ? ;", argument_is<ast::Name>);
}

void a_scope_leaves_the_gaps_around_it_to_its_caller() {
  tree<ast::Call>({"opened:"}, "a : ?", calls_a_name);
  expect({"opened:"}, "a :", true);
  const Entry scoped{"scoped:"};
  expect(scoped, "a : ?!", true);
  expect(scoped, "a : ? !", false);
  expect(scoped, "a : .!", true);
  expect(scoped, "a : . !", false);
  const Entry closed{"closed:"};
  expect(closed, "a : ?? !", true);
  expect(closed, "a : ??. !", true);
  expect(closed, "a : ?.!", true);
  expect(closed, "a : ? ?!", false);
  expect(closed, "a : ? .!", false);
  tree<ast::Call>({"unless:"}, "a : ?", calls_a_name);
  expect({"unless:"}, "a :?", true);
  tree<ast::Call>({"unlessopt:"}, "a : ?", calls_a_name);
  expect({"unlessopt:"}, "a :", true);
  for (const Entry reopened : {Entry{"reopened:"}, Entry{"reopenedtwin:"}}) {
    expect(reopened, "a:$!", true);
    expect(reopened, "a :$ !", true);
    expect(reopened, "a:$? !", true);
    expect(reopened, "a:$ ?!", false);
  }
}

void a_rule_reads_the_trivia_of_the_scope_it_is_called_in() {
  expect({"unshared:"}, "a:~", false);
  expect({"unshared:"}, "a: ?", true);
  expect({"unshared:"}, "a:! #~", true);
  const Entry sharedRule{"sharedrule:"};
  expect(sharedRule, "a:", true);
  expect(sharedRule, "a: #", true);
  expect(sharedRule, "a:~", false);
  expect(sharedRule, "a:!$~", true);
  const Entry sharedToken{"sharedtoken:"};
  expect(sharedToken, "a:", true);
  expect(sharedToken, "a:~", true);
  expect(sharedToken, "a: ~", true);
  expect(sharedToken, "a:!$~", true);
  expect(sharedToken, "a:~~", false);
  const Entry reopenedRule{"reopenedrule:"};
  expect(reopenedRule, "a:$ .", true);
  expect(reopenedRule, "a:$# .", true);
  expect(reopenedRule, "a:$ #.", false);
  expect(reopenedRule, "a:! #", true);
  const Entry guardedRule{"guardedrule:"};
  expect(guardedRule, "a:$ .", true);
  expect(guardedRule, "a:$# .", true);
  expect(guardedRule, "a:$ #.", false);
  const Entry sharedTail{"sharedtail:"};
  expect(sharedTail, "a:$ ", true);
  expect(sharedTail, "a:$~", false);
  expect(sharedTail, "a:!$~", true);
  expect(sharedTail, "a:!$#~", true);
  expect(sharedTail, "a:$ #", false);
  const Entry sharedClose{"sharedclose:"};
  expect(sharedClose, "a:$~", false);
  expect(sharedClose, "a:!$~.", true);
  expect(sharedClose, "a:!$ .", true);
}

// Trivia the gap before the end does not pass is dropped as a lexer's fault,
// and the tree is kept.
void the_gap_before_the_end_passes_the_trivia_of_its_scope() {
  const auto dropped = [](const Entry& entry, std::string_view text,
                          std::source_location at =
                              std::source_location::current()) {
    repaired<ast::Name>(
        entry, text, {{Deleted, text.size() - 1, text.size()}},
        [](const ast::Name& n) { return n.name == "a"; }, at);
  };
  const Entry sharedEnd{"sharedend:"};
  dropped(sharedEnd, "a:$~");
  expect(sharedEnd, "a:$ #", true);
  expect(sharedEnd, "a:!$~", true);
  expect(sharedEnd, "a:!$ #~", true);
  const Entry closedEnd{"closedend:"};
  expect(closedEnd, "a:#", true);
  expect(closedEnd, "a:# ", true);
  dropped(closedEnd, "a:#~");
  expect(closedEnd, "a:#~ ", false);
  const Entry endTest{"endtest:"};
  expect(endTest, "a: .", true);
  expect(endTest, "a:#~?", true);
  dropped(endTest, "a:~");
  dropped(endTest, "a:.~");
}

// Past a scope that reads nothing, the token that comes reads the trivia of the
// scope it comes in, kept or dropped.
void trivia_past_an_empty_scope_is_kept_as_its_own_scope_says() {
  using Offsets = std::vector<std::size_t>;
  const Entry keptTest{"kepttest:"};
  expect(keptTest, "a:#!.", false);
  CHECK(hidden(keptTest, "a:# .").empty());
  const Entry keptInner{"keptinner:"};
  expect(keptInner, "a:#!.$", false);
  CHECK(hidden(keptInner, "a:# !$") == Offsets{3});
  CHECK(hidden(keptInner, "a:#! $") == Offsets{4});
  const Entry keptEnd{"keptend:"};
  expect(keptEnd, "a:#!", false);
  CHECK(hidden(keptEnd, "a:# ") == Offsets{3});
  CHECK(hidden(keptEnd, "a:# .") == Offsets{3});
  CHECK(hidden(keptEnd, "a:#. ").empty());
}

void a_line_end_is_tested_beside_the_token_after_it() {
  const Entry mixedTest{"mixedtest:"};
  expect(mixedTest, "x: b", true);
  expect(mixedTest, "x: c", true);
  expect(mixedTest, "x: a", false);
  expect(mixedTest, "x:\na", true);
  const Entry fallback{"fallback:"};
  expect(fallback, "x:\nb c d", true);
  expect(fallback, "x:\nb e", true);
  expect(fallback, "x:\nb c x", false);
  const Entry tiedFallback{"tiedfallback:"};
  expect(tiedFallback, "x:\nb c d", true);
  expect(tiedFallback, "x:\nB c x", true);
  expect(tiedFallback, "x:\nb c x", false);
  const Entry tiedNext{"tiednext:"};
  expect(tiedNext, "x:\nb 1", true);
  expect(tiedNext, "x:\nB 2", true);
  expect(tiedNext, "x:\nb 2", false);
}

void each_turn_takes_the_first_arm_written() {
  for (const std::size_t size : {2, 3, 64, 65}) {
    const std::string text(size, 'a');
    for (const auto& [prefix, end] :
         {std::pair{"turn:", ""}, std::pair{"turnbeside:", ";"}})
      tree<ast::Turns>({prefix}, text + end, [size](const ast::Turns& n) {
        if (n.turns.size() != (size + 1) / 2) return false;
        for (std::size_t i = 0; i < n.turns.size(); ++i)
          if (n.turns[i]->letters.size() !=
              std::min<std::size_t>(2, size - 2 * i))
            return false;
        return true;
      });
    tree<ast::Turns>({"turnshortfirst:"}, text, [size](const ast::Turns& n) {
      return n.turns.size() == size &&
             std::ranges::all_of(n.turns, [](const auto* item) {
               return item->letters.size() == 1;
             });
    });
  }
}

// A repair and a caret list the words of a choice as the grammar writes them,
// however often each is used.
void the_words_of_a_choice_are_listed_as_written() {
  const auto spelled = [](cursiv::ElementId element) {
    return parser().getGrammar().terminalSpellings(element).front();
  };
  const std::string source = Entry{"wordchoice:"}.source("()");
  const auto r = parser().parse(source, cursiv::kNoCancel);
  CHECK(r.diagnostics.size() == 1);
  std::vector<std::string_view> words{spelled(r.diagnostics[0].element)};
  for (const cursiv::ElementId other : r.diagnostics[0].also)
    words.push_back(spelled(other));
  CHECK((words == std::vector<std::string_view>{"rare", "seldom", "often"}));
  std::vector<cursiv::NextFeature> next;
  const auto caret = static_cast<cursiv::TextOffset>(source.size() - 1);
  parser().nextFeaturesAt(r.cst(), caret, caret, next, cursiv::kNoCancel);
  words.clear();
  for (const cursiv::NextFeature& f : next) words.push_back(spelled(f.feature));
  CHECK((words == std::vector<std::string_view>{"rare", "seldom", "often"}));
}

// A name that alone is a whole text takes what may follow it where a repair
// puts a token before it.
void a_name_behind_an_inserted_token_is_followed() {
  caret_offers::check_offers(parser(), "a<|>;", {"(", ";"});
}

void a_gap_that_must_be_empty_refuses_a_blank() {
  expect({"tight:"}, "[name]", true);
  expect({"tight:"}, "[ name ]", false);
  expect({"adjacent:"}, ">>", true);
  expect({"adjacent:"}, "> >", false);
  for (const Entry call : {Entry{"attachedcall:"}, Entry{"attachedcallshared:"},
                           Entry{"attachedcallcalled:"}}) {
    won(call, "f();", "()", "");
    won(call, "f ();", "", "()");
    won(call, " f ();", "", "()");
  }
}

void a_token_ends_where_its_terminal_says() {
  expect({"closers:"}, "<a>x", true);
  expect({"closers:"}, "<a>y>x", false);
  expect({"longstring:"}, "[[x]]", true);
  expect({"longstring:"}, "[=[x]=]", true);
  expect({"longstring:"}, "[=[x]==]", false);
  expect({"split:"}, "ab", false);
  expect({"split:"}, "a b", true);
  expect({"split:"}, "ab c", true);
}

// `#(` ends the call loop only where the caller in hand reads it.
void a_longer_token_is_read_where_its_caller_takes_it() {
  const Entry longer{"callerlonger:"};
  for (const std::string_view text : {"a#(b)", "a #(b)", "a# (b)"})
    tree<ast::Program>(longer, text, statements("a(b);"));
  tree<ast::Program>(longer, "?a b#(c)", statements("a;b(c);"));
  tree<ast::Program>(longer, "?a #(b)", statements("a;b;"));
}

// Each parse reads its own token: `ab` is one where `ab` stands next, two where
// `a` does.
void parses_that_part_read_their_own_tokens() {
  const Entry many{"callermany:"};
  const Entry upToTwo{"uptotwo:"};
  for (const Entry shared : {many, upToTwo})
    for (const std::string_view text : {"xaxab", "xa xab", "xa xab y"})
      expect(shared, text, true);
  for (const std::string_view text : {"xaxa xab", "xaxaxab"}) {
    expect(many, text, true);
    expect(upToTwo, text, false);
  }
  // Before a `b`, a caret is offered `a` by the parse that reads it so, though
  // the other reads `ab` there.
  CHECK((offered(many, "xaxb", 3) == Words{"a", "ab"}));
  CHECK((offered({"twotokens:"}, "x q b", 4) == Words{"a", "ab"}));
}

// Both parses read the whole text: where their tokens differ, the lexer's
// choice elects, whatever the grammar's order.
void the_choice_of_the_lexer_elects_between_parses() {
  tree<ast::Second>({"twotokens:"}, "x q ab");
  tree<ast::Second>({"twotokensswapped:"}, "x q ab");
  tree<ast::First>({"keywordorname:"}, "x q if");
  tree<ast::Second>({"keywordorname:"}, "x q of");
  tree<ast::List>({"partsorname:"}, "ababbbabaa",
                  [](const ast::List& n) { return n.items[0] == "bbabaa"; });
  tree<ast::Binary>({"oneortwo:"}, "exjk;", [](const ast::Binary& n) {
    return n.left != nullptr &&
           cursiv::ast_cast<ast::OtherName>(n.left) == nullptr;
  });
  // Tokens that begin apart are no choice of the lexer: the grammar's order
  // elects.
  tree<ast::First>({"lineend:"}, "x q\na");
}

// A sign read as one terminal as a statement ends is read as another by the
// next statement, which still takes its first kind.
void a_token_in_hand_leaves_the_next_choice_open() {
  const auto second = [](bool other) {
    return [other](const ast::Program& n) {
      return n.statements.size() == 2 &&
             (cursiv::ast_cast<ast::OtherName>(n.statements[1]) != nullptr) ==
                 other;
    };
  };
  tree<ast::Program>({"signbetween:"}, "b==a", second(false));
  tree<ast::Program>({"signbetween:"}, "b.a", second(true));
}

void a_test_reads_the_text_of_the_token_in_hand() {
  tree<ast::Program>({"signtested:"}, "a=!:b", [](const ast::Program& n) {
    return n.statements.size() == 1;
  });
  expect({"signtested:"}, "a=.:b", false);
}

// Two lists that end apart are told by their first item that differs.
void a_list_is_chosen_by_its_first_item_that_differs() {
  for (const std::string_view text : {"[a, b", "x [a, b", "x [y [a, b"})
    tree<ast::Tally>({"endings:"}, text,
                     [](const ast::Tally& n) { return n.tail; });
}

void a_call_goes_on_over_a_line_end_and_after_a_member() {
  tree<ast::Program>({"calls:"}, "a\n(b)", statements("a(b);"));
  tree<ast::Program>({"calls:"}, "a\nb", statements("a;b;"));
  tree<ast::Program>({"runs:"}, "a\n", statements("a;"));
  tree<ast::Program>({"runs:"}, "a\nb;", statements("a;b;"));
  repaired<ast::Program>({"runs:"}, "a\nb", {{Inserted, 3, 3}});
  const Entry members{"membercalls:"};
  tree<ast::Program>(members, "f.g(x)", statements("f(g)(x);"));
  tree<ast::Program>(members, "f(x).g(y)", statements("f(x)(g)(y);"));
  tree<ast::Program>(members, "(f).g(x).h(y)", statements("f(g)(x)(h)(y);"));
  const Entry optional{"optionalmembers:"};
  tree<ast::Program>(optional, "f.g.h", statements("f(g)(h);"));
  tree<ast::Program>(optional, ".f.g h.i.j.k", statements("f;g;h(i)(j)(k);"));
}

// Empty nodes, regions crossing trivia and dropped tokens leave a tree whose
// spans nest and stay in order.
void every_repair_leaves_a_valid_tree() {
  for (const std::string_view text :
       {"tie: if", "trailing: \n",
        "turn: ", "calls: ", "callermany: ", "keywordtrivia: bc   ",
        "keywordtrivia:shared\n", "%% trailing:", "calls: a) ", "calls: a a }",
        "calls: a a\nb", "conditionedtrivia: a) ", "conditionedtrivia: ) a",
        "conditionedtrivia: a; b c"})
    cursiv::test::expectValidTree(parser(), text);
}

// The lexer chooses the keyword at each occurrence of a statement, whatever the
// statements before it read.
void a_statement_reads_alike_wherever_it_stands() {
  repaired<ast::Stated>({"closedhead:"}, "b t module;", {{Inserted, 10, 10}});
  repaired<ast::Stated>(
      {"closedhead:"}, "b t module; b t module; b t module;",
      {{Inserted, 10, 10}, {Inserted, 22, 22}, {Inserted, 34, 34}});
}

// The next declaration is kept whether the closing quote is there or not, and
// where no quote was meant.
void a_faulty_quote_leaves_the_next_declaration() {
  const auto kept = [](const ast::Wons& n) {
    return n.all.size() == 2 && n.all.back()->name == "t";
  };
  repaired<ast::Wons>({"say:"}, "say s = =;\nsay t = value;",
                      {{Replaced, 8, 9}}, kept);
  repaired<ast::Wons>({"say:"}, "say s = 12\n34`;\nsay t = value;",
                      {{Inserted, 7, 7, "`"}}, kept);
  repaired<ast::Wons>({"say:"}, "say s = 7;\nsay t = value;",
                      {{Replaced, 8, 9}}, kept);
  // However long the text it opened.
  std::string words;
  for (int i = 0; i < 1000; ++i) words += "1 ";
  repaired<ast::Wons>({"say:"}, "say s = " + words + "`;\nsay t = value;",
                      {{Inserted, 7, 7, "`"}}, kept);
}

void a_test_of_the_token_in_hand_reads_no_text_ahead() {
  CHECK(steps("notpair !") == 0);
}

void run() {
  a_first_bound_may_be_left_out();
  an_arm_that_reads_nothing_comes_first();
  a_mark_left_out_at_the_end_is_inserted_there();
  a_repaired_tree_finds_each_leaf_from_its_first_byte();
  an_empty_record_waits_for_the_token_shifted();
  consecutive_deletions_share_their_prefix_until_a_token();
  a_keyword_ends_with_its_word();
  a_tie_goes_to_the_arm_written_first();
  a_misspelt_word_elects_the_statement_it_ends();
  a_token_too_many_after_a_split_is_deleted();
  a_misspelt_word_read_as_a_name_elects_its_statement();
  statements_that_read_alike_are_repaired_as_one();
  a_misspelt_word_is_mended_in_the_statement_read_furthest();
  a_keyword_that_was_read_is_completed_before_it_is_read_again();
  a_block_left_open_ends_at_the_keyword_of_the_next_member();
  the_same_choice_is_made_as_its_place_tells();
  a_shared_list_is_read_by_the_branch_its_last_word_ends();
  a_repair_goes_back_over_no_token_that_looks_past_it();
  a_repair_keeps_a_comment_before_an_empty_node_once();
  an_invented_word_lets_no_token_take_the_next_lines();
  completion_behind_a_shared_list_costs_its_length();
  completion_behind_readings_that_meet_costs_their_depth();
  completion_behind_conditions_offers_what_any_allows();
  a_token_at_the_caret_is_kept_by_each_of_its_readers();
  a_repair_before_a_caret_leaves_its_offers();
  a_caret_in_dropped_text_reads_no_further_than_the_cut();
  choosing_the_head_of_a_chain_costs_its_length();
  nested_lists_are_compared_in_their_length();
  a_list_that_may_end_at_each_item_costs_its_length();
  a_token_only_one_reading_takes_is_no_choice();
  a_repair_reads_ahead_once_at_each_split();
  a_chain_costs_its_length();
  the_longest_group_is_read();
  a_costly_fault_keeps_the_text_behind_it();
  readings_that_part_at_each_level_meet_again();
  a_token_refused_below_the_levels_costs_their_number();
  a_rule_that_only_tests_the_gap_builds_a_node();
  a_text_behind_a_many_closes_the_levels_it_opens();
  a_condition_before_a_name_reads_all_of_it();
  a_condition_that_reads_far_costs_its_length();
  a_fault_behind_choices_costs_a_few_parses();
  a_test_tells_the_arms_apart();
  nested_blocks_cost_their_depth();
  a_misspelt_keyword_is_found_among_its_neighbours();
  a_mark_is_read_as_its_arm_reads_it_whatever_stands_before();
  a_missing_heading_is_inserted();
  a_stray_brace_leaves_the_statements_after_it();
  one_edit_mends_the_token_a_test_names();
  two_implied_tokens_stand_at_one_place();
  a_keyword_is_a_name_where_no_statement_begins();
  a_repair_keeps_statements_in_their_block();
  open_blocks_repair_within_the_bound();
  a_value_past_the_last_part_is_dropped();
  a_test_reads_the_token_a_repair_inserts();
  a_long_run_of_insertions_is_one_edit();
  a_comment_left_open_is_read_as_one();
  a_slash_is_read_by_the_byte_behind_it();
  a_repair_out_of_work_follows_the_furthest_reading();
  a_run_of_insertions_costs_one_edit();
  a_line_break_starts_at_its_first_byte();
  a_faulty_quote_costs_one_repair();
  a_comment_left_open_ends_with_its_long_line();
  a_gap_beside_an_inserted_token_holds();
  an_election_reads_the_condition_of_each_arm();
  an_election_is_made_before_repairs_and_conversions();
  a_literal_ranks_before_a_name();
  a_literal_ranks_before_a_terminal_that_mixes_both();
  terminals_of_one_rank_go_by_the_order_of_the_arms();
  trivia_gives_way_to_what_the_state_reads();
  the_lexer_tries_what_the_readings_take();
  a_keyword_is_read_where_it_is_expected();
  a_caret_is_offered_what_the_guards_before_it_let_stand();
  a_word_is_read_by_the_arm_its_mark_ends();
  a_field_is_told_from_a_word_by_its_operator();
  a_long_list_of_nodes_is_filled_in_order();
  a_branch_that_reads_what_an_earlier_one_reads_is_dropped();
  a_separator_stands_between_two_items();
  a_shared_first_rule_is_read_as_its_arm_reads_it();
  the_first_option_that_reads_the_text_is_present();
  a_nested_type_reads_its_option_first();
  the_first_arm_that_reads_the_text_wins_over_a_shared_prefix();
  a_scope_leaves_the_gaps_around_it_to_its_caller();
  a_rule_reads_the_trivia_of_the_scope_it_is_called_in();
  the_gap_before_the_end_passes_the_trivia_of_its_scope();
  trivia_past_an_empty_scope_is_kept_as_its_own_scope_says();
  a_line_end_is_tested_beside_the_token_after_it();
  each_turn_takes_the_first_arm_written();
  the_words_of_a_choice_are_listed_as_written();
  a_name_behind_an_inserted_token_is_followed();
  a_gap_that_must_be_empty_refuses_a_blank();
  a_token_ends_where_its_terminal_says();
  a_longer_token_is_read_where_its_caller_takes_it();
  parses_that_part_read_their_own_tokens();
  the_choice_of_the_lexer_elects_between_parses();
  a_token_in_hand_leaves_the_next_choice_open();
  a_test_reads_the_text_of_the_token_in_hand();
  a_list_is_chosen_by_its_first_item_that_differs();
  a_call_goes_on_over_a_line_end_and_after_a_member();
  every_repair_leaves_a_valid_tree();
  a_statement_reads_alike_wherever_it_stands();
  a_faulty_quote_leaves_the_next_declaration();
  a_test_of_the_token_in_hand_reads_no_text_ahead();
  a_word_joins_the_mark_before_it();
  a_repair_passes_every_reading_of_a_choice();
  a_fault_leaves_the_choice_before_it();
}

}  // namespace
}  // namespace conformance_test

int main() {
  cursiv::test::countExpectations();
  conformance_test::run();
  condition_contract_cases::run();
  template_tail_cases::run();
  predicate_cases::run();
  branch_values_cases::run();
  recalled_cases::run();
  return cursiv::test::report("Conformance_integration_test");
}
