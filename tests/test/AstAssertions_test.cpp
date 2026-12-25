

#include "cursiv/AstAssertions.hpp"

#include "cursiv/Check.hpp"
#include "cursiv/TestWorkspace.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"
#include "workspace/core/WorkspaceGrammar.hpp"
#include "workspace/core/ast.hpp"

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void equal_trees_have_the_same_values_and_targets() {
  World world;
  ct::TestWorkspace files(world.shared);
  const auto trees = files.parse(
      {{"file:///w/a.ws", "package a { datatype X entity E { many f: X } }"},
       {"file:///w/b.ws", "package b { datatype X entity E { many f: X } }"},
       {"file:///w/c.ws", "package c { datatype X entity E { f: X } }"}},
      cursiv::kNoCancel);
  const auto equal = [](const auto& a, const auto& b, const auto&... targets) {
    return passes([&] { ct::expectEqualAst<ws::Workspace>(a, b, targets...); });
  };
  const auto* one = ct::findNode<ws::ast::DataType>(*trees[0]);
  const auto* two = ct::findNode<ws::ast::DataType>(*trees[1]);
  const auto* many = ct::findNode<ws::ast::Entity>(*trees[0]);
  const auto* single = ct::findNode<ws::ast::Entity>(*trees[2]);
  CHECK(one && two && many && single);
  CHECK(equal(*one, *two));
  CHECK(!equal(*many, *single));
  CHECK(!equal(*one, *many));
  // The entity alone: its target is a node outside the compared trees.
  const auto* twin = ct::findNode<ws::ast::Entity>(*trees[1]);
  CHECK(equal(*many, *twin));
  const auto moved = files.parse(
      {{"file:///w/d.ws",
        "package d { datatype Y datatype X entity E { many f: X } }"}},
      cursiv::kNoCancel);
  CHECK(!equal(*many, *ct::findNode<ws::ast::Entity>(*moved[0])));
  CHECK(!equal(*one, *two, [](const auto&, const auto&) { return false; }));
  ws::ast::DataType first, second;
  first.name = "One";
  second.name = "Another";
  CHECK(!equal(first, second));
  ws::ast::Feature plain{}, flagged{};
  flagged.many = true;
  CHECK(!equal(plain, flagged));
}

}  // namespace

int main() {
  equal_trees_have_the_same_values_and_targets();
  return cursiv::test::report("AstAssertions_test");
}
