// Check each grammar construct against accepted and rejected input.

#include "cursiv/syntax-tree/CstNode.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "core/syntax-tree/CstNodeGrammars.hpp"
#include "cstinfix/generated/InfixG/Module.hpp"
#include "cstlex/generated/LexG/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/ranges/DefaultSelectionRangeProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace lsp = cursiv::lsp;

namespace {

using namespace tcstn;

template <class G>
struct Gen;
template <>
struct Gen<LexG> {
  static constexpr auto make = &tcstn::generated::LexG::createParser;
};
template <>
struct Gen<InfixG> {
  static constexpr auto make = &tcstn::generated::InfixG::createParser;
};
template <>
struct Gen<OverlapG> {
  static constexpr auto make = &tcstn::generated::LexG::createParser;
};
template <>
struct Gen<WordGuardG> {
  static constexpr auto make = &tcstn::generated::LexG::createParser;
};

template <class G>
const cursiv::Parser& engine() {
  static const std::unique_ptr<cursiv::Parser> p = Gen<G>::make();
  return *p;
}

template <class G>
bool reads(std::string_view text) {
  std::string input;
  if constexpr (std::is_same_v<G, OverlapG>) input = "overlap:";
  if constexpr (std::is_same_v<G, WordGuardG>) input = "guard:";
  input += text;
  const cursiv::ParseResult r = engine<G>().parse(input, cursiv::kNoCancel);
  return r.accepted && !r.cst().recovered();
}

// Every span of a fold, a record that holds an operator, in tape order: a
// precedence table shows as the nesting of the folds.
template <class G>
std::string spans_of(std::string_view text) {
  const cursiv::ParseResult r = engine<G>().parse(text, cursiv::kNoCancel);
  if (!r.accepted) return "<refused>";
  const cursiv::Cst& cst = r.cst();
  std::string out;
  for (cursiv::NodeId i = 0; i < cst.size(); ++i) {
    bool fold = false;
    for (const cursiv::NodeId child : cst.reverseChildren(i)) {
      const std::string_view word = cst.text(child);
      fold = fold || word == "+" || word == "-" || word == "*" || word == "/" ||
             word == "^";
    }
    if (!fold) continue;
    const cursiv::CstNode& n = cst[i];
    out += '[';
    out += std::to_string(n.begin);
    out += ',';
    out += std::to_string(n.end);
    out += ')';
  }
  return out;
}

void a_refused_word_stops_the_token_where_the_predicate_did() {
  const char* trivia[] = {
      "#\na",
      "#  \na",
      "#define X\na",
      "#  define X\na",
      // The word's own boundary: `#includes` is not `#include`.
      "#includes_more\na",
      "#  includex\na",
      // A proper prefix of the word is not the word.
      "#inclu\na",
      "#includ\na",
      "#i\na",
  };
  const char* parser[] = {
      // The word is spelled: the line stays for whoever reads `#include`.
      "#include <x.h>\na",
      "#  include <x.h>\na",
      "#include\na",
      "#include \na",
  };
  for (const char* t : trivia) CHECK(reads<WordGuardG>(t));
  for (const char* t : parser) CHECK(!reads<WordGuardG>(t));
}

void ikw_reads_either_case_and_stops_at_the_boundary() {
  CHECK(reads<LexG>("entity a"));
  CHECK(reads<LexG>("ENTITY a"));
  CHECK(reads<LexG>("EnTiTy a"));
  // The boundary of `kw<>` is what refuses a longer word.
  CHECK(!reads<LexG>("entityx a"));
  CHECK(!reads<LexG>("entit a"));
}

void through_runs_to_its_literal_closer() {
  CHECK(reads<LexG>("a , /* b */ c"));
  CHECK(reads<LexG>("a , /**/ c"));
  // A closer half-spelled inside the run does not end it.
  CHECK(reads<LexG>("a , /* * / ** */ c"));
  CHECK(!reads<LexG>("a , /* b c"));
}

void repeat_counts_exactly() {
  CHECK(reads<LexG>("\\u00ff"));
  CHECK(reads<LexG>("\\u0000\\uabcd"));
  CHECK(!reads<LexG>("\\u00f"));
  CHECK(!reads<LexG>("\\u00fff"));
}

void a_frontier_of_one_byte_refuses_the_digit_behind_it() {
  CHECK(reads<LexG>("@a"));
  CHECK(reads<LexG>("@a1"));
  CHECK(reads<LexG>("@a,@b"));
  // The identifier `1` is spellable, so the refusal is the frontier's own.
  CHECK(!reads<LexG>("@1"));
  CHECK(!reads<LexG>("@a,@2b"));
}

void two_overlapping_bytes_are_decided_by_the_state() {
  // The same byte, read as either terminal, by what follows it alone.
  CHECK(reads<OverlapG>("a*b"));
  CHECK(reads<OverlapG>("a*1"));
  // A byte only one of the two spells stays decided without a fork.
  CHECK(reads<OverlapG>("a!1"));
  CHECK(reads<OverlapG>("a~1"));
  CHECK(!reads<OverlapG>("a!b"));
  CHECK(!reads<OverlapG>("a*"));
}

// Every visible record that holds others around the caret is a step of a
// selection: around a parenthesised operand, the node and the parentheses
// are two. A leaf may give way to the word just before the caret.
void every_record_around_the_caret_is_a_selection_step() {
  cursiv::Document document(
      cursiv::TextDocument::create("mem:/e.e", "e", 1, "(1+2)*3"));
  document.parseResult = engine<InfixG>().parse(
      document.textDocument().getText(), cursiv::kNoCancel);
  const cursiv::Cst& cst = document.parseResult.cst();
  for (std::uint32_t offset = 0; offset < 7; ++offset) {
    const cursiv::Position caret{0, offset};
    const std::vector<lsp::SelectionRange> answer =
        cursiv::DefaultSelectionRangeProvider{}.getSelectionRanges(
            document, {&caret, 1}, cursiv::kNoCancel);
    for (cursiv::NodeId id = 0; id < cst.size(); ++id) {
      const cursiv::CstNode& node = cst[id];
      if (node.isHidden() || cst.subtreeBegin(id) == id ||
          offset < node.begin || offset >= node.end)
        continue;
      bool step = false;
      for (const lsp::SelectionRange* at = answer.empty() ? nullptr
                                                          : &answer.front();
           at != nullptr; at = at->parent.get())
        step = step || (at->range.start.character == node.begin &&
                        at->range.end.character == node.end);
      CHECK(step);
    }
  }
}

void infix_binds_by_its_levels() {
  CHECK(reads<InfixG>("1+2*3"));
  CHECK(reads<InfixG>("(1+2)*3"));
  CHECK(reads<InfixG>("1"));
  CHECK(!reads<InfixG>("1+"));
  CHECK(!reads<InfixG>("+1"));

  // A primary alone is no fold: it commits no record of the infix row.
  CHECK(spans_of<InfixG>("1").empty());
  // `*` binds tighter, so the multiplication is the inner fold either way.
  CHECK(spans_of<InfixG>("1+2*3") == "[2,5)[0,5)");
  CHECK(spans_of<InfixG>("1*2+3") == "[0,3)[0,5)");
  // Equal steps group to the left, as the table declares.
  CHECK(spans_of<InfixG>("1+2+3") == "[0,3)[0,5)");
  CHECK(spans_of<InfixG>("1*2*3") == "[0,3)[0,5)");

  CHECK(spans_of<InfixG>("~1^2^3") == "[3,6)[1,6)");
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  ikw_reads_either_case_and_stops_at_the_boundary();
  a_refused_word_stops_the_token_where_the_predicate_did();
  through_runs_to_its_literal_closer();
  repeat_counts_exactly();
  a_frontier_of_one_byte_refuses_the_digit_behind_it();
  two_overlapping_bytes_are_decided_by_the_state();
  infix_binds_by_its_levels();
  every_record_around_the_caret_is_a_selection_step();
  return cursiv::test::report("CstNode_test");
}
