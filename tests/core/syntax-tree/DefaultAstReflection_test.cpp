#include "cursiv/syntax-tree/DefaultAstReflection.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/syntax-tree/DualGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "duallr/generated/D2/Module.hpp"

namespace {
using namespace cursiv;
using namespace tdual;
struct Manual : Extends<Derived> {};

std::vector<std::string> children(const AstReflection& reflection,
                                  const AstNode& node) {
  std::vector<std::string> result;
  reflection.visitProperties(
      node, [&](std::string_view name, std::uint32_t index, AstNode& child) {
        CHECK(child.type == &kAstTypeTag<Child>);
        result.push_back(std::string(name) + ':' + std::to_string(index));
      });
  return result;
}

void check(const Parser& parser, const AstReflection& served) {
  const auto& reflection = static_cast<const DefaultAstReflection&>(served);
  auto parsed = cursiv::test::expectCleanParse(
      parser, "child a child b tail child c item child d target a");
  auto* root = parsed.valueAs<Derived>();
  CHECK(root != nullptr);
  if (root == nullptr) return;
  const auto seen = children(reflection, *root);
  CHECK(
      (seen == std::vector<std::string>{"head:4294967295", "choice:4294967295",
                                        "tail:4294967295", "items:0"}));
  const auto target =
      reflection.referenceProperty(&kAstTypeTag<Base>, "target");
  CHECK(target != nullptr);
  CHECK(reflection.referenceProperty(&kAstTypeTag<Derived>, "target") ==
        target);
  CHECK(reflection.referenceProperty(&kAstTypeTag<Derived>, "head") == nullptr);
  CHECK(reflection.referenceProperty(&kAstTypeTag<Derived>, "missing") ==
        nullptr);
  // A value property on a derived class hides an inherited reference.
  const PropertyMetaData value{"target"};
  const PropertyMetaData* hidden[] = {target, &value};
  auto meta = reflection.metaData();
  std::vector rows(meta.propertyRows, meta.propertyRows + meta.typeCount);
  rows[reflection.typeIndexOf(&kAstTypeTag<Derived>)] = hidden;
  meta.propertyRows = rows.data();
  CHECK(DefaultAstReflection(meta).referenceProperty(&kAstTypeTag<Derived>,
                                                     "target") == nullptr);
  const auto links =
      reflection.referenceProperty(&kAstTypeTag<Derived>, "links");
  CHECK(links != nullptr);
  ReferenceInfo site;
  site.property = links;
  CHECK(site.filter().accepts(&kAstTypeTag<Child>));

  // Unknown derived tags retain their inherited children without duplicates.
  Manual manual;
  manual.type = &kAstTypeTag<Manual>;
  manual.head = root->head;
  manual.choice = root->choice;
  manual.tail = root->tail;
  manual.items = root->items;
  CHECK(reflection.typeIndexOf(manual.type) == kNoType);
  CHECK(children(reflection, manual) == seen);
  AstNode unrelated;
  CHECK(children(reflection, unrelated).empty());
}
}  // namespace

int main() {
  cursiv::test::countExpectations();
  check(*tdual::generated::D2::createParser(),
        *tdual::generated::D2::createAstReflection());
  return cursiv::test::report("DefaultAstReflection_test");
}
