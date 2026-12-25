// The documentation-comment model, on strings alone: nothing here needs a
// service, a document or a CST.

#include "cursiv/documentation/DocComment.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace {

[[nodiscard]] bool is_doc(std::string_view text) {
  return cursiv::isDocComment(text);
}

// The delimiters decide: first line starts with `start`, last line ends with
// `end`, whitespace tolerated on both sides, middle lines never examined.
void the_delimiters_decide() {
  CHECK(is_doc("/** x */"));
  CHECK(is_doc("/**\n * x\n */"));
  CHECK(is_doc(" /** x */"));
  CHECK(is_doc("/** A \n B */"));
  CHECK(!is_doc("/* x */"));
  CHECK(!is_doc(""));
  CHECK(!is_doc("/** x"));
  CHECK(!is_doc("x */"));
  CHECK(!is_doc("/**"));
  // A captured final newline puts the end marker on the wrong line.
  CHECK(!is_doc("/** x */\n"));
}

// Overlapping markers are legal: nothing forbids the end starting inside the
// start on a single line.
void overlapping_markers_are_legal() { CHECK(is_doc("/**/")); }

// The whitespace class is spelled bytes: ASCII blanks are tolerated around
// the markers, a Unicode blank is not one, and CRLF splits lines.
void whitespace_is_bytes() {
  CHECK(is_doc("/** x */  "));
  CHECK(is_doc("/**\r\n * x\r\n */"));
  CHECK(!is_doc("  "));
  // U+00A0, a blank to a Unicode reader, is not one here: a trailing NBSP
  // stays in the rendered line.
  CHECK(!is_doc("\xC2\xA0/** x */"));
  CHECK(cursiv::parseDocComment("/** A\xC2\xA0 */").toString() == "A\xC2\xA0");
}

// The markers are configurable, field by field: an omitted field keeps its
// default rather than disabling the test.
void the_markers_are_configurable() {
  const cursiv::DocCommentParseOptions xml{.start = "<!--", .end = "-->"};
  CHECK(cursiv::isDocComment("<!-- A \n B -->", xml));
  CHECK(!cursiv::isDocComment("/** x */", xml));

  const cursiv::DocCommentParseOptions partial{.start = "/**"};
  CHECK(cursiv::isDocComment("/** x */", partial));
}

// An empty marker disables its half of the test.
void an_empty_marker_disables_its_half() {
  const cursiv::DocCommentParseOptions noEnd{.end = ""};
  CHECK(cursiv::isDocComment("/** x", noEnd));
  const cursiv::DocCommentParseOptions noStart{.start = ""};
  CHECK(cursiv::isDocComment("x */", noStart));
}

// The first of the name wins, all of them come in document order, and only
// top-level block tags answer: an inline tag lives inside its paragraph.
void the_tag_queries_read_the_top_level() {
  const cursiv::DocComment comment = cursiv::parseDocComment(
      "/**\n * @param a\n * @param b {@link Value}\n * @returns c\n */");
  CHECK(comment.getTags("param").size() == 2);
  const cursiv::DocCommentNode* const first = comment.getTag("param");
  CHECK(first != nullptr && first == comment.getTags("param")[0]);
  const cursiv::DocCommentNode* const returns = comment.getTag("returns");
  CHECK(returns != nullptr && returns->name == "returns");
  CHECK(comment.getTag("missing") == nullptr);
  // The inline {@link} is a child, never an element.
  CHECK(comment.getTag("link") == nullptr);
  // Exact match: case sensitive, and the name carries no `@`.
  CHECK(comment.getTag("Param") == nullptr);
  CHECK(comment.getTag("@param") == nullptr);
}

// Only paragraphs and block tags live at the top level -- the invariant the
// tag queries rely on without re-testing `inlineTag`.
void the_top_level_holds_paragraphs_and_block_tags() {
  const cursiv::DocComment comment = cursiv::parseDocComment(
      "/** {@link X}\n * @param a\n * text\n * \n * more\n */");
  CHECK(!comment.elements.empty());
  for (const cursiv::DocCommentNode& element : comment.elements) {
    CHECK(element.kind == cursiv::DocCommentNode::Kind::Paragraph ||
          (element.kind == cursiv::DocCommentNode::Kind::Tag &&
           !element.inlineTag));
  }
}

