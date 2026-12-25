// The declared name of a node and where it was written.

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "cursiv/AstAssertions.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/ast.hpp"

namespace {

namespace ct = cursiv::test;

void a_named_node_answers_its_name() {
  const support::CoreWorkspace world;
  const cursiv::Document& document = *world.built(
      "file:///t.ws", "datatype String\nentity Person { age : String }\n");
  CHECK(ct::findNode<ws::ast::Entity>(document, "Person") != nullptr);
  CHECK(ct::findNode<ws::ast::DataType>(document, "String") != nullptr);
  CHECK(ct::findNode<ws::ast::Feature>(document, "age") != nullptr);
  // Nothing declares this.
  CHECK(ct::findNode<ws::ast::AbstractElement>(document, "nope") == nullptr);
}

// The root of a workspace is unnamed: it declares no `name` member.
void an_unnamed_node_has_no_name_and_no_name_node() {
  const support::CoreWorkspace world;
  const cursiv::AstNode& root =
      *world.built("file:///t.ws", "datatype String\n")->parseResult.value;
  CHECK(!world.ws->nameProvider->getName(root).has_value());
  CHECK(!world.ws->nameProvider->getNameNode(root));
}

// The range is where the text is, the name is what it means.
void the_name_node_is_the_text_it_was_read_from() {
  const support::CoreWorkspace world;
  const std::string text = "datatype String\nentity Person { age : String }\n";
  const cursiv::Document& document = *world.built("file:///t.ws", text);
  const auto* const person = ct::findNode<ws::ast::Entity>(document, "Person");
  CHECK(person != nullptr);
  if (person == nullptr) return;

  // The document is found by the walk up; passing it explicitly is the same
  // answer, one lookup cheaper.
  const cursiv::NameProvider& provider = *world.ws->nameProvider;
  const auto nameNode = provider.getNameNode(*person);
  const auto passed = provider.getNameNode(*person, &document);
  CHECK(nameNode);
  CHECK(passed && passed.id == nameNode.id);
  CHECK(nameNode.text() == "Person");
  CHECK(nameNode.begin() == text.find("Person"));
  CHECK(nameNode.end() == text.find("Person") + 6);
}

// A node built by hand belongs to no tree: it has a name and no range.
void a_handmade_node_has_a_name_and_no_range() {
  const support::CoreWorkspace world;
  ws::ast::DataType made;
  made.type = &cursiv::kAstTypeTag<ws::ast::DataType>;
  // A declared name that matched nothing is the empty name, not "no name": the
  // class answers, and what it spells is the caller's to judge.
  CHECK(world.ws->nameProvider->getName(made) == "");
  made.name = "Invented";
  CHECK(world.ws->nameProvider->getName(made) == "Invented");
  CHECK(made.cstNodeId == cursiv::kNoNode);
  CHECK(!world.ws->nameProvider->getNameNode(made));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_named_node_answers_its_name();
  an_unnamed_node_has_no_name_and_no_name_node();
  the_name_node_is_the_text_it_was_read_from();
  a_handmade_node_has_a_name_and_no_range();
  return cursiv::test::report("DefaultNameProvider_test");
}
