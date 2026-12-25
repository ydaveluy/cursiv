// Edits that reach many documents, partial builds, small stacks and names that
// hold a null byte: what the language's own index, checks and names must
// withstand. See `grammar_test.cpp` for the tests of the language itself.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <pthread.h>
#endif

#include "World.hpp"
#include "cursiv/AstAssertions.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ValidationResult.hpp"
#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "domainmodel/CoreServices.hpp"
#include "domainmodel/Generator.hpp"
#include "domainmodel/validation/DomainModelValidator.hpp"

namespace {

namespace ct = cursiv::test;
using namespace support;

// A new `B` in `a` takes over the reference of `c`, which the edit does not
// touch: the loop it closes is an error, and it goes when `d` opens it.
void a_loop_closed_through_a_homonym_comes_and_goes() {
  Disk disk;
  const std::string kD = "file:///d.dmodel";
  disk.write({{std::string(kA), "entity C {\n}\n"},
              {std::string(kB), "entity B {\n}\n"},
              {std::string(kC), "entity A extends B {\n}\n"},
              {kD, "entity Z extends A {\n}\n"}});
  disk.write({{std::string(kA), "entity B extends Z {\n}\n"}});
  CHECK(disk.cycles(kA) == 1);
  CHECK(disk.cycles(kC) == 1);
  CHECK(disk.cycles(kD) == 1);
  disk.files->addFile(kD, "entity Z {\n}\n");
  auto& builder = *disk.services.shared->documentBuilder;
  auto* z = disk.services.shared->documents->getDocument(kD).get();
  builder.resetToState(*z, cursiv::DocumentState::Changed);
  builder.build({&z, 1}, cursiv::kNoCancel);
  CHECK(disk.services.shared->documents->getDocument(kC)->state
        == cursiv::DocumentState::Validated);
  CHECK(disk.cycles(kA) == 0);
  CHECK(disk.cycles(kC) == 0);
  CHECK(disk.cycles(kD) == 0);
}

// Retrying Missing unlinks the whole document of F, then the whole document
// of G. The new B changes the other inheritance chain in that same file.
void a_retry_can_retarget_another_chain_in_the_same_document() {
  Disk disk;
  disk.write({{std::string(kB), "entity B {}"},
              {std::string(kC), "entity G extends F {} entity A extends B {}"},
              {"file:///f.dmodel",
               "entity F extends F {} entity X extends Missing {}"},
              {"file:///u.dmodel", "entity U extends A {}"}});
  CHECK(disk.cycles("file:///u.dmodel") == 0);
  disk.write({{std::string(kA), "entity B extends A {}"}});
  CHECK(disk.cycles("file:///u.dmodel") == 1);
}

// Even with an unrelated document still awaiting its first build, a repaired
// link changes the answer for every subtype.
void repairing_a_link_rechecks_subtypes_with_a_partial_index() {
  Disk disk;
  disk.write({{std::string(kA), "entity A extends B {}"},
              {std::string(kC), "entity C extends A {}"}});
  CHECK(disk.cycles(kC) == 0);
  disk.services.shared->documents->createDocument(
      "file:///d.dmodel", "datatype D", cursiv::kNoCancel);
  disk.write({{std::string(kB), "entity B extends A {}"}});
  CHECK(disk.cycles(kA) == 1);
  CHECK(disk.cycles(kB) == 1);
  CHECK(disk.cycles(kC) == 1);
}

// A chain over many documents, each entity extending the next one's. An edit
// looks up the document of each step the walks took once, not once per pair
// of documents, and a loop closed at the far end reaches every document.
void a_chain_over_many_documents_is_looked_up_once_per_edit() {
  struct CountingDocuments : cursiv::DefaultDocuments {
    using cursiv::DefaultDocuments::DefaultDocuments;
    using cursiv::DefaultDocuments::getDocument;
    mutable std::atomic<std::size_t> lookups{0};

    std::shared_ptr<cursiv::Document> getDocument(
        cursiv::DocumentId id) const override {
      ++lookups;
      return cursiv::DefaultDocuments::getDocument(id);
    }
  };
  constexpr std::size_t kLength = 200;
  Disk disk;
  auto store = std::make_unique<CountingDocuments>(*disk.services.shared);
  const CountingDocuments& counted = *store;
  disk.services.shared->documents = std::move(store);

  const auto uri = [](std::size_t i) {
    return "file:///f" + std::to_string(i) + ".dmodel";
  };
  const auto extending = [](std::size_t i, std::size_t super) {
    return "entity E" + std::to_string(i) + " extends E" + std::to_string(super)
           + " {\n}\n";
  };
  std::vector<std::pair<std::string, std::string>> chain;
  for (std::size_t i = 0; i + 1 < kLength; ++i)
    chain.emplace_back(uri(i), extending(i, i + 1));
  chain.emplace_back(uri(kLength - 1),
                     "entity E" + std::to_string(kLength - 1) + " {\n}\n");
  disk.write(chain);
  CHECK(disk.cycles(uri(0)) == 0);

  counted.lookups = 0;
  disk.write({{uri(0), extending(0, 1)}});
  CHECK(counted.lookups.load() < 4 * kLength);

  disk.write({{uri(kLength - 1), extending(kLength - 1, 0)}});
  std::size_t cycles = 0;
  for (std::size_t i = 0; i < kLength; ++i) cycles += disk.cycles(uri(i));
  CHECK(cycles == kLength);
}

// An edit sends back to validation the documents whose walks go through it,
// not those that only share a document with such a walk, nor one whose walks
// no longer go through it.
void an_edit_revalidates_only_the_walks_through_it() {
  constexpr std::size_t kSharing = 20;
  Disk disk;
  std::atomic<std::size_t> validated{0};
  const auto counting = disk.services.shared->documentBuilder->onDocumentPhase(
      cursiv::DocumentState::Validated,
      [&validated](const cursiv::Document&, const cursiv::CancellationToken&) {
        ++validated;
      });
  const std::string lib = "file:///lib.dmodel";
  const std::string mid = "file:///mid.dmodel";
  const std::string base = "file:///base.dmodel";
  std::vector<std::pair<std::string, std::string>> all{
      {lib, "entity Named {\n}\n"},
      {mid, "entity Mid extends Named {\n}\n"},
      {base, "entity Person extends Mid {\n}\nentity Thing {\n}\n"}};
  for (std::size_t i = 0; i < kSharing; ++i)
    all.emplace_back("file:///x" + std::to_string(i) + ".dmodel",
                     "entity X" + std::to_string(i) + " extends Thing {\n}\n");
  disk.write(all);

  validated = 0;
  disk.write({{lib, "entity Named {\n}\n"}});
  CHECK(validated.load() == 3);

  // `x0` no longer goes on into `base`: an edit of `base` revalidates it and
  // the other `x` documents.
  disk.write({{"file:///x0.dmodel", "entity X0 {\n}\n"}});
  validated = 0;
  disk.write({{base, "entity Person extends Mid {\n}\nentity Thing {\n}\n"}});
  CHECK(validated.load() == kSharing);
}

// Exported names live in the document's own pool, which more texts make grow.
void qualified_names_borrow_the_documents_own_text() {
  const World world;
  const ct::ValidationResult said =
      world.validate("package p { package q { entity E {} } }");
  ct::expectNoIssues(said);
  const auto& document = *said.document;
  const auto exported =
      world.services.language.scopeComputation->collectExportedSymbols(
          document, cursiv::kNoCancel);
  for (int i = 0; i < 32; ++i) (void)document.keepText(std::string(4096, 'x'));
  CHECK(exported.size() == 1 && exported.front().name == "p.q.E");
}

#if defined(__linux__)
// A worker's stack can be small -- half a mebibyte on macOS -- so a walk
// holds no frame per entity.
#ifdef NDEBUG
constexpr std::size_t kSmallStack = 64 * 1024;
#else
constexpr std::size_t kSmallStack = 256 * 1024;
#endif

// Runs `walk` to its end in a thread with a stack of that size.
void on_a_small_stack(cursiv::FunctionRef<void()> walk) {
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, kSmallStack);
  pthread_t thread;
  const auto run = [](void* arg) -> void* {
    (*static_cast<cursiv::FunctionRef<void()>*>(arg))();
    return nullptr;
  };
  const bool started = pthread_create(&thread, &attr, run, &walk) == 0;
  pthread_attr_destroy(&attr);
  CHECK(started);
  if (started) pthread_join(thread, nullptr);
}

