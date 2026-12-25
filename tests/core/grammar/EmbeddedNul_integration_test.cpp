// The view's length ends the document. An embedded NUL is content, and no
// terminator is required after the view.

#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "sentblob/generated/Blob/Module.hpp"
#include "sentfree/generated/Free/Module.hpp"
#include "sentword/generated/Word/Module.hpp"
#include "support/World.hpp"

namespace {

using support::parses;

const cursiv::Parser& sentblob() {
  return support::parser_of<&tsent::generated::Blob::createParser>();
}
const cursiv::Parser& sentword() {
  return support::parser_of<&tsent::generated::Word::createParser>();
}
const cursiv::Parser& sentfree() {
  return support::parser_of<&tsent::generated::Free::createParser>();
}

// A document with a NUL embedded, counted among its bytes.
[[nodiscard]] std::string doc(std::string_view a, std::string_view b) {
  std::string s(a);
  s.push_back('\0');
  s.append(b);
  return s;
}

// The text of the first leaf, which is the token every check below is about.
[[nodiscard]] std::string first_leaf(const cursiv::Parser& engine,
                                     std::string_view text) {
  const cursiv::ParseResult r = engine.parse(text, cursiv::kNoCancel);
  if (!r.accepted) return "<refused>";
  const cursiv::Cst& cst = r.cst();
  for (cursiv::NodeId i = 0; i < cst.size(); ++i)
    if (cst[i].subtreeSize == 1) return std::string(cst.text(i));
  return "<no leaf>";
}

void a_bounded_view_ends_the_document() {
  // The semicolon just outside the view must not finish the document.
  const std::string_view text = "abc;";
  CHECK(parses(sentword(), text));
  CHECK(!parses(sentword(), text.substr(0, 3)));
  cursiv::Cst cst(text);
  cst.reset(std::string_view{});
  CHECK(cst.text().empty());
  CHECK(cst.text().data() != nullptr);
}

// A negated class admits every other byte, including NUL. The run crosses
// NULs until the semicolon or the view's end.

void a_class_that_admits_nul_crosses_it() {
  const std::string d = doc("ab", "cd;");
  // Accepted, and the token is the five bytes before the `;`, the embedded NUL
  // among them. Read the byte as an end and the run would stop at 2 and the
  // document be refused on a `\0` the grammar plainly allows.
  CHECK(parses(sentblob(), d));
  CHECK(first_leaf(sentblob(), d) == doc("ab", "cd"));
  CHECK(first_leaf(sentblob(), d).size() == 5);
  // A token that is nothing but a NUL: one byte of content.
  const std::string only = doc("", ";");
  CHECK(only.size() == 2);
  CHECK(parses(sentblob(), only));
  CHECK(first_leaf(sentblob(), only).size() == 1);
  CHECK(first_leaf(sentblob(), only)[0] == '\0');

  // Several NULs in one run.
  std::string many = doc("a", "b");
  many = doc(many, "c;");  // "a\0b\0c;"
  CHECK(many.size() == 6);
  CHECK(parses(sentblob(), many));
  CHECK(first_leaf(sentblob(), many).size() == 5);

  // Without the closing `;` the run reaches
  // the end of the document and the rule refuses -- it does not read on.
  CHECK(!parses(sentblob(), doc("ab", "cd")));
}

void a_class_that_refuses_nul_stops_on_it() {
  // The run ends on the embedded byte -- exactly where the bounded loop ended
  // it -- so the `;` is not where the rule wants it and the document refuses.
  CHECK(!parses(sentword(), doc("ab", "cd;")));
  // ...and the same bytes without the NUL are accepted, which is what makes
  // the refusal above about the byte and not about the shape.
  CHECK(parses(sentword(), "abcd;"));
  CHECK(first_leaf(sentword(), "abcd;") == "abcd");
  // A run that reaches the view's end is a complete token.
  CHECK(!parses(sentword(), "abcd"));  // the run ends, the `;` is missing
  // Trivia refuses it too -- `s` is space/tab/newline and holds no NUL, so the
  // skip run stops on the byte instead of crossing it.
  CHECK(parses(sentword(), "  abcd ;"));
  CHECK(!parses(sentword(), doc("  ", "abcd;")));
}

void any_takes_the_byte_and_stops_at_the_end() {
  // `any` is a width, and a NUL is one byte wide: three of them cross it.
  CHECK(parses(sentfree(), doc("a", "b!")));
  CHECK(first_leaf(sentfree(), doc("a", "b!")).size() == 3);
  // ...and `any` still fails where there is nothing left, which is what keeps
  // `eof` meaning "no bytes left" rather than "a NUL stands here".
  CHECK(!parses(sentfree(), "ab!"));
  CHECK(!parses(sentfree(), doc("a", "b")));
}

// The test has its own grammar: an example language would compile the longest
// grammar of the tree again, and the test is about the engine at the byte.

// A quoted run whose class admits the byte, as a JSON string's does.
void a_quoted_run_takes_the_byte() {
  // The token is the five bytes of `"x\0y"`, NUL included -- not the two the
  // string would have if the byte ended it.
  const std::string d = doc("\"x", "y\"");
  CHECK(d.size() == 5);
  CHECK(parses(sentword(), d));
  CHECK(first_leaf(sentword(), d) == d);
  // ...and the byte outside the quotes still starts nothing.
  CHECK(!parses(sentword(), doc("\"xy\"", "")));
}

// A run up to a literal closer, and one up to end of line: the two shapes a
// block and a line comment take. The closer is searched for, so a byte inside
// the run does not stop the search.
void a_run_up_to_a_closer_takes_the_byte() {
  CHECK(parses(sentword(), doc("/* a", "b */ name;")));
  // The line comment's closer is zero width, which is the other arm of the
  // same run.
  CHECK(parses(sentword(), doc("// a", "b\nname;")));
}

}  // namespace

int main() {
  a_bounded_view_ends_the_document();
  a_class_that_admits_nul_crosses_it();
  a_class_that_refuses_nul_stops_on_it();
  any_takes_the_byte_and_stops_at_the_end();
  a_quoted_run_takes_the_byte();
  a_run_up_to_a_closer_takes_the_byte();
  return cursiv::test::report("EmbeddedNul_integration_test");
}
