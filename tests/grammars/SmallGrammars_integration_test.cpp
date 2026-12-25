// Small grammars read through their generated parsers, each for one rule of
// the language: which word a repair inserts, which choice ranks a reading,
// when a keyword is a name.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "grammars/SmallLanguagesGrammar.hpp"
#include "smalllanguages/generated/G/Module.hpp"
#include "support/AstText.hpp"
#include "support/CaseParser.hpp"
#include "support/Checks.hpp"

namespace {

// The parser of the case `prefix` opens.
auto case_of(std::string_view prefix) {
  return support::case_parser(tsmall::generated::G::createParser(), prefix);
}

// `text` reads clean, as the tree `want`.
void reads(const cursiv::Parser& parser, const cursiv::AstReflection& ast,
           std::string_view text, std::string_view want) {
  const auto r = parser.parse(text, cursiv::kNoCancel);
  std::string got = clean(r) ? "" : "<refused>";
  if (clean(r)) support::ast_of(ast, *r.value, got);
  same_text(text, got, want);
}

// Any of sixty keywords completes the text: the first written is inserted.
void the_first_written_keyword_is_inserted() {
  const auto parser = case_of("menu:");
  const auto r = parser->parse(";", cursiv::kNoCancel);
  CHECK(r.accepted && r.diagnostics.size() == 1);
  for (const auto& d : r.diagnostics) {
    const auto words = parser->getGrammar().terminalSpellings(
        static_cast<std::uint16_t>(d.element));
    CHECK(words.size() == 1 && words.front() == "a00");
  }
}

// Each instance of a class template is a type of its own.
void template_arguments_tell_types_apart() {
  const auto parser = case_of("tag:");
  const auto r = parser->parse("ab, cd, i, l, u, z", cursiv::kNoCancel);
  const auto* const holder = r.valueAs<ttag::ast::Holder>();
  CHECK(clean(r) && holder != nullptr && holder->numbers.size() == 4);
  if (holder == nullptr || holder->numbers.size() != 4) return;
  CHECK(holder->first != nullptr && holder->first->name == "ab");
  CHECK(holder->second != nullptr && holder->second->name == "cd");
  const auto number = [&]<auto Value>(std::size_t i, std::string_view name) {
    using Number = ttag::ast::Numeric<Value, ::detail::CursivTag>;
    const auto* const node = cursiv::ast_cast<Number>(holder->numbers[i]);
    CHECK(node != nullptr && node->name == name);
  };
  number.operator()<1>(0, "i");
  number.operator()<1L>(1, "l");
  number.operator()<1U>(2, "u");
  number.operator()<1UL>(3, "z");
}

// Two choices list the same rules in opposite orders: each ranks its own.
void a_choice_ranks_the_rules_it_holds() {
  const auto ast = tsmall::generated::G::createAstReflection();
  const auto parser = case_of("passes:");
  for (const char* text : {"plain x c", "grown x c", "context x c w"})
    reads(*parser, *ast, text, "Doc{child=AChild{} }");
  for (const char* text : {"plain y c z", "grown y c z", "context y c w"})
    reads(*parser, *ast, text, "Doc{child=BChild{} }");
}

// What follows a word tells whether it is the keyword or a name. Where the
// grammar gives it no name rule, it is the keyword.
void a_keyword_may_be_a_name() {
  const auto parser = case_of("passes:");
  const auto names = [&](std::string_view text, std::string_view want,
                         bool repaired = false) {
    const auto r = parser->parse(text, cursiv::kNoCancel);
    const auto* const doc = r.valueAs<tsoft::ast::Doc>();
    CHECK(r.accepted && doc != nullptr && r.diagnostics.empty() == !repaired);
    std::string got;
    if (doc != nullptr)
      for (const auto name : doc->names) got += std::string(name) + ' ';
    same_text(text, got, want);
  };
  for (const std::string word : {"soft ", "named "}) {
    names(word + "type = 5", "type ");
    names(word + "type x = y", "x y ");
  }
  names("soft type type = type", "type type ");
  names("soft {get x {}}", "x ");
  names("soft {get: 1}", "", true);
  names("soft {a: 1, get: 2}", "a ", true);
}

// `+` belongs to two tables: the token after the operands tells which.
void the_token_after_tells_the_table() {
  const auto ast = tsmall::generated::G::createAstReflection();
  const auto parser = case_of("steps ");
  reads(*parser, *ast, "sum a + b * c;",
        "Stmt{value=Sum{left=Name{} right=Sum{left=Name{} right=Name{} } } }");
  reads(*parser, *ast, "either a + b;",
        "Stmt{value=Sum{left=Name{} right=Name{} } }");
  reads(*parser, *ast, "either a + b >",
        "Stmt{value=Arg{left=Name{} right=Name{} } }");
}

// A run of a class past ASCII is one name, whatever part of it is ASCII. The
// class holds the space too, so the name starts right after the keyword.
void a_class_past_ascii_reads_on() {
  const auto parser = tsmall::generated::G::createParser();
  const auto name = [&](std::string_view text, std::string_view want) {
    const auto r = read_clean(*parser, text);
    const auto* const doc = r.valueAs<thigh::ast::Doc>();
    same_text(text, doc ? doc->name : "<no document>", want);
  };
  for (const std::string_view text :
       {"high abcdefghij",
        "high abcd\x85"
        "fghij",
        "high \x85\x85\x85\x85\x85\x85\x85\x85\x85", "high abcdefgh\x85j",
        "high abcdefghi\x8f",
        "high \x80"
        "bcdefghij",
        "high abc\xff\xfe"})
    name(text, text.substr(4));
  name("high abc?\?=", " abc");
}

// A chain of `count` calls of members, then `tail`: every link is kept.
void a_long_chain_is_kept(unsigned count, std::string_view tail, bool sound) {
  using namespace tnestrec::ast;
  const auto parser = case_of("nest ");
  std::string text = "x";
  for (unsigned i = 0; i < count; ++i) text += i % 2 == 0 ? ".a()" : ".b()";
  text += tail;
  const auto r = parser->parse(text, cursiv::kNoCancel);
  CHECK(static_cast<bool>(r));
  CHECK(r.diagnostics.empty() == sound);
  const auto* const model = r.valueAs<Model>();
  CHECK(model != nullptr && !model->stmts.empty());
  if (model == nullptr || model->stmts.empty()) return;
  const cursiv::AstNode* owner = model->stmts.front();
  const Expr* expr = model->stmts.front()->expr;
  for (unsigned i = count; i-- > 0;) {
    const auto* const call = cursiv::ast_cast<Call>(expr);
    const auto* const member =
        call == nullptr ? nullptr : cursiv::ast_cast<Member>(call->callee);
    CHECK(member != nullptr);
    if (member == nullptr) return;
    CHECK(call->parent == owner && member->parent == call);
    CHECK(member->member == (i % 2 == 0 ? "a" : "b"));
    owner = member;
    expr = member->receiver;
  }
  const auto* const name = cursiv::ast_cast<Name>(expr);
  CHECK(name != nullptr && name->name == "x" && name->parent == owner);
}

// A chain a repair cuts leaves one tree: no link stands outside it.
void a_cut_chain_leaves_one_tree() {
  const auto ast = tsmall::generated::G::createAstReflection();
  const auto parser = case_of("nest ");
  for (const std::string_view text :
       {"a+b(c).d;", "a+b(c).1;", "x(y(z(1)). 1;", "a.b(c}(d).1* (f + g);",
        "f(){ x = a * b(c)(d).1 + g; }", "a * b(c)(d).1 + g;"}) {
    const auto r = parser->parse(text, cursiv::kNoCancel);
    CHECK(static_cast<bool>(r));
    CHECK(r.value != nullptr);
    if (r.value == nullptr) continue;
    check_tree(*ast, r.cst(), *r.value, nullptr);
    for (const auto* const node : r.nodes())
      CHECK(node == r.value || node->parent != nullptr);
  }
}

}  // namespace

int main() {
  the_first_written_keyword_is_inserted();
  template_arguments_tell_types_apart();
  a_choice_ranks_the_rules_it_holds();
  a_keyword_may_be_a_name();
  the_token_after_tells_the_table();
  a_class_past_ascii_reads_on();
  a_long_chain_is_kept(4096, ";", true);
  a_long_chain_is_kept(200000, "; y = = ;", false);
  a_cut_chain_leaves_one_tree();
  return cursiv::test::report("SmallGrammars_integration_test");
}