// A chain written head first, each entity extending the next, once ending and
// once looping back to its middle. The walk on the small stack runs on a fresh
// validator.
void a_long_chain_written_head_first_fits_a_small_stack() {
  constexpr std::size_t kLevels = 4000;
  for (const bool loops : {false, true}) {
    std::string text;
    for (std::size_t i = 0; i < kLevels; ++i) {
      text += "entity E" + std::to_string(i);
      if (i + 1 < kLevels)
        text += " extends E" + std::to_string(i + 1);
      else if (loops)
        text += " extends E" + std::to_string(kLevels / 2);
      text += " {\n}\n";
    }
    const World world;
    const ct::ValidationResult said = world.validate(text);
    CHECK(count(said, kCycle) == (loops ? kLevels : 0));

    const dm::DomainModelValidator fresh(world.services.language);
    const auto* const head =
        ct::findNode<dm::ast::Entity>(*said.document, "E0");
    CHECK(head != nullptr);
    if (head == nullptr) continue;
    std::vector<std::string> found;
    on_a_small_stack([&] {
      const auto collect = [&found](cursiv::Diagnostic&& diagnostic) {
        found.push_back(std::move(diagnostic.message));
      };
      cursiv::ValidationAcceptor accept(collect, *said.document, "domainmodel");
      fresh.checkEntityDoesNotExtendItself(*head, accept);
    });
    CHECK(std::ranges::count(found, kCycle) == (loops ? 1 : 0));
  }
}

