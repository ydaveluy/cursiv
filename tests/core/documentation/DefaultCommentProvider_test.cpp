// The CommentProvider contract: the comment is returned as written, only the
// bound rule answers, the root reads its whole leading trivia, and a node with
// no document or CST answers nothing. The grammar is the test's own.

#include "cursiv/documentation/DefaultCommentProvider.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "comments/generated/Comments/Module.hpp"
#include "core/documentation/CommentsGrammar.hpp"
#include "cursiv/AstAssertions.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/documentation/CommentNode.hpp"
#include "cursiv/documentation/CommentProvider.hpp"
#include "cursiv/documentation/DocComment.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/WorkspaceWorld.hpp"

namespace {

namespace ast = tcomment::ast;

// The language in a workspace of its own, and one document built in it.
struct World : support::World<> {
  const cursiv::CoreServices* language =
      &support::add_language<cursiv::CoreServices>(
          shared, {"t", {".t"}, {}},
          tcomment::generated::Comments::createParser(),
          tcomment::generated::Comments::createAstReflection());
  const cursiv::Document& document;
  const ast::Doc& root;

  explicit World(std::string text)
      : document(*built("file:///t.t", std::move(text))),
        root(*document.parseResult.valueAs<ast::Doc>()) {}

  [[nodiscard]] std::optional<std::string> comment(
      const cursiv::AstNode& node) const {
    return language->commentProvider->getComment(node, &document);
  }
  // The comment of the element `at`.
  [[nodiscard]] std::optional<std::string> comment(std::size_t at) const {
    return comment(*root.elements.at(at));
  }
};

// The comment found through the node, its tags read at their place in the
// document. Reading every comment of a long file costs the comments, not the
// file or the line before each: the time is the proof.
void comments_read_without_the_file_before_them() {
  for (const std::string_view after : {"\n", " "}) {
    std::string text;
    for (unsigned i = 0; i < 20000; ++i)
      text += "/** @uuid x */ entity E" + std::to_string(i) + " { }" +
              std::string(after);
    const World w(text);
    const cursiv::Cst& cst = w.document.parseResult.cst();
    const auto begin = std::chrono::steady_clock::now();
    std::uint32_t last = 0;
    for (cursiv::NodeId id = 0; id < cst.size(); ++id)
      if (cst[id].isHidden() && cst.text(id).starts_with("/**"))
        last = cursiv::parseDocComment(w.document, id).range.start.line;
    CHECK(last == (after == "\n" ? 19999u : 0u));
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2));
  }
}

void a_comment_node_gives_its_tags_their_place() {
  const std::string text =
      "entity Before { } /** @first é one\r\n * @second two\n */ entity Person "
      "{ }\n";
  const World w(text);
  const std::vector<std::string> names{"ML_COMMENT"};
  const cursiv::NodeId id =
      cursiv::findCommentNode(w.document, *w.root.elements.at(1), names);
  CHECK(id != cursiv::kNoNode);
  if (id == cursiv::kNoNode) return;
  CHECK(w.document.parseResult.cst().text(id).starts_with("/** @first"));
  const cursiv::DocComment doc = cursiv::parseDocComment(w.document, id);
  const auto spelled = [&](const cursiv::DocCommentRange& range) {
    return text.substr(range.start.offset,
                       range.end.offset - range.start.offset);
  };
  const cursiv::DocCommentNode* const first = doc.getTag("first");
  CHECK(first != nullptr);
  if (first != nullptr) CHECK(spelled(first->range).starts_with("@first"));
  const cursiv::DocCommentNode* const second = doc.getTag("second");
  CHECK(second != nullptr);
  if (second != nullptr) {
    CHECK(spelled(second->range).starts_with("@second"));
    CHECK(second->range.start.line == 1);
    CHECK(spelled(second->range).ends_with("two"));
  }
  CHECK(cursiv::findCommentNode(w.document, *w.root.elements.at(0), names) ==
        cursiv::kNoNode);
}

// The delimiters are part of the answer: a reader downstream tells a
// documentation comment by them.
void a_doc_comment_answers_as_written() {
  const World w("/** The person. */\nentity Person { }\n");
  CHECK(w.comment(0) == "/** The person. */");
}

void the_node_alone_finds_its_document() {
  const World w("/** The person. */\nentity Person { }\n");
  CHECK(w.language->commentProvider->getComment(*w.root.elements.at(0)) ==
        "/** The person. */");
}

// A plain block is the same ML_COMMENT rule: the provider answers it as
// written and the consumer decides what is documentation.
void a_plain_block_answers_as_written() {
  const World w("/* plain */\nentity Person { }\n");
  CHECK(w.comment(0) == "/* plain */");
}

// A line comment is another rule: never an answer.
void a_line_comment_does_not_answer() {
  const World w("// nope\nentity Person { }\n");
  CHECK(!w.comment(0));
}

