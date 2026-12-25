// A dialect reads its base's documents as the base does, and what only it
// spells into the base's tree.

#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "core/grammar/DerivedGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "derivebase/generated/Base/Module.hpp"
#include "derivedialect/generated/Dialect/Module.hpp"
#include "deriverule/generated/RuleDialect/Module.hpp"
#include "derivetextdialect/generated/Dialect/Module.hpp"

namespace {

const tderive::ast::Doc* doc_of(const cursiv::ParseResult& r) {
  return r.accepted && !r.cst().recovered() ? r.valueAs<tderive::ast::Doc>()
                                            : nullptr;
}

void a_dialect_reads_what_its_base_reads() {
  const auto base = tderive::generated::Base::createParser();
  const auto dialect = tderive::generated::Dialect::createParser();
  for (const cursiv::Parser* p : {base.get(), dialect.get()}) {
    const cursiv::ParseResult r =
        p->parse("a = 1\nb = 22\n", cursiv::kNoCancel);
    const tderive::ast::Doc* doc = doc_of(r);
    CHECK(doc != nullptr && doc->items.size() == 2);
    CHECK(doc != nullptr && doc->items[1]->name == "b" &&
          doc->items[1]->value == 22);
  }
}

void only_the_dialect_reads_its_own_spellings() {
  constexpr std::string_view text = "a = 0x1f # hex\nb = 2\n";
  const auto base = tderive::generated::Base::createParser();
  CHECK(doc_of(base->parse(text, cursiv::kNoCancel)) == nullptr);
  const auto dialect = tderive::generated::Dialect::createParser();
  const cursiv::ParseResult r = dialect->parse(text, cursiv::kNoCancel);
  const tderive::ast::Doc* doc = doc_of(r);
  CHECK(doc != nullptr && doc->items.size() == 2);
  CHECK(doc != nullptr && doc->items[0]->value == 31);
}

// A dialect adds an alternative to a node rule of its base: the new one builds
// a class derived from the rule's, and the base's own alternative stays.
void a_dialect_adds_an_alternative_to_a_node_rule() {
  constexpr std::string_view text = "*a = 1\nb = 22\n";
  const auto base = tderive::generated::Base::createParser();
  CHECK(doc_of(base->parse(text, cursiv::kNoCancel)) == nullptr);
  const auto dialect = tderive::generated::RuleDialect::createParser();
  const cursiv::ParseResult r = dialect->parse(text, cursiv::kNoCancel);
  const tderive::ast::Doc* doc = doc_of(r);
  CHECK(doc != nullptr && doc->items.size() == 2);
  CHECK(doc != nullptr &&
        doc->items[0]->type == &cursiv::kAstTypeTag<tderive::ast::Starred> &&
        doc->items[0]->name == "a" && doc->items[0]->value == 1);
  CHECK(doc != nullptr &&
        doc->items[1]->type == &cursiv::kAstTypeTag<tderive::ast::Item> &&
        doc->items[1]->name == "b" && doc->items[1]->value == 22);
}

void a_dialect_stores_what_the_parents_body_builds() {
  const auto dialect = tderive::generated::RuleDialect::createParser();
  const cursiv::ParseResult r = dialect->parse("<b = 22>", cursiv::kNoCancel);
  const tderive::ast::Doc* doc = doc_of(r);
  CHECK(doc != nullptr && doc->items.size() == 1);
  if (doc == nullptr || doc->items.empty()) return;
  const auto* const outer =
      cursiv::ast_cast<tderive::ast::Starred>(doc->items[0]);
  CHECK(outer != nullptr && outer->inner != nullptr &&
        outer->inner->name == "b" && outer->inner->value == 22);
}

// A refusal in a rule asks the terminal the grammar in force spells, not the
// one its base declared.
void a_refusal_asks_the_dialects_terminal() {
  const auto base = tderive::generated::Base::createParser();
  const auto dialect = tderive::generated::Dialect::createParser();
  const auto reads = [](const cursiv::Parser& p, std::string_view text) {
    return doc_of(p.parse(text, cursiv::kNoCancel)) != nullptr;
  };
  CHECK(!reads(*base, "let = 1\n") && reads(*base, "var = 1\n"));
  CHECK(reads(*dialect, "let = 1\n") && !reads(*dialect, "var = 1\n"));
  CHECK(reads(*dialect, "variant = 1\n") && reads(*dialect, "letter = 1\n"));
}

// A literal's guard asks the terminal the grammar in force spells too: `in`
// runs into a letter under the base, and into a digit as well under the
// dialect.
void a_literal_guard_asks_the_dialects_terminal() {
  const auto clean = [](const cursiv::Parser& p, std::string_view text) {
    const std::string source = "guard:" + std::string(text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    return r.accepted && r.diagnostics.empty();
  };
  const auto base = tderive::generated::Base::createParser();
  const auto dialect = tderive::generated::Dialect::createParser();
  CHECK(clean(*base, "in1") && clean(*base, "in 1") && !clean(*base, "ina"));
  CHECK(!clean(*dialect, "in1") && clean(*dialect, "in 1") &&
        !clean(*dialect, "ina"));
}

// The text a data rule joins reads each part through the converter the
// dialect restated.
void a_joined_part_runs_the_dialects_converter() {
  const auto paths = [](const cursiv::Parser& p, std::string_view text) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* doc = static_cast<const ttext::ast::Doc*>(r.value);
    return r.accepted && r.diagnostics.empty() && doc != nullptr &&
                   doc->paths.size() == 1
               ? std::string(doc->paths[0])
               : std::string("<none>");
  };
  const auto parser = ttext::generated::Dialect::createParser();
  CHECK(paths(*parser, "@@ab.@@cd") == "ab.cd");
  CHECK(paths(*parser, "old") == "canonical");
  CHECK(paths(*parser, "new") == "new");
  CHECK(paths(*parser, "last") == "last");
}

// A case-insensitive base makes its dialects case-insensitive: the keyword in
// any case, beyond ASCII too, and the punctuation as it is.
void a_dialect_inherits_case_insensitivity() {
  const auto reads = [](const cursiv::Parser& p, std::string_view text) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    return r.accepted && r.diagnostics.empty();
  };
  const std::unique_ptr<cursiv::Parser> parser =
      ttext::generated::Dialect::createParser();
  CHECK(reads(*parser, "début: @@ab.@@cd"));
  CHECK(reads(*parser, "DÉBUT: @@ab.@@cd"));
  CHECK(reads(*parser, "Début : @@ab.@@cd"));
  CHECK(!reads(*parser, "DÉBUTS: @@ab.@@cd"));
  CHECK(!reads(*parser, "DEBUT: @@ab.@@cd"));
  // The tree's readers fold the keyword too.
  CHECK(parser->getGrammar().spellingFolds("début"));
  CHECK(!parser->getGrammar().spellingFolds(":"));
}

}  // namespace

int main() {
  a_dialect_reads_what_its_base_reads();
  a_dialect_inherits_case_insensitivity();
  only_the_dialect_reads_its_own_spellings();
  a_dialect_adds_an_alternative_to_a_node_rule();
  a_dialect_stores_what_the_parents_body_builds();
  a_refusal_asks_the_dialects_terminal();
  a_literal_guard_asks_the_dialects_terminal();
  a_joined_part_runs_the_dialects_converter();
  return cursiv::test::report("DerivedGrammar_integration_test");
}
