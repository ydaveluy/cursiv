// The `deleted` repair messages: an extra space that quotes to nothing still
// names the expectation, a deleted token that is the expectation is named once,
// and a refused indentation is reported as one.

#include "cursiv/parser/DefaultParserErrorMessageProvider.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "repairmsg/generated/MessageG/Module.hpp"
#include "repairmsg/generated/MessageG/Table.hpp"

namespace {

// Without a requested kind, use the first repair.
std::string message_for(const cursiv::Parser& engine, std::string_view text,
                        std::optional<cursiv::DiagnosticKind> kind) {
  const cursiv::ParseResult result = engine.parse(text, cursiv::kNoCancel);
  for (const cursiv::ParseDiagnostic& d : result.diagnostics) {
    if (kind && d.kind != *kind) continue;
    return cursiv::DefaultParserErrorMessageProvider{}.buildMessage(
        engine.getGrammar(), d, text);
  }
  return {};
}

// The sentence of a deletion over [begin, end) of `text`.
std::string deleted_over(std::string_view text, cursiv::TextOffset begin,
                         cursiv::TextOffset end, bool mixedIndent = false) {
  const auto engine = tmsg::generated::MessageG::createParser();
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Deleted;
  d.mixedIndent = mixedIndent;
  d.begin = begin;
  d.end = end;
  return cursiv::DefaultParserErrorMessageProvider{}.buildMessage(
      engine->getGrammar(), d, text);
}

void a_tight_region_deletion_still_names_the_expectation() {
  const std::unique_ptr<cursiv::Parser> engine =
      tmsg::generated::MessageG::createParser();
  const std::string message =
      message_for(*engine, "[a ]", cursiv::DiagnosticKind::Deleted);
  CHECK(!message.empty());
  CHECK(message != "Syntax error");
  CHECK(message == "Expecting ']'.");
}

void a_repair_reports_a_bound_that_stops_competing_readings() {
  const auto engine = tmsg::generated::MessageG::createParser();
  for (const unsigned count : {8u, 1500u}) {
    std::string text = "series:0";
    for (unsigned i = 1; i < count; ++i) text += ",1";
    text += '.';
    const auto parsed = engine->parse(text, cursiv::kNoCancel);
    const auto bounded =
        std::ranges::find(parsed.diagnostics, cursiv::DiagnosticKind::Bounded,
                          &cursiv::ParseDiagnostic::kind);
    CHECK((bounded != parsed.diagnostics.end()) == (count == 1500));
    if (bounded != parsed.diagnostics.end()) CHECK(bounded->begin == 7);
  }
}

// One refusal where an operand is expected: the sentence names the fault once,
// never echoing the token back as what it expects.
void an_unwound_token_matching_the_expectation_is_not_echoed_twice() {
  const std::unique_ptr<cursiv::Parser> engine =
      tmsg::generated::MessageG::createParser();
  const std::string message = message_for(*engine, "1 + ;", std::nullopt);
  CHECK(!message.empty());
  CHECK(message != "Syntax error");
  CHECK(message.find("expecting '+'") == std::string::npos);
  CHECK(message == "Expecting NUM.");
}

// A terminal spelled by words is not named when the found text is one of them.
void a_token_spelled_by_a_named_terminal_is_not_echoed() {
  namespace g = tmsg::generated::MessageG;
  const auto engine = g::createParser();
  const auto& grammar = engine->getGrammar();
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Deleted;
  d.begin = 6;
  d.end = 7;
  for (std::uint16_t t = 0; t < g::kTables.terminalCount; ++t)
    if (grammar.terminalName(t) == "SIGN") d.element = t;
  CHECK(grammar.terminalName(d.element) == "SIGN");
  const cursiv::DefaultParserErrorMessageProvider messages;
  CHECK(messages.buildMessage(grammar, d, "sign: < > ;") == "Unexpected '<'.");
  // Past the spellings a message names, and in another letter case.
  CHECK(messages.buildMessage(grammar, d, "sign: ~ ;") == "Unexpected '~'.");
  d.end = 9;
  CHECK(messages.buildMessage(grammar, d, "sign: SGN ;") ==
        "Unexpected 'SGN'.");
}

// Past 24 bytes the quote is cut back to a lead byte, never through a
// multi-byte character's continuation bytes.
void a_long_deletion_does_not_split_a_multibyte_character() {
  const std::string over = std::string(23, 'a') +
                           "\xC3\xA9"
                           "bbb";
  CHECK(deleted_over(over, 0, over.size()) ==
        "Unexpected '" + std::string(23, 'a') + "...'.");
}

void quotes_trim_before_shortening_and_flatten_line_breaks() {
  const std::string_view breaks = " \t\r\na\nb\tc\rd\fe\vf  \n";
  CHECK(deleted_over(breaks, 0, breaks.size()) == "Unexpected 'a b c d e f'.");
  const std::string tail = "short" + std::string(100000, ' ');
  CHECK(deleted_over(tail, 0, tail.size()) == "Unexpected 'short'.");
  const std::string blanks = "x" + std::string(100000, ' ');
  CHECK(deleted_over(blanks, 1, blanks.size()) == "Syntax error");
}

// The blanks a line starts with, or the point before them where a dropped
// indent took no byte: whatever they are made of, the indentation is what was
// refused, never the token behind it. Blanks inside a line are no indentation.
void a_refused_indentation_says_so() {
  CHECK(deleted_over("a:\n    b\n  c\n", 9, 9) == "Unexpected indentation.");
  CHECK(deleted_over("a:\n  b\n\f  c\n", 7, 8) == "Unexpected indentation.");
  CHECK(deleted_over("a:\n  b\n\f   c\n", 8, 11) == "Unexpected indentation.");
  CHECK(deleted_over("  a\n", 0, 2) == "Unexpected indentation.");
  CHECK(deleted_over("a  b\n", 1, 3) == "Syntax error");
  CHECK(deleted_over("a\n  b\n", 2, 5) != "Unexpected indentation.");
}

// Whether a deletion takes a line's indentation is read from the blanks before
// it, not from the whole line: many deletions on one long line stay linear.
void deletions_on_one_long_line_are_worded_in_linear_time() {
  const auto engine = tmsg::generated::MessageG::createParser();
  constexpr std::size_t kGap = std::size_t{1} << 14;
  const std::string line(kGap << 10, 'a');
  const cursiv::DefaultParserErrorMessageProvider words;
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Deleted;
  std::size_t worded = 0;
  const auto begin = std::chrono::steady_clock::now();
  for (std::size_t at = 0; at < line.size(); at += kGap) {
    d.begin = static_cast<cursiv::TextOffset>(at);
    d.end = d.begin + 1;
    if (words.buildMessage(engine->getGrammar(), d, line) == "Unexpected 'a'.")
      ++worded;
  }
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
  CHECK(worded == line.size() / kGap);
}

// A deletion the parser marks as a tab against a space says so, whatever else
// it took: the one cause a reader cannot see. The text alone never says it.
void a_tab_and_space_mix_says_so() {
  const std::string mixed =
      "Unexpected indentation: this line mixes tabs and spaces differently "
      "from the lines above.";
  CHECK(deleted_over("a:\n\tb\n    c\n", 6, 10, true) == mixed);
  CHECK(deleted_over("a:\n\tb\n    c\n", 6, 11, true) == mixed);
  CHECK(deleted_over("a:\n\tb\n    c\n", 6, 10) == "Unexpected indentation.");
}

// The end of input is named in words, never by its table name.
void the_end_of_input_is_named_in_words() {
  const auto engine = tmsg::generated::MessageG::createParser();
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Inserted;
  d.element = 0;
  CHECK(cursiv::DefaultParserErrorMessageProvider{}.buildMessage(
            engine->getGrammar(), d, "1;") == "Expecting end of input.");
}

void an_expected_line_end_is_spelled_on_one_line() {
  const auto engine = tmsg::generated::MessageG::createParser();
  CHECK(message_for(*engine, "line:1", std::nullopt) == R"(Expecting '\n'.)");
}

}  // namespace

int main() {
  a_tight_region_deletion_still_names_the_expectation();
  a_repair_reports_a_bound_that_stops_competing_readings();
  an_unwound_token_matching_the_expectation_is_not_echoed_twice();
  a_token_spelled_by_a_named_terminal_is_not_echoed();
  a_long_deletion_does_not_split_a_multibyte_character();
  quotes_trim_before_shortening_and_flatten_line_breaks();
  a_refused_indentation_says_so();
  deletions_on_one_long_line_are_worded_in_linear_time();
  a_tab_and_space_mix_says_so();
  the_end_of_input_is_named_in_words();
  an_expected_line_end_is_spelled_on_one_line();
  return cursiv::test::report("DefaultParserErrorMessageProvider_test");
}
