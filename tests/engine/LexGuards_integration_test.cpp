// Guards that decide where a token ends, whatever order the grammar names its
// tokens in.

#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "engine/LexGuardsGrammar.hpp"
#include "lexblankheadlr/generated/BlankHead/Module.hpp"
#include "lexguardslr/generated/Main/Module.hpp"
#include "support/CaretOffers.hpp"
#include "support/CaseParser.hpp"
#include "support/Checks.hpp"

namespace {

using Items = std::vector<std::string>;

// The items a parser reads, or one mark where it refuses the text.
Items items(const cursiv::Parser& parser, std::string_view text,
            const cursiv::CancellationToken& stop = cursiv::kNoCancel) {
  const auto r = parser.parse(text, stop);
  const auto* doc = r.valueAs<tlexguards::Doc>();
  if (!clean(r) || doc == nullptr) return {"refused"};
  return {doc->items.begin(), doc->items.end()};
}

// A keyword's guard keeps the complement of its word boundary: it is not the
// literal that refuses the class the boundary leaves out.
void a_keyword_keeps_a_complemented_boundary(const cursiv::Parser& p) {
  CHECK(items(p, "go;") == Items{"go;"});
  CHECK(items(p, "go ;") == Items{"go;"});
  CHECK(items(p, "go!") == Items{"go!"});
  CHECK(items(p, "go; go!") == (Items{"go;", "go!"}));
  CHECK(items(p, "go!go;") == (Items{"go!", "go;"}));
}

// A letter lets `if` pass, and a match ending on it stands where the longer one
// is refused by the scalar after it.
void a_passable_refusal_keeps_the_shorter_match(const cursiv::Parser& p) {
  CHECK(items(p, "xifaλ") == (Items{"xif", "aλ"}));
  CHECK(items(p, "xifa") == Items{"xifa"});
  CHECK(items(p, "xabcλ") == (Items{"xab", "cλ"}));
  CHECK(items(p, "xif") == Items{"refused"});
  CHECK(items(p, "xif aλ") == Items{"refused"});
}

// A choice of more words than a recognizer tests one by one is read as data.
// The word a byte opens may still not be there: `λ` opens as `α` does.
void an_assertion_reads_a_choice_of_many_words(const cursiv::Parser& p) {
  CHECK(items(p, "uαz") == Items{"uαz"});
  CHECK(items(p, "uсz") == Items{"uсz"});
  CHECK(items(p, "uz") == Items{"refused"});
  CHECK(items(p, "uλz") == Items{"refused"});
  CHECK(items(p, "u") == Items{"refused"});
  CHECK(items(p, "u\xCE") == Items{"refused"});
}

// A run of more refusals than a recognizer tests one by one is read as data:
// each word refused, short of the letter that lets it pass.
void an_assertion_reads_a_run_of_many_refusals(const cursiv::Parser& p) {
  CHECK(items(p, "vqz") == Items{"vqz"});
  CHECK(items(p, "vqλz") == Items{"vqλz"});
  CHECK(items(p, "vq") == Items{"vq"});
  CHECK(items(p, "vqαz") == Items{"refused"});
  CHECK(items(p, "vqс") == Items{"refused"});
  CHECK(items(p, "vz") == Items{"refused"});
  CHECK(items(p, "wqz") == Items{"wqz"});
  CHECK(items(p, "wqa") == Items{"wqa"});
  CHECK(items(p, "wqa0z") == Items{"wqa0z"});
  CHECK(items(p, "wqd2z") == Items{"wqd2z"});
  CHECK(items(p, "wqa0") == Items{"refused"});
  CHECK(items(p, "wqa0!") == Items{"refused"});
  CHECK(items(p, "wqd2") == Items{"refused"});
}

// The links a parser reads, `from>to` where a link goes on, or one mark
// where it refuses the text.
Items links(const cursiv::Parser& parser, std::string_view text) {
  const auto r = parser.parse(text, cursiv::kNoCancel);
  const auto* doc = r.valueAs<tlexguards::Links>();
  if (!clean(r) || doc == nullptr) return {"refused"};
  Items out;
  for (const tlexguards::Link* link : doc->links)
    out.push_back(std::string(link->from) +
                  (link->to.empty() ? "" : ">" + std::string(link->to)));
  return out;
}

// Only the tokens a viable parse expects are tried: where a link goes on with
// `-` or `=`, `->` and `=>` are no token though their assertions hold, and
// where they are expected, they are read.
void an_assertion_decides_no_unexpected_token(const cursiv::Parser& p) {
  CHECK(links(p, "pair a->b;") == Items{"a>b"});
  CHECK(links(p, "pair a=>b;") == Items{"a>b"});
  CHECK(links(p, "arrow a->b") == (Items{"a", "b"}));
  CHECK(links(p, "fat a=>b") == (Items{"a", "b"}));
  CHECK(links(p, "arrow a->b->c") == (Items{"a", "b>c"}));
}

// The end of a name keeps an operator of two terminals for the place after it,
// which tries them in the order it writes them.
void a_place_orders_the_terminals_of_one_text(const cursiv::Parser& p) {
  CHECK(links(p, "plain a|b") == (Items{"a", "b"}));
  CHECK(links(p, "guarded a|b") == (Items{"a", ">b"}));
  CHECK(links(p, "guarded a!|b") == (Items{"a", ">b"}));
  CHECK(links(p, "single a|b") == (Items{"a", "b"}));
  CHECK(links(p, "asked a/b") == (Items{"a", ">b"}));
  CHECK(links(p, "asked a/b!") == (Items{"a", "b"}));
  CHECK(links(p, "high a5b") == (Items{"a", ">b"}));
  CHECK(links(p, "low a5b") == (Items{"a", ">b"}));
  CHECK(links(p, "low a5b.") == (Items{"a", "b"}));
  CHECK(links(p, "low a5b!") == (Items{"a", "b"}));
  CHECK(links(p, "run aEb") == (Items{">a", ">b"}));
  CHECK(links(p, "run aEb!") == (Items{">a", "b"}));
  CHECK(links(p, "runs aEb!Ec.") == (Items{">a", "b", "c"}));
}

// A token kept for the next place is read there as each terminal of its text,
// whichever the place it comes from names first.
void a_kept_token_is_read_as_each_terminal(const cursiv::Parser& p) {
  for (const std::string_view text :
       {"one a!", "one b?", "one c.", "four x", "five y", "five z"})
    CHECK(links(p, text) == Items{});
  CHECK(links(p, "two ea") == Items{"e"});
  CHECK(links(p, "two ew") == Items{"e"});
  CHECK(links(p, "three ea!") == Items{"e"});
  CHECK(links(p, "three ea.") == Items{"e"});
  CHECK(links(p, "three ec!") == Items{"e"});
  CHECK(links(p, "three ed.") == Items{"e"});
  CHECK(links(p, "three ew") == Items{"e"});
  CHECK(links(p, "six tx") == Items{""});
  CHECK(links(p, "six tx.") == Items{""});
  CHECK(links(p, "six ty") == Items{""});
  CHECK(links(p, "six tz.") == Items{""});
  CHECK(links(p, "six txy") == Items{">x"});
  CHECK(links(p, "six tzz.") == Items{">z"});
  CHECK(links(p, "six tw") == Items{});
  CHECK(links(p, "seven tx") == Items{""});
  CHECK(links(p, "seven tyx") == Items{">y"});
  CHECK(links(p, "eight bea") == Items{"e"});
  CHECK(links(p, "nine bea!") == Items{"e"});
  CHECK(links(p, "nine bea.") == Items{"e"});
  CHECK(links(p, "nine bewd.") == Items{"e"});
}

// Past the text a repair skips, a second fault leaves the reading that goes
// furthest.
void a_second_fault_changes_no_choice_before_it(const cursiv::Parser& p) {
  const auto dropped = [&](std::string_view text) {
    const auto r = p.parse(text, cursiv::kNoCancel);
    Items out;
    for (const auto& d : r.diagnostics)
      out.emplace_back(r.cst().text().substr(d.begin, d.end - d.begin));
    return out;
  };
  CHECK(dropped("low a~5b!!") == (Items{"~", "!"}));
  CHECK(dropped("high a~5b.x") == (Items{"~", "x"}));
  CHECK(dropped("guarded a~|b!x") == (Items{"~", "x"}));
}

// A token behind an assertion takes the blanks it starts with: no ignored
// run is crossed ahead of the walk that launches the assertion.
void an_asserted_token_keeps_its_leading_blanks(const cursiv::Parser& p) {
  CHECK(items(p, "  !") == Items{"  !"});
  CHECK(items(p, "a  !") == (Items{"a", "  !"}));
  CHECK(items(p, "a b !") == (Items{"a", "b", " !"}));
  CHECK(items(p, "a  b") == (Items{"a", "b"}));
}

// A byte that goes on what dropped bytes began is read with them where the
// watch for a stop stands between, and each dropped byte is read once.
void dropped_bytes_keep_what_goes_on_them(const cursiv::Parser& p) {
  CHECK(items(p, "a\t\t!b") == (Items{"a", "b"}));
  const std::string tabs((std::size_t{1} << 20) - 1, '\t');
  std::stop_source stop;
  CHECK(items(p, "a" + tabs, stop.get_token()) == Items{"a"});
  CHECK(items(p, "a" + tabs + "\tb\t", stop.get_token()) == (Items{"a", "b"}));
  for (const std::string_view before : {"", "a", "ab"})
    CHECK(items(p, std::string(before) + tabs + "!b", stop.get_token()) ==
          (before.empty() ? Items{"b"} : Items{std::string(before), "b"}));
  CHECK(items(p, "a" + tabs + "!b") == (Items{"a", "b"}));
}

// The caret stands at the end of the text, before the rest of it, or over the
// token it replaces.
void a_caret_is_offered_what_the_guards_let_start(const cursiv::Parser& p) {
  using caret_offers::check_offers;
  check_offers(p, "@if<|>", {"Tail"});
  check_offers(p, "<a> <|>", {"::=", "="});
  check_offers(p, "<a> <|::=|> b", {"::="});
  check_offers(p, "[0<|:|>]", {":"});
  // `get` looks past the blanks, however many, up to the word at the caret.
  check_offers(p, "$get x <|>", {"{"});
  check_offers(p, "$get      x <|>", {"{"});
  check_offers(p, "$get      x<|>", {"{"});
  check_offers(p, "title:<|x|>", {"NAME"});
  check_offers(p, "title:<|>", {"NAME"});
  check_offers(p, "a &\n<|b|>", {"NAME"});
  check_offers(p, "!\n  <|b|>", {":", "BREAK", "NAME"});
  check_offers(p, "!\n  <|>", {":", "BREAK", "NAME"});
}

}  // namespace

int main() {
  const auto parser = tlexguards::generated::Main::createParser();
  a_keyword_keeps_a_complemented_boundary(*parser);
  a_passable_refusal_keeps_the_shorter_match(*parser);
  an_assertion_reads_a_choice_of_many_words(*parser);
  an_assertion_reads_a_run_of_many_refusals(*parser);
  an_assertion_decides_no_unexpected_token(*support::case_parser(
      tlexguards::generated::Main::createParser(), "overtake:"));
  const auto tied = support::case_parser(
      tlexguards::generated::Main::createParser(), "tied:");
  a_place_orders_the_terminals_of_one_text(*tied);
  a_second_fault_changes_no_choice_before_it(*tied);
  a_kept_token_is_read_as_each_terminal(*support::case_parser(
      tlexguards::generated::Main::createParser(), "kept:"));
  const auto blank = tlexguards::generated::BlankHead::createParser();
  a_caret_is_offered_what_the_guards_let_start(*blank);
  an_asserted_token_keeps_its_leading_blanks(*blank);
  dropped_bytes_keep_what_goes_on_them(*blank);
  return cursiv::test::report("LexGuards_integration_test");
}
