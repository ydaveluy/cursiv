#include <memory>
#include <string>
#include <string_view>

#include "cursiv/MutationOracle.hpp"
#include "cursiv/RecoveryLane.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "domainmodel/ast.hpp"
#include "domainmodel/generated/DomainModel/Module.hpp"

namespace {
using namespace cursiv::test;

void split_keywords_preserve_the_package(const cursiv::Parser& engine) {
  const auto seed = document("valid.dmodel");
  const auto start = seed.find("entity E3");
  CHECK(start != std::string::npos);
  if (start == std::string::npos) return;
  const auto reflection = dm::generated::DomainModel::createAstReflection();
  for (const char blank : {' ', '\t', '\n', '\r'}) {
    for (unsigned offset = 1; offset < 5; ++offset) {
      for (const bool replace : {false, true}) {
        auto text = seed;
        if (replace)
          text[start + offset] = blank;
        else
          text.insert(start + offset, 1, blank);
        const auto result = engine.parse(text, cursiv::kNoCancel);
        const auto* model = result.valueAs<dm::ast::DomainModel>();
        CHECK(result.accepted && model && model->elements.size() == 6);
        CHECK(result.diagnostics.size() == 1);
        if (result.diagnostics.size() == 1) {
          const auto& d = result.diagnostics[0];
          CHECK(d.kind == cursiv::DiagnosticKind::Replaced);
          CHECK(d.begin == start && d.end == start + (replace ? 6u : 7u));
        }
        if (!model || model->elements.size() != 6) continue;
        const auto* element = model->elements.back();
        CHECK(element->name == "baz");
        const bool package = reflection->isInstance(
            *element, &cursiv::kAstTypeTag<dm::ast::PackageDeclaration>);
        CHECK(package);
        if (!package) continue;
        const auto* baz =
            static_cast<const dm::ast::PackageDeclaration*>(element);
        CHECK(baz->elements.size() == 3);
        if (baz->elements.size() != 3) continue;
        for (unsigned i = 0; i < 2; ++i) {
          const auto* child = baz->elements[i];
          const bool entity = reflection->isInstance(
              *child, &cursiv::kAstTypeTag<dm::ast::Entity>);
          CHECK(entity && child->name == (i == 0 ? "E3" : "E4"));
          if (!entity) continue;
          const auto* e = static_cast<const dm::ast::Entity*>(child);
          CHECK(e->features.size() == (i == 0 ? 3u : 0u));
          if (i == 0 && e->features.size() == 3) {
            CHECK(e->features[0]->name == "that");
            CHECK(e->features[1]->name == "other");
            CHECK(e->features[2]->name == "nested");
          }
        }
        const auto* child = baz->elements[2];
        const bool nested = reflection->isInstance(
            *child, &cursiv::kAstTypeTag<dm::ast::PackageDeclaration>);
        CHECK(nested && child->name == "nested");
        if (!nested) continue;
        const auto* p = static_cast<const dm::ast::PackageDeclaration*>(child);
        CHECK(p->elements.size() == 1);
        if (p->elements.size() == 1) CHECK(p->elements[0]->name == "E5");
      }
    }
  }
}

void run(Lane& lane) {
  lane.lang = "domainmodel";
  const std::unique_ptr<cursiv::Parser> engine =
      dm::generated::DomainModel::createParser();
  split_keywords_preserve_the_package(*engine);
  {
    const auto result = engine->parse(
        "entity Person { name: String\nentity Book { title: String }",
        cursiv::kNoCancel);
    const auto* model = result.valueAs<dm::ast::DomainModel>();
    CHECK(result.accepted && result.diagnostics.size() == 1 && model
          && model->elements.size() == 2);
    if (model && model->elements.size() == 2) {
      const auto* book =
          cursiv::ast_cast<dm::ast::Entity>(model->elements.back());
      CHECK(book && book->name == "Book" && book->features.size() == 1
            && book->features.front()->name == "title");
    }
  }
  {
    // EOF repair must retain the already read package, including its complete
    // entity and the empty entity whose closing brace is missing.
    const auto text = document("06_truncated.dmodel");
    const auto result = engine->parse(text, cursiv::kNoCancel);
    const auto* model = result.valueAs<dm::ast::DomainModel>();
    const auto reflection = dm::generated::DomainModel::createAstReflection();
    CHECK(result.accepted && model);
    const dm::ast::PackageDeclaration* baz = nullptr;
    if (model) {
      for (const auto* element : model->elements)
        if (element->name == "baz"
            && reflection->isInstance(
                *element, &cursiv::kAstTypeTag<dm::ast::PackageDeclaration>))
          baz = static_cast<const dm::ast::PackageDeclaration*>(element);
    }
    CHECK(baz && baz->elements.size() == 2);
    if (baz && baz->elements.size() == 2) {
      for (unsigned i = 0; i < 2; ++i) {
        const auto* element = baz->elements[i];
        const bool entity = reflection->isInstance(
            *element, &cursiv::kAstTypeTag<dm::ast::Entity>);
        CHECK(entity);
        CHECK(element->name == (i == 0 ? "E3" : "E4"));
        if (entity)
          CHECK(static_cast<const dm::ast::Entity*>(element)->features.size()
                == (i == 0 ? 3u : 0u));
      }
    }
  }
  language(
      lane, *engine, "valid.dmodel",
      {"01_typo1.dmodel", "02_typo2.dmodel", "03_closer_block.dmodel",
       "04_closer_eof.dmodel", "05_extra_token.dmodel", "06_truncated.dmodel",
       "07_two_faults.dmodel", "08_head_fault.dmodel", "09_list_delim.dmodel",
       "10_noise.dmodel", "11_head_typo.dmodel"});
  mutationOracle(*engine, "domainmodel", document("valid.dmodel"));
}
}  // namespace

int main(int argc, char** argv) {
  cursiv::test::Lane lane;
  lane.write = argc > 1 && std::string_view(argv[1]) == "--write";
  run(lane);
  lane.close();
  return cursiv::test::report("domainmodel_recovery_test");
}