// Children hold only lines and inline tags: a paragraph never nests, a block
// tag always ends its paragraph, and an inline tag holds at most one line.
void children_hold_lines_and_inline_tags() {
  const cursiv::DocComment comment = cursiv::parseDocComment(
      "/** pre {@link A B} post\n * @param x the @deprecated thing\n */");
  CHECK(comment.elements.size() == 2);
  for (const cursiv::DocCommentNode& element : comment.elements)
    for (const cursiv::DocCommentNode& child : element.children) {
      CHECK(child.kind != cursiv::DocCommentNode::Kind::Paragraph);
      CHECK(child.kind != cursiv::DocCommentNode::Kind::Tag || child.inlineTag);
      if (child.kind == cursiv::DocCommentNode::Kind::Tag) {
        CHECK(child.children.size() <= 1);
        if (!child.children.empty())
          CHECK(child.children[0].kind == cursiv::DocCommentNode::Kind::Line);
      }
    }
}

// An empty {@link} still parses: an inline tag holding an empty line.
void an_empty_inline_link_still_parses() {
  const cursiv::DocComment comment =
      cursiv::parseDocComment("/** pre {@link} post */");
  const std::string text = comment.toString();
  CHECK(text.find("pre") != std::string::npos);
  CHECK(text.find("post") != std::string::npos);
}

void unfinished_inline_tags_leave_the_following_line_readable() {
  std::string unfinished;
  for (unsigned i = 0; i < 4096; ++i) unfinished += "{@link x ";
  unfinished.pop_back();
  const auto comment = cursiv::parseDocComment(
      "/** " + unfinished + "\n * {@link https://example.org shown}\n */");
  const std::string rendered = comment.toMarkdown();
  CHECK(rendered.starts_with(unfinished));
  CHECK(rendered.ends_with("[shown](https://example.org)"));
  CHECK(cursiv::parseDocComment("/** {@link x\r {@link https://a label} */")
            .toMarkdown()
            .ends_with("[label](https://a)"));
  // A lone CR ends the line as LF does, so the tag it splits stays text.
  for (const std::string_view eol : {"\n", "\r"})
    CHECK(cursiv::parseDocComment("/** {@bad x {@link " + std::string(eol) +
                                  "https://a label} */")
              .toMarkdown() == "{@bad x {@link\nhttps://a label}");
}

// LF, CRLF and a lone CR each end a line, as `TextDocument` counts them: the
// text and every range read the same under the three.
void every_line_ending_splits_lines() {
  const auto parse = [](std::string_view eol) {
    std::string text;
    for (const std::string_view line :
         {"/**", " * first", " *", " * @see second", " */"}) {
      if (!text.empty()) text += eol;
      text += line;
    }
    return std::pair{
        cursiv::parseDocComment(text),
        cursiv::TextDocument::create("file:///doc.ws", "ws", 1, text)
            .positionAt(static_cast<cursiv::TextOffset>(text.find("first")),
                        cursiv::kNoCancel)};
  };
  const auto same = [](const cursiv::DocCommentRange& a,
                       const cursiv::DocCommentRange& b) {
    return a.start.line == b.start.line &&
           a.start.character == b.start.character && a.end.line == b.end.line &&
           a.end.character == b.end.character;
  };
  const auto [lf, at] = parse("\n");
  CHECK(lf.toMarkdown() == "first\n\n*@see* — second");
  CHECK(lf.elements.size() == 2);
  CHECK(lf.range.start.line == at.line && at.line == 1);
  for (const std::string_view eol : {"\r\n", "\r"}) {
    const auto [other, otherAt] = parse(eol);
    CHECK(other.toMarkdown() == lf.toMarkdown());
    CHECK(otherAt.line == at.line && otherAt.character == at.character);
    CHECK(same(other.range, lf.range));
    CHECK(other.elements.size() == lf.elements.size());
    for (std::size_t i = 0; i < other.elements.size() && i < lf.elements.size();
         ++i)
      CHECK(same(other.elements[i].range, lf.elements[i].range));
  }
}

// Elements join with a blank line, the second paragraph keeps its leading
// space, and the whole render is trimmed.
void paragraphs_join_with_a_blank_line() {
  const cursiv::DocComment comment =
      cursiv::parseDocComment("/**\n * A\n * B\n * \n * C\n */");
  CHECK(comment.toString() == "A\n B\n\n C");
  CHECK(comment.toMarkdown() == "A\n B\n\n C");
}

// Blank lines traverse the render untouched: newlines come out as written.
void empty_lines_are_preserved() {
  const cursiv::DocComment comment =
      cursiv::parseDocComment("/** ```\nA\n\n\nB\nC\n\n``` */");
  CHECK(comment.toMarkdown() == "```\nA\n\n\nB\nC\n\n```");
}

