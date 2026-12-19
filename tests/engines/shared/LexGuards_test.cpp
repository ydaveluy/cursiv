// Guards that decide where a token ends, whatever order the grammar names its
// tokens in.

#include <chrono>
#include <cstdio>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "engines/shared/CaretOffers.hpp"
#include "engines/shared/LexGuardsGrammar.hpp"
#include "lexblankheadlr/generated/BlankHead/Module.hpp"
#include "lexguardslr/generated/Main/Module.hpp"
#include "lexovertakelr/generated/Overtake/Module.hpp"

namespace {

using Items = std::vector<std::string>;

// The items a parser reads, or one mark where it refuses the text.
Items items(const cursiv::Parser& parser, std::string_view text,
            const cursiv::CancellationToken& stop) {
  const auto r = parser.parse(text, stop);
  const auto* doc = r.valueAs<tlexguards::Doc>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr)
    return {"refused"};
  return {doc->items.begin(), doc->items.end()};
}

// A keyword's guard keeps the complement of its word boundary: it is not the
// literal that refuses the class the boundary leaves out.
void a_keyword_keeps_a_complemented_boundary(const cursiv::Parser& p) {
  CHECK(items(p, "go;", cursiv::kNoCancel) == Items{"go;"});
  CHECK(items(p, "go ;", cursiv::kNoCancel) == Items{"go;"});
  CHECK(items(p, "go!", cursiv::kNoCancel) == Items{"go!"});
  CHECK(items(p, "go; go!", cursiv::kNoCancel) == (Items{"go;", "go!"}));
  CHECK(items(p, "go!go;", cursiv::kNoCancel) == (Items{"go!", "go;"}));
}

// A letter lets `if` pass, and a match ending on it stands where the longer one
// is refused by the scalar after it.
void a_passable_refusal_keeps_the_shorter_match(const cursiv::Parser& p) {
  CHECK(items(p, "xifaλ", cursiv::kNoCancel) == (Items{"xif", "aλ"}));
  CHECK(items(p, "xifa", cursiv::kNoCancel) == Items{"xifa"});
  CHECK(items(p, "xabcλ", cursiv::kNoCancel) == (Items{"xab", "cλ"}));
  CHECK(items(p, "xif", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "xif aλ", cursiv::kNoCancel) == Items{"refused"});
}

// A choice of more words than a recognizer tests one by one is read as data.
// The word a byte opens may still not be there: `λ` opens as `α` does.
void an_assertion_reads_a_choice_of_many_words(const cursiv::Parser& p) {
  CHECK(items(p, "uαz", cursiv::kNoCancel) == Items{"uαz"});
  CHECK(items(p, "uсz", cursiv::kNoCancel) == Items{"uсz"});
  CHECK(items(p, "uz", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "uλz", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "u", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "u\xCE", cursiv::kNoCancel) == Items{"refused"});
}

// A run of more refusals than a recognizer tests one by one is read as data:
// each word refused, short of the letter that lets it pass.
void an_assertion_reads_a_run_of_many_refusals(const cursiv::Parser& p) {
  CHECK(items(p, "vqz", cursiv::kNoCancel) == Items{"vqz"});
  CHECK(items(p, "vqλz", cursiv::kNoCancel) == Items{"vqλz"});
  CHECK(items(p, "vq", cursiv::kNoCancel) == Items{"vq"});
  CHECK(items(p, "vqαz", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "vqс", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "vz", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "wqz", cursiv::kNoCancel) == Items{"wqz"});
  CHECK(items(p, "wqa", cursiv::kNoCancel) == Items{"wqa"});
  CHECK(items(p, "wqa0z", cursiv::kNoCancel) == Items{"wqa0z"});
  CHECK(items(p, "wqd2z", cursiv::kNoCancel) == Items{"wqd2z"});
  CHECK(items(p, "wqa0", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "wqa0!", cursiv::kNoCancel) == Items{"refused"});
  CHECK(items(p, "wqd2", cursiv::kNoCancel) == Items{"refused"});
}