// The rule names are the binding: a provider bound to another name sees
// nothing, one bound to the line rule reads line comments, and one bound to
// both reads whichever stands nearest.
void the_rule_name_decides() {
  const World w("/** Doc. */\n// line\nentity Person { }\n");
  const auto comment = [&](std::vector<std::string> names) {
    return cursiv::DefaultCommentProvider(*w.language, std::move(names))
        .getComment(*w.root.elements.at(0));
  };
  CHECK(!comment({"BLOCK_COMMENT"}));
  CHECK(comment({"SL_COMMENT"}) == "// line");
  CHECK(comment({"ML_COMMENT", "SL_COMMENT"}) == "// line");
}

void each_declaration_finds_its_own() {
  const World w("/** A. */\ndatatype A\n/** B. */\nentity B { }\n");
  CHECK(w.comment(0) == "/** A. */");
  CHECK(w.comment(1) == "/** B. */");
}

// The comment two declarations up never leaks in.
void only_the_immediate_neighbour_answers() {
  const World w("/** Doc. */\ndatatype Name\nentity Person { }\n");
  CHECK(!w.comment(1));
}

void the_nearest_comment_wins() {
  const World w("/** First. */\n/** Second. */\nentity A { }\n");
  CHECK(w.comment(0) == "/** Second. */");
}

// A comment trailing the previous declaration's line still belongs to what
// follows it, never to what precedes it.
void a_trailing_comment_belongs_to_the_next() {
  const World w("entity A { } /** Tail. */\nentity B { }\n");
  CHECK(!w.comment(0));
  CHECK(w.comment(1) == "/** Tail. */");
}

// The root's neighbourhood is the whole leading trivia: a line comment in
// between does not hide the head comment from it, but does from the first
// declaration, which owns exactly one step.
void the_root_reads_the_leading_trivia() {
  const World w("/** Head. */\n// noise\nentity Person { }\n");
  CHECK(w.comment(w.root) == "/** Head. */");
  CHECK(!w.comment(0));
}

// Only the leading trivia is the root's: a comment inside its body belongs to
// what follows it, never to the root.
void the_root_ignores_a_comment_in_its_body() {
  const World w("entity A { }\n/** Mid. */\nentity B { }\n");
  CHECK(!w.comment(w.root));
  CHECK(w.comment(1) == "/** Mid. */");
}

// A nested node reads its own predecessor, mid-line included.
void a_nested_node_reads_its_predecessor() {
  const World w("entity Person { /** The age. */ age : String }\n");
  const auto* const age = cursiv::test::findNode<ast::Feature>(w.document);
  CHECK(age != nullptr && w.comment(*age) == "/** The age. */");
}

// A root with no visible content owns nothing, however commented the trivia.
void an_empty_root_owns_nothing() {
  const World w("/** only */\n");
  CHECK(!w.comment(w.root));
}

// Adjacency is not a gap: a comment touching the declaration still answers.
void an_adjacent_comment_answers() {
  const World w("/** Doc. */entity Person { }\n");
  CHECK(w.comment(0) == "/** Doc. */");
}

// The degenerate marker: the image is still returned as written, so the
// answer is never the empty string.
void a_degenerate_marker_is_still_the_image() {
  const World w("/**/\nentity Person { }\n");
  CHECK(w.comment(0) == "/**/");
}

void a_node_with_no_document_answers_nothing() {
  const World w("entity Person { }\n");
  const cursiv::CommentProvider& provider = *w.language->commentProvider;
  ast::Entity made;
  made.type = &cursiv::kAstTypeTag<ast::Entity>;
  // No document to walk up to.
  CHECK(!provider.getComment(made));
  // In a document, but no CST record.
  made.parent = w.document.parseResult.value;
  CHECK(made.cstNodeId == cursiv::kNoNode);
  CHECK(!provider.getComment(made));
}

}  // namespace

int main() {
  a_doc_comment_answers_as_written();
  a_comment_node_gives_its_tags_their_place();
  comments_read_without_the_file_before_them();
  the_node_alone_finds_its_document();
  a_plain_block_answers_as_written();
  a_line_comment_does_not_answer();
  the_rule_name_decides();
  each_declaration_finds_its_own();
  only_the_immediate_neighbour_answers();
  the_nearest_comment_wins();
  a_trailing_comment_belongs_to_the_next();
  the_root_reads_the_leading_trivia();
  the_root_ignores_a_comment_in_its_body();
  a_nested_node_reads_its_predecessor();
  an_empty_root_owns_nothing();
  an_adjacent_comment_answers();
  a_degenerate_marker_is_still_the_image();
  a_node_with_no_document_answers_nothing();
  return cursiv::test::report("DefaultCommentProvider_test");
}