// The line marker is decoration: present, absent, or custom, the text reads
// the same. An end marker alone on its line is no part of the paragraph.
void the_render_survives_the_markers() {
  const cursiv::DocComment starred =
      cursiv::parseDocComment("/** A \n * B \n */");
  CHECK(starred.toString() == "A\n B");
  CHECK(starred.elements.size() == 1);
  CHECK(starred.elements[0].range.end.line == 1);
  CHECK(starred.elements[0].range.end.character == 4);
  CHECK(cursiv::parseDocComment("/** A \n B */").toString() == "A\n B");
  const cursiv::DocCommentParseOptions xml{.start = "<!--", .end = "-->"};
  CHECK(cursiv::parseDocComment("<!-- A \n B -->", {}, xml).toString() ==
        "A\n B");
}

// The range spans the elements, not the delimiters; a block tag anchors on
// the `@` itself, never on the blank before it; an empty comment degenerates
// to its start.
void the_range_spans_the_elements() {
  const cursiv::DocComment tagged =
      cursiv::parseDocComment("/** A \n   *  @B  \n* @C D \n*/");
  CHECK(tagged.elements.size() == 3);
  CHECK(tagged.elements[0].kind == cursiv::DocCommentNode::Kind::Paragraph);
  CHECK(tagged.elements[0].children.size() == 1);
  CHECK(tagged.elements[0].children[0].text == " A");
  CHECK(tagged.elements[1].name == "B" && !tagged.elements[1].inlineTag);
  CHECK(tagged.elements[1].children.empty());
  CHECK(tagged.elements[1].range.start.line == 1);
  CHECK(tagged.elements[1].range.start.character == 6);
  CHECK(tagged.elements[1].range.end.character == 8);
  CHECK(tagged.elements[2].name == "C");
  CHECK(tagged.elements[2].range.start.line == 2);
  CHECK(tagged.elements[2].range.start.character == 2);
  CHECK(tagged.elements[2].range.end.character == 6);
  CHECK(tagged.elements[2].children.size() == 1);
  CHECK(tagged.elements[2].children[0].text == "D");
  CHECK(tagged.range.start.line == 0 && tagged.range.start.character == 3);
  CHECK(tagged.range.end.line == 2 && tagged.range.end.character == 6);

  const cursiv::DocComment empty = cursiv::parseDocComment("/** */");
  CHECK(empty.range.start.line == empty.range.end.line &&
        empty.range.start.character == empty.range.end.character);
}

// Every line carries its own span: start just past the line marker (a
// paragraph keeps the leading blank inside), end at the last non-blank; an
// appended empty line is a zero-width child the parent's range still covers.
void the_multiline_text_carries_line_by_line_ranges() {
  const cursiv::DocComment c =
      cursiv::parseDocComment("/** A \n   *   B  \n*C \n\n D*/");
  CHECK(c.elements.size() == 2);
  CHECK(c.range.start.line == 0 && c.range.start.character == 3);
  CHECK(c.range.end.line == 4 && c.range.end.character == 2);

  const cursiv::DocCommentNode& first = c.elements[0];
  CHECK(first.children.size() == 4);
  CHECK(first.range.start.line == 0 && first.range.start.character == 3);
  CHECK(first.range.end.line == 3 && first.range.end.character == 0);
  CHECK(first.children[0].text == " A");
  CHECK(first.children[0].range.start.character == 3);
  CHECK(first.children[0].range.end.character == 5);
  CHECK(first.children[1].text == "   B");
  CHECK(first.children[1].range.start.line == 1);
  CHECK(first.children[1].range.start.character == 4);
  CHECK(first.children[1].range.end.character == 8);
  CHECK(first.children[2].text == "C");
  CHECK(first.children[2].range.start.character == 1);
  CHECK(first.children[3].text == "");
  CHECK(first.children[3].range.start.line == 3);
  CHECK(first.children[3].range.start.character == 0);
  CHECK(first.children[3].range.end.character == 0);

  CHECK(c.elements[1].children.size() == 1);
  CHECK(c.elements[1].children[0].text == " D");
}

// The start position offsets the first line by its character, later lines by
// nothing.
void a_start_position_offsets_every_range() {
  const cursiv::DocComment c = cursiv::parseDocComment("/** A */", {4, 7});
  CHECK(c.elements.size() == 1);
  CHECK(c.elements[0].range.start.line == 4);
  CHECK(c.elements[0].range.start.character == 10);
  CHECK(c.elements[0].range.end.line == 4);
  CHECK(c.elements[0].range.end.character == 12);
}

