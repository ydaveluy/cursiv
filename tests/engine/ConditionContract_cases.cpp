#include <algorithm>
#include <chrono>
#include <source_location>
#include <string>
#include <string_view>

#include "ConformanceTest.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/ConditionContractGrammar.hpp"
#include "support/CaretOffers.hpp"
#include "support/Slowdown.hpp"

namespace condition_contract_cases {

// What a condition in a rule tests: the token the lexer chooses among the
// terminals the parser can take there.

using conformance_test::Entry;
using conformance_test::expect;
using conformance_test::parser;
using conformance_test::repaired;
using tcondcontract::Holder;
using enum cursiv::DiagnosticKind;

namespace {

void reads_as(std::string_view text, std::string_view name,
              std::source_location at = std::source_location::current()) {
  conformance_test::tree<Holder>(
      {""}, text, [=](const auto& n) { return n.name == name; }, at);
}

}  // namespace

void run() {
  const Entry plain{""};
  expect(plain, "nullableprefix x", true);
  expect(plain, "nullableprefix ~~{}x", true);
  expect(plain, "nullableprefix ~~{x", false);
  expect(plain, "spec1 ab", false);
  expect(plain, "spec1 a b", true);
  expect(plain, "spec2 AS", false);
  expect(plain, "spec2 ASX", true);
  expect(plain, "spec3 let", false);
  expect(plain, "spec3 letter", true);
  expect(plain, "spec4 <<", true);
  expect(plain, "spec4 <", false);
  expect(plain, "tokand <<", false);
  expect(plain, "tokandnot <<", true);
  expect(plain, "tokandnot <", false);
  expect(plain, "tokphrase <<", false);
  expect(plain, "tokwhole <<", true);
  expect(plain, "tokchoice <<", true);
  expect(plain, "tokchoice x", false);
  expect(plain, "condskip x_y", true);
  expect(plain, "condskip xy", true);
  expect(plain, "condskip x y", false);
  expect(plain, "joined ==", false);
  expect(plain, "joined = =", true);
  expect(plain, "head abc", false);
  reads_as("head a", "N:a");
  expect(plain, "head bc", false);
  expect(plain, "inside abc", true);
  expect(plain, "inside a", true);
  expect(plain, "inside bc", false);
  reads_as("same abc", "N:abc");
  expect(plain, "same aBc", false);
  expect(plain, "other abc", false);
  reads_as("other aBc", "N:aBc");
  expect(plain, "word if", true);
  expect(plain, "notword if", false);
  expect(plain, "litword if", true);
  expect(plain, "litnotword if", false);
  expect(plain, "notif if", false);
  reads_as("notif iff", "I:iff");
  reads_as("argv ARGV", "I:ARGV");
  expect(plain, "argv argv", false);
  expect(plain, "first a bc", false);
  expect(plain, "phrase a bc", true);
  expect(plain, "given abx", true);
  expect(plain, "given ab", false);
  expect(plain, "made ab", true);
  expect(plain, "made abx", false);
  expect(plain, "made a b", true);
  reads_as("blank a", "I:a");
  expect(plain, "closea }", true);
  expect(plain, "closeb }", true);
  expect(plain, "opener (", false);
  expect(plain, "nest x if(", true);
  expect(plain, "nest x if:", false);
  expect(plain, "nest x y:", true);
  reads_as("shared if", "I:if");
  reads_as("shared iffy", "I:iffy");
  reads_as("shared x", "I:x");
  expect(plain, "sharedkw if", false);
  reads_as("sharedkw if(", "");
  reads_as("sharedkw iffy", "I:iffy");
  expect(plain, "real ifx", false);
  expect(plain, "real if x", true);
  expect(plain, "absorb:x y", false);
  expect(plain, "absorbnot:x y", true);
  expect(plain, "absorbnot:x", false);
  expect(plain, "eat:b()", true);
  expect(plain, "eatkw:b()", true);
  expect(plain, "eatnot:a()", true);
  expect(plain, "eatnot:b()", false);
  expect(plain, "commit <<", true);
  expect(plain, "commit < x <<", true);
  expect(plain, "run x:y end", true);
  expect(plain, "run end", true);
  expect(plain, "run x:y z:w end", true);
  expect(plain, "stopc xab", false);
  expect(plain, "stope xab", false);
  expect(plain, "pair a b", true);
  expect(plain, "pair ab", true);
  expect(plain, "pair a c", false);
  expect(plain, "notpair !", true);
  expect(plain, "notpair ab", true);
  expect(plain, "notpair a c", true);
  expect(plain, "notpair a b", false);
  expect(plain, "nested [[[]]]!", false);
  expect(plain, "nested [[]!", true);
  expect(plain, "nested []]!", true);
  expect(plain, "paren (", true);
  expect(plain, "sepend x:1,end", false);
  expect(plain, "sepend x:1 , end", false);
  expect(plain, "sepend ,end", true);
  expect(plain, "seplist x:1", true);
  expect(plain, "seplist x:1,y:2", true);
  expect(plain, "seplist x:1,end", false);
  expect(plain, "expand <<", true);
  expect(plain, "expand < x <<", true);
  // A condition at the head of an operand leaves a sibling arm its own tokens,
  // however the operand is called.
  expect(plain, "direct - x", true);
  expect(plain, "direct - >", true);
  expect(plain, "direct ->", true);
  expect(plain, "climbed - x + y", true);
  expect(plain, "climbed - >", true);
  expect(plain, "climbed ->", true);
  // A name its test refuses further on is read again as an `a` then a name.
  for (const std::string rule : {"split", "splittext"}) {
    expect(plain, rule + " x ab", true);
    expect(plain, rule + " x abc", true);
    expect(plain, rule + " x a b c", true);
    expect(plain, rule + " x a", false);
  }
  expect(plain, "ended:dbd", true);
  expect(plain, "ended:dacd", false);
  expect(plain, "ended:dbcd", false);
  expect(plain, "ended:d bc d", false);
  expect(plain, "denied:bd", true);
  expect(plain, "denied:bcd", false);
  expect(plain, "denied:bc d", false);
  expect(plain, "numbered:2c cccc", true);
  expect(plain, "numbered:2c cc cc", true);
  expect(plain, "numbered:1c cccc", false);
  expect(plain, "numbered:1c cc cc", false);
  expect(plain, "noword:2c cccc", false);
  expect(plain, "noword:2c cc cc", false);
  expect(plain, "noword:1c cccc", true);
  expect(plain, "noword:1c cd", true);
  reads_as("abc", "abc");
  expect(plain, "classed:{a}", true);
  expect(plain, "classed:{a b}", false);
  expect(plain, "classed:a", true);
  expect(plain, "spelled:{a}", true);
  expect(plain, "spelled:{a b}", false);
  expect(plain, "spelled:a", true);
  expect(plain, "@ REM hi\nx", false);
  expect(plain, "@ REM\nx", false);
  expect(plain, "% REM hi\nx", true);
  expect(plain, "% REM\nx", true);
  expect(plain, "tie:if", true);
  expect(plain, "tie:if ;", true);
  expect(plain, "named:-", true);
  expect(plain, "named:- -", true);
  expect(plain, "named:- !", true);
  expect(plain, "named:- b", true);
  expect(plain, "named:-=", true);
  expect(plain, "named:- b !", true);
  expect(plain, "named:b", false);
  expect(plain, "led:- b", true);
  expect(plain, "led:- : - b", true);
  expect(plain, "led:-= : - b", true);
  expect(plain, "led:- : -= b", false);
  expect(plain, "led:- :", false);
  expect(plain, "held:k x y - b", true);
  expect(plain, "held:k x y - c", true);
  expect(plain, "held:k x y -= c", true);
  expect(plain, "held:k x y -= b", false);
  expect(plain, "held:k x y b", false);
  expect(plain, "wrapped:k x y - b", true);
  expect(plain, "wrapped:k x y q - b", true);
  expect(plain, "wrapped:k x y - c", true);
  expect(plain, "wrapped:k x y -= b", false);
  expect(plain, "quote:a';", true);
  expect(plain, "quote:a'';", true);
  expect(plain, "quote:a''", true);
  expect(plain, "quote:a;a'';", true);
  expect(plain, "quote:'b'' ;", true);
  expect(plain, "quote:a'' b", false);
  expect(plain, "doing:{do a; while (b)}", true);
  expect(plain, "doing:do a while (b);", false);
  // Each `do` the text leaves open needs a `;` before its `while`: more of them
  // than a search follows are closed one token at a time.
  for (const int levels : {12, 5000}) {
    std::string open = "doing:";
    for (int level = 0; level < levels; ++level) open += "do ";
    const auto r = parser().parse(open += 'a', cursiv::kNoCancel);
    CHECK(r.accepted && r.value != nullptr && !r.diagnostics.empty() &&
          std::ranges::none_of(r.diagnostics, [](const auto& d) {
            return d.kind == Incomplete;
          }));
  }
  expect(plain, "worded:local n = record {}", true);
  expect(plain, "worded:local n = other {}", false);
  // The word a test reads in a name is inserted at the end of the text.
  repaired<tcondcontract::Doc>(plain, "worded:local n =", {{Inserted, 16, 16}});
  expect(plain, "listed:<a> * b * c </a>", true);
  expect(plain, "listed:<a> * b <c> </a>", false);
  // The `<` `/` an item's end looks for is inserted at the end of the text.
  repaired<tcondcontract::Doc>(plain, "listed:<a> * b", {{Inserted, 14, 14}});
  expect(plain, "trailing:a:<x> is b:<y> is c:<z> ( )", true);
  expect(plain, "trailing:b:<y> is a:<x> is", true);
  expect(plain, "trailing:c:<z> (w)", false);
  // Its first word settles the condition, whatever text follows: a completion
  // after many items has nothing left to try both ways.
  std::string items = "begun:";
  for (int item = 0; item < 40; ++item) items += "fun a ";
  expect(plain, items, true);
  caret_offers::check_offers(parser(), items + "<|>", {"fun"});
  expect(plain, "parting:ccx;a;", true);
  caret_offers::check_offers(parser(), "parting:ccx;<|>;", {"a"});
  const auto begin = std::chrono::steady_clock::now();
  caret_offers::check_offers(parser(), "paired:" + std::string(32, 'c') + "<|>",
                             {";", "c"});
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::seconds(support::kSlowdown));
  for (const std::string_view text : {"reread:x =", "reread:x =="})
    conformance_test::tree<tcondcontract::Names>(
        plain, text, [=](const tcondcontract::Names& n) {
          const bool late = cursiv::ast_cast<Holder>(n.of.front()) != nullptr;
          return late == text.ends_with("==");
        });
  // A longer token that no action can take under the gap read before it is
  // read again as the shorter ones.
  conformance_test::tree<tcondcontract::Names>(
      plain, "marked:a\n[[x] ];", [](const tcondcontract::Names& n) {
        const auto* name = cursiv::ast_cast<tcondcontract::Sum>(n.of.front());
        return n.of.size() == 1 && name != nullptr && name->op == "]";
      });
  expect(plain, "marked:a [[x]]\nb;", true);
  conformance_test::tree<tcondcontract::Names>(
      plain, "lined:a\n++b", [](const tcondcontract::Names& n) {
        const auto* next = cursiv::ast_cast<tcondcontract::Sum>(n.of.back());
        return n.of.size() == 2 && next != nullptr && next->op == "++";
      });
  conformance_test::tree<tcondcontract::Names>(
      plain, "lined:a\n+b",
      [](const tcondcontract::Names& n) { return n.of.size() == 1; });
  expect(plain, "lined:a++\nb", true);
  // The word refused for one item is read again by the item after it.
  conformance_test::tree<tcondcontract::Names>(
      plain, "linked:dcda", [](const tcondcontract::Names& n) {
        return n.of.size() == 2 &&
               cursiv::ast_cast<tcondcontract::Sum>(n.of.front()) != nullptr;
      });
  conformance_test::tree<tcondcontract::Names>(
      plain, "letters:adad", [](const tcondcontract::Names& n) {
        return n.of.size() == 2 &&
               cursiv::ast_cast<tcondcontract::Names>(n.of.front()) != nullptr;
      });
  // The very terminal a condition names may read what it refuses.
  conformance_test::tree<tcondcontract::Names>(
      plain, "finals:cdcd", [](const tcondcontract::Names& n) {
        const auto* last = cursiv::ast_cast<tcondcontract::Names>(n.of.back());
        return n.of.size() == 2 && last != nullptr && last->of.size() == 2;
      });
  for (const std::string_view text : {"spaced:-a a;", "spaced:-a\nb;"})
    expect(plain, text, true);
  expect(plain, "spaced:-a a a;", false);
  // A condition goes on from the token its place reads, not from a longer one
  // it tried.
  conformance_test::tree<tcondcontract::Names>(
      plain, "halved:abcabc",
      [](const tcondcontract::Names& n) { return n.of.size() == 4; });
  expect(plain, "fronted:aa!", true);
  // A repair keeps the reading that took the mark.
  repaired<tcondcontract::Names>(plain, "fronted:aa!!", {{Deleted, 11, 12}});
  // Text dropped where a choice begins leaves the whole choice to what follows.
  caret_offers::check_offers(parser(), "clauses:ab!!; <|>ba;",
                             {"KEY", "LABEL"});
  caret_offers::check_offers(parser(), "clauses:ab!b<|>;", {"("});
  // Dashes that do not stand apart from the name are read again as joined to
  // it.
  for (const std::string_view text :
       {"dashed:a--b;", "dashed:a --b;", "dashed:a +b;"})
    conformance_test::tree<tcondcontract::Names>(
        plain, text, [&](const tcondcontract::Names& n) {
          return n.of.size() == (text.find(' ') == text.npos ? 2 : 3);
        });
  expect(plain, "dashed:a+b;", false);
  // Where both read the text, the alternative written first is taken.
  const auto whole = [](const auto&) { return true; };
  conformance_test::tree<tcondcontract::Names>(plain, "sided:a!", whole);
  conformance_test::tree<Holder>(plain, "sided:a", whole);
  conformance_test::tree<tcondcontract::Sum>(plain, "sided:-!", whole);
  conformance_test::tree<tcondcontract::Names>(plain, "bare:a", whole);
  conformance_test::tree<Holder>(plain, "bare:a?", whole);
  // A condition reads the whole word, not the start of it another terminal
  // read.
  expect(plain, "asked:a!", true);
  expect(plain, "asked:aA!", false);
  expect(plain, "keyedtext:ba;", true);
  expect(plain, "keyahead:dcd", true);
  expect(plain, "keyahead:dbcd", false);
  expect(plain, "keyedword:bd", true);
  expect(plain, "keyedword:bcd", false);
  expect(plain, "askedword:cb", true);
  expect(plain, "askedword:ab", true);
  expect(plain, "askedword:abb", true);
  for (const std::string_view text : {"choice:ab",
                                      "choice:a b",
                                      "choice:+b",
                                      "signed:ab",
                                      "signed:+ab",
                                      "turns:--b",
                                      "turns:+--b",
                                      "turns:- -b",
                                      "word:bcb",
                                      "word:bc b",
                                      "parts:ab(",
                                      "parts:cd(",
                                      "parts:ax",
                                      "partsone:ab(",
                                      "partsone:cd(",
                                      "partsnot:ab(",
                                      "onlynamed:bb",
                                      "onlynamed:bcbb",
                                      "bothrefuse:ba",
                                      "bothrefuse:bba",
                                      "bothrefuse:a",
                                      "refusing:a b",
                                      "unended:ab",
                                      "unended:a b",
                                      "implying:a end!",
                                      "toend:a",
                                      "toend:a;",
                                      "toend:a;;",
                                      "implyingtwice:a end;b",
                                      "implyingtwice:[a end",
                                      "implyingtwice:[a b end",
                                      "wantedtwice:(cbx",
                                      "wantedtwice:(x",
                                      "wantedtwice:[cb",
                                      "nottoend:b",
                                      "nottoend:a b"})
    expect(plain, text, true);
  for (const std::string_view text :
       {"choice:+ab", "turns:+b", "word:bbcb", "parts:ab", "partsone:ab",
        "partsnot:cd(", "refusing:ab", "unended:a", "implying:a end",
        "implyingtwice:a end", "implyingtwice:[a end end", "toend:a;b",
        "nottoend:a", "nottoend:a a"})
    expect(plain, text, false);
  expect(plain, "wordagain:bada", true);
  expect(plain, "unclosed:{ab;", true);
  expect(plain, "unclosed:{x.", true);
  expect(plain, "unclosed:{ab}.", false);
  expect(plain, "lettered:- ab;", true);
  expect(plain, "lettered:-\nab c;", true);
  caret_offers::check_offers(parser(), "pairing:ab <|>", {"-"});
  caret_offers::check_offers(parser(), "joining:-<|>", {"--"});
  caret_offers::check_offers(parser(), "lettered:- ab<|>", {";"});
  caret_offers::check_offers(parser(), "lettered:- a<|>", {";", "b"});
  // A word too many is no token left open, though a state could read it on.
  caret_offers::check_offers(parser(), "starred:- a:* ab<|> ;", {";"});
  // The word before the caret stays the one read, though the text typed there
  // may lengthen it.
  expect(plain, "stretched:-ba;", true);
  caret_offers::check_offers(parser(), "stretched:-ba<|>", {";", "WORD"});
  caret_offers::check_offers(parser(), "stretched:-bab<|>", {"WORD", "a"});
  // A condition that reads far waits for what is still to be written.
  for (const std::string_view text : {"flagged:<|>", "flagged:<ab <|>"})
    caret_offers::check_offers(parser(), text, {"<", ">", "FLAG", "ID"});
  // The text a condition refuses is read again whatever hides it: a trivia
  // before the refused token, a token told past its end, a condition that reads
  // nothing.
  for (const std::string_view text :
       {"dashes:d-a", "late:dab", "guarded:dad", "last:d-", "onlines:d\nb",
        "voids:d\nb", "links:d--9-", "called:d b", "broken:d\nb",
        "twowords:d b a"})
    conformance_test::tree<tcondcontract::Names>(
        plain, text, [](const tcondcontract::Names& n) {
          return cursiv::ast_cast<tcondcontract::Names>(n.of.front()) !=
                 nullptr;
        });
  // No token ends the last operand: it is given up, and the text before it
  // keeps its tree.
  expect(plain, "stranded:a + b", true);
  for (const std::string_view text :
       {"stranded:a + b!", "stranded:a + b # !"}) {
    repaired<Holder>(plain, text, {{Incomplete, text.size() - 1, text.size()}},
                     [](const Holder& n) {
                       return n.sum != nullptr && n.sum->right != nullptr &&
                              n.sum->right->name == "b";
                     });
    cursiv::test::expectValidTree(parser(), text);
  }
}

}  // namespace condition_contract_cases

namespace template_tail_cases {

using conformance_test::expect;

// A template tail is lexed only where a template continuation can stand.

void run() {
  const conformance_test::Entry plain{""};
  expect(plain, "function f { x = 1 }", true);
  expect(plain, "function f { x = `a${1}b` }", true);
  expect(plain, "function f { x = 1 }\nfunction g { x = `a${1}b` }", true);
  expect(plain, "function f { x = 1 }\nfunction g { y = 2; x = `a${z = 1}b` }",
         true);
  expect(plain, "function f { x = `a${1}b`; y = 2 }\nfunction g { x = 1 }",
         true);
  expect(plain, "function f { x = 1 }\nfunction g { x = `a${1` }", false);
}

}  // namespace template_tail_cases