// Packages nested deep, walked by the scopes and the generator with no native
// frame per package. One-letter names keep the deepest folder a valid path.
void deep_packages_fit_a_small_stack() {
  constexpr std::size_t kLevels = 1500;
  constexpr std::size_t kHalfway = kLevels / 2;
  std::string text;
  std::string qualified;
  for (std::size_t i = 0; i < kLevels; ++i) {
    text += "package p {\n";
    qualified += "p.";
    if (i + 1 == kHalfway) {
      text += "entity M extends ";
      for (std::size_t below = kHalfway; below < kLevels; ++below) text += "p.";
      text += "E {\n}\n";
    }
  }
  text += "entity E {\n}\n";
  for (std::size_t i = 0; i < kLevels; ++i) text += "}\n";
  text += "entity R extends " + qualified + "E {\n}\n";
  const World world;
  const ct::ValidationResult said = world.validate(text);
  ct::expectNoIssues(said);

  const std::filesystem::path out =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "generated-deep";
  std::filesystem::remove_all(out);
  const auto& document = *said.document;
  const auto* const model =
      cursiv::ast_cast<const dm::ast::DomainModel>(document.parseResult.value);
  const auto& scopes = *world.services.language.scopeComputation;
  std::size_t local = 0;
  std::size_t exported = 0;
  bool generated = false;
  on_a_small_stack([&] {
    local = scopes.collectLocalSymbols(document, cursiv::kNoCancel).size();
    exported =
        scopes.collectExportedSymbols(document, cursiv::kNoCancel).size();
    try {
      (void)dm::generate_java(*model, "deep.dmodel", out.string());
      generated = true;
    } catch (const std::exception&) {
    }
  });
  // `E` and `M` at their level and each one below it, and `R` at the root.
  CHECK(local == (kLevels + 1) + (kHalfway + 1) + 1);
  CHECK(exported == 3);
  CHECK(generated);
  std::string folder = "deep";
  for (std::size_t i = 0; i < kLevels; ++i) folder += "/p";
  qualified.pop_back();
  CHECK(ct::readFile((out / folder / "E.java").string())
            .starts_with("package deep." + qualified + ";\n"));
  std::filesystem::remove_all(out);
}
#endif

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_loop_closed_through_a_homonym_comes_and_goes();
  a_retry_can_retarget_another_chain_in_the_same_document();
  repairing_a_link_rechecks_subtypes_with_a_partial_index();
  a_chain_over_many_documents_is_looked_up_once_per_edit();
  an_edit_revalidates_only_the_walks_through_it();
  qualified_names_borrow_the_documents_own_text();
#if defined(__linux__)
  a_long_chain_written_head_first_fits_a_small_stack();
  deep_packages_fit_a_small_stack();
#endif
  return cursiv::test::report("domainmodel_robustness_test");
}