void the_inline_tag_splits_into_line_tag_line() {
  const cursiv::DocComment c = cursiv::parseDocComment("/** A {@link B} C */");
  CHECK(c.elements.size() == 1);
  const cursiv::DocCommentNode& para = c.elements[0];
  CHECK(para.children.size() == 3);
  CHECK(para.children[0].text == " A ");
  CHECK(para.children[1].kind == cursiv::DocCommentNode::Kind::Tag);
  CHECK(para.children[1].name == "link" && para.children[1].inlineTag);
  CHECK(para.children[1].children.size() == 1);
  CHECK(para.children[1].children[0].text == "B");
  CHECK(para.children[2].text == " C");
}

// A node's range covers its children -- a tag whose last inline is a link
// reaches the link's content, and a leading inline belongs to the tag.
void a_range_covers_its_children() {
  const cursiv::DocComment c =
      cursiv::parseDocComment("/**\n * @param b {@link Value}\n */");
  CHECK(c.elements.size() == 1);
  const cursiv::DocCommentNode& tag = c.elements[0];
  CHECK(tag.range.start.character == 3 && tag.range.end.character == 24);
  CHECK(tag.children.size() == 2);
  CHECK(tag.children[1].range.end.character == 24);

  const cursiv::DocComment see =
      cursiv::parseDocComment("/** @see {@link A} */");
  CHECK(see.elements.size() == 1);
  CHECK(see.elements[0].name == "see");
  CHECK(see.elements[0].children.size() == 1);
  CHECK(see.elements[0].children[0].inlineTag);
  CHECK(see.toMarkdown() == "*@see* — A");
}

// A tag name is a letter, then letters and numbers, in any script. A name that
// cannot open stays an empty-named tag with its word as content.
void a_tag_name_is_letters_in_any_script() {
  const cursiv::DocComment accent =
      cursiv::parseDocComment("/** @\xC3\xA9tat2 oui */");
  CHECK(accent.getTag("\xC3\xA9tat2") != nullptr);

  const cursiv::DocComment digit = cursiv::parseDocComment("/** @2nd oui */");
  CHECK(digit.elements.size() == 1);
  CHECK(digit.elements[0].kind == cursiv::DocCommentNode::Kind::Tag);
  CHECK(digit.elements[0].name.empty());
  CHECK(digit.elements[0].children[0].text == "2nd oui");

  const cursiv::DocComment inlineAccent =
      cursiv::parseDocComment("/** pre {@\xC3\xA9tat X} post */");
  CHECK(inlineAccent.elements.size() == 1);
  CHECK(std::ranges::any_of(inlineAccent.elements[0].children,
                            [](const cursiv::DocCommentNode& child) {
                              return child.inlineTag &&
                                     child.name == "\xC3\xA9tat";
                            }));
}

// An empty `line` marker disables its half at the parse too: the line keeps
// its marker as text. And an empty `start` marker leaves the `line` marker to
// apply on line zero.
void an_empty_line_marker_keeps_the_line() {
  cursiv::DocCommentParseOptions noLine;
  noLine.line = "";
  const cursiv::DocComment c =
      cursiv::parseDocComment("/**\n * a\n */", {}, noLine);
  CHECK(c.toString() == "* a");

  cursiv::DocCommentParseOptions noStart;
  noStart.start = "";
  const cursiv::DocComment d =
      cursiv::parseDocComment("* a\n * b\n */", {}, noStart);
  CHECK(d.toString() == "a\n b");
}

void links_render_to_markdown() {
  CHECK(cursiv::parseDocComment("/** {@link https://example.org/} */")
            .toMarkdown() == "[https://example.org/](https://example.org/)");
  CHECK(cursiv::parseDocComment("/** {@linkcode https://example.org/} */")
            .toMarkdown() == "[`https://example.org/`](https://example.org/)");
  CHECK(cursiv::parseDocComment("/** {@linkplain https://x/ shown} */")
            .toMarkdown() == "[shown](https://x/)");
  CHECK(cursiv::parseDocComment("/** {@link Value} */").toMarkdown() ==
        "Value");
  CHECK(
      cursiv::parseDocComment("/** {@link https://x/|shown} */").toMarkdown() ==
      "[shown](https://x/)");
  // A bare `://` carries no scheme: text, never a link.
  CHECK(cursiv::parseDocComment("/** {@link ://x} */").toMarkdown() == "://x");
  CHECK(cursiv::parseDocComment("/** {@link x:////a label} */").toMarkdown() ==
        "x:////a");
  CHECK(
      cursiv::parseDocComment("/** {@link x:%2f%2fa label} */").toMarkdown() ==
      "x:%2f%2fa");
  CHECK(cursiv::parseDocComment("/** {@link x:/%2Fa label} */").toMarkdown() ==
        "x:/%2Fa");
  CHECK(cursiv::parseDocComment("/** {@link x://host//a label} */")
            .toMarkdown() == "[label](x://host//a)");
  CHECK(cursiv::parseDocComment("/** {@link file:relative label} */")
            .toMarkdown() == "[label](file:relative)");
  // The destination escapes `(`, `)` and `\`, so it holds the whole URI.
  CHECK(cursiv::parseDocComment("/** {@link https://x/a)b label} */")
            .toMarkdown() == "[label](https://x/a\\)b)");
  CHECK(cursiv::parseDocComment("/** {@link https://x/(a) label} */")
            .toMarkdown() == "[label](https://x/\\(a\\))");
  CHECK(cursiv::parseDocComment("/** {@link https://x/a\\( label} */")
            .toMarkdown() == "[label](https://x/a\\\\\\()");
  CHECK(
      cursiv::parseDocComment("/** {@link mailto:a)b label} */").toMarkdown() ==
      "[label](mailto:a\\)b)");
}