// The links a parser reads, `from>to` where a link goes on, or one mark
// where it refuses the text.
Items links(const cursiv::Parser& parser, std::string_view text) {
  const auto r = parser.parse(text, cursiv::kNoCancel);
  const auto* doc = r.valueAs<tlexguards::Links>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr)
    return {"refused"};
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

// A token behind an assertion takes the blanks it starts with: no ignored
// run is crossed ahead of the walk that launches the assertion.
void an_asserted_token_keeps_its_leading_blanks(const cursiv::Parser& p) {
  CHECK(items(p, "  !", cursiv::kNoCancel) == Items{"  !"});
  CHECK(items(p, "a  !", cursiv::kNoCancel) == (Items{"a", "  !"}));
  CHECK(items(p, "a b !", cursiv::kNoCancel) == (Items{"a", "b", " !"}));
  CHECK(items(p, "a  b", cursiv::kNoCancel) == (Items{"a", "b"}));
}

// A byte that goes on what dropped bytes began is read with them where the
// watch for a stop stands between, and each dropped byte is read once.
void dropped_bytes_keep_what_goes_on_them(const cursiv::Parser& p) {
  CHECK(items(p, "a\t\t!b", cursiv::kNoCancel) == (Items{"a", "b"}));
  const std::string tabs((std::size_t{1} << 20) - 1, '\t');
  std::stop_source stop;
  for (const std::string_view before : {"", "a", "ab"})
    CHECK(items(p, std::string(before) + tabs + "!b", stop.get_token()) ==
          (before.empty() ? Items{"b"} : Items{std::string(before), "b"}));
  const auto begin = std::chrono::steady_clock::now();
  CHECK(items(p, "a" + tabs + "!b", cursiv::kNoCancel) == (Items{"a", "b"}));
  std::printf(
      "  1 MiB of dropped tabs before the byte that goes on the last: %.3fs\n",
      std::chrono::duration<double>(std::chrono::steady_clock::now() - begin)
          .count());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  const auto parser = tlexguards::generated::Main::createParser();
  a_keyword_keeps_a_complemented_boundary(*parser);
  a_passable_refusal_keeps_the_shorter_match(*parser);
  an_assertion_reads_a_choice_of_many_words(*parser);
  an_assertion_reads_a_run_of_many_refusals(*parser);
  const auto overtake = tlexguards::generated::Overtake::createParser();
  an_assertion_decides_no_unexpected_token(*overtake);
  const auto blank = tlexguards::generated::BlankHead::createParser();
  CHECK(caret_offers::offered(*blank, "@if", 3) == Items{"Tail"});
  CHECK(caret_offers::offered(*blank, "#if", 3) == Items{"Greek"});
  CHECK(caret_offers::offered(*blank, "#ifβ", 3) == Items{"Greek"});
  CHECK(caret_offers::offered(*blank, "<a> ", 4) == Items{"::="});
  CHECK(caret_offers::offered(*blank, "<a> ::= b", 4, 3) == Items{"::="});
  CHECK(caret_offers::offered(*blank, "[0:]", 2, 1) == Items{":"});
  CHECK(caret_offers::offered(*blank, "title:x", 6, 1) == Items{"NAME"});
  CHECK(caret_offers::offered(*blank, "title:", 6) == Items{"NAME"});
  CHECK(caret_offers::offered(*blank, "a &\nb", 4, 1) == Items{"NAME"});
  CHECK(caret_offers::offered(*blank, "!\n  b", 4, 1) == (Items{":", "NAME"}));
  CHECK(caret_offers::offered(*blank, "!\n  ", 4) == (Items{":", "NAME"}));
  an_asserted_token_keeps_its_leading_blanks(*blank);
  dropped_bytes_keep_what_goes_on_them(*blank);
  return cursiv::test::report("LexGuards_test");
}