void inline_link_trims_and_falls_back_on_empty_display() {
  CHECK(cursiv::parseDocComment("/** {@link Value } */").toMarkdown() ==
        "Value");
  // No scheme: the target is written, whatever the display said.
  CHECK(cursiv::parseDocComment("/** {@link a|b } */").toMarkdown() == "a");
  CHECK(cursiv::parseDocComment("/** {@link\tA\tB} */").toMarkdown() == "A");
  CHECK(cursiv::parseDocComment("/** {@link -://x} */").toMarkdown() ==
        "-://x");
  CHECK(cursiv::parseDocComment("/** {@link mailto:x y} */").toMarkdown() ==
        "[y](mailto:x)");
}

void a_custom_link_renderer_overrides_the_default() {
  cursiv::DocCommentRenderOptions options;
  options.renderLink = [](std::string_view target, std::string_view display) {
    return std::optional<std::string>("[[" + std::string(target) + "|" +
                                      std::string(display) + "]]");
  };
  CHECK(cursiv::parseDocComment("/** {@link target shown} */")
            .toMarkdown(options) == "[[target|shown]]");
}

void single_line_tags_render_with_an_em_dash() {
  const cursiv::DocComment c =
      cursiv::parseDocComment("/** @deprecated Since 1.0 */");
  CHECK(c.toMarkdown() == "*@deprecated* — Since 1.0");
  CHECK(c.toString() == "@deprecated Since 1.0");
}

void multi_line_tags_render_each_line_on_its_own_line() {
  const cursiv::DocComment c =
      cursiv::parseDocComment("/** @deprecated Since\n1.0*/");
  CHECK(c.toMarkdown() == "*@deprecated*\nSince\n1.0");
  CHECK(c.toString() == "@deprecated\nSince\n1.0");
}

void a_custom_tag_renderer_overrides_every_tag() {
  cursiv::DocCommentRenderOptions options;
  options.renderTag = [](std::string_view name, std::string_view content,
                         bool) {
    return std::optional<std::string>("<" + std::string(name) + ":" +
                                      std::string(content) + ">");
  };
  CHECK(
      cursiv::parseDocComment("/** @deprecated soon */").toMarkdown(options) ==
      "<deprecated:soon>");
  CHECK(cursiv::parseDocComment("/** {@link target shown} */")
            .toMarkdown(options) == "<link:target shown>");
}

}  // namespace

int main() {
  the_delimiters_decide();
  overlapping_markers_are_legal();
  whitespace_is_bytes();
  the_markers_are_configurable();
  an_empty_marker_disables_its_half();
  the_tag_queries_read_the_top_level();
  the_top_level_holds_paragraphs_and_block_tags();
  children_hold_lines_and_inline_tags();
  an_empty_inline_link_still_parses();
  unfinished_inline_tags_leave_the_following_line_readable();
  every_line_ending_splits_lines();
  paragraphs_join_with_a_blank_line();
  empty_lines_are_preserved();
  the_render_survives_the_markers();
  the_range_spans_the_elements();
  the_multiline_text_carries_line_by_line_ranges();
  a_start_position_offsets_every_range();
  the_inline_tag_splits_into_line_tag_line();
  a_range_covers_its_children();
  a_tag_name_is_letters_in_any_script();
  an_empty_line_marker_keeps_the_line();
  links_render_to_markdown();
  inline_link_trims_and_falls_back_on_empty_display();
  a_custom_link_renderer_overrides_the_default();
  single_line_tags_render_with_an_em_dash();
  multi_line_tags_render_each_line_on_its_own_line();
  a_custom_tag_renderer_overrides_every_tag();
  return cursiv::test::report("DocComment_test");
}
