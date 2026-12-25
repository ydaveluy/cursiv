// A very long list of references, and coverage scans that fail or run at the
// same time: what the language's own checks must withstand. See
// `grammar_test.cpp` for the tests of the two languages themselves.

#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "World.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "requirements/ast.hpp"
#include "requirements/validation/RequirementsValidator.hpp"

namespace {

using support::World;

// A very long list, read clean or with one repair: each reference keeps its
// spelling and its target, and the requirements around it keep theirs.
void each_requirement_keeps_its_own_environment_sites(bool missing) {
  World world;
  constexpr std::size_t count = 33'001;
  std::string source =
      "environment A: 'first'\nenvironment B: 'second'\n"
      "req R1 'empty'\nreq R2 'many' applicable for B /* first */";
  for (std::size_t i = 1; i < count; ++i) {
    if (missing && i == count - 2) source += ',';
    source += i % 2 ? ", A" : ", B";
  }
  source += "\nreq R3 'one' applicable for A\n";
  world.add("file:///w/a.req", std::move(source));
  world.build();
  const auto& result = world.opened.front()->parseResult;
  CHECK(result.cst().recovered() == missing);
  const auto* model = result.valueAs<req::ast::RequirementModel>();
  CHECK(model && model->requirements.size() == 3
        && model->environments.size() == 2);
  if (!model || model->requirements.size() != 3
      || model->environments.size() != 2)
    return;
  const auto& many = *model->requirements[1];
  CHECK(model->requirements[0]->environments.empty());
  CHECK(many.name == "R2" && many.text == "many"
        && many.environments.size() == count);
  CHECK(model->requirements[2]->environments.size() == 1);
  if (many.environments.size() != count
      || model->requirements[2]->environments.size() != 1)
    return;
  for (std::size_t i = 0; i < many.environments.size(); ++i) {
    const auto* target = model->environments[i % 2 ? 0 : 1];
    CHECK(many.environments[i].refText == target->name);
    CHECK(many.environments[i].get() == target);
  }
  CHECK(model->requirements[2]->environments[0].get()
        == model->environments[0]);
}

// A failed scan publishes no answer. The next check retries instead of using
// an incomplete coverage set or treating the failed attempt as a cached empty.
void a_failed_coverage_scan_can_be_retried() {
  struct FailingDocuments : cursiv::DefaultDocuments {
    using cursiv::DefaultDocuments::DefaultDocuments;
    mutable bool failNext = false;
    mutable int scans = 0;
    bool counting = false;

    void visit(Visitor visitor) const override {
      if (counting) {
        ++scans;
        if (std::exchange(failNext, false))
          throw std::runtime_error("coverage scan failed");
      }
      cursiv::DefaultDocuments::visit(visitor);
    }
  };
  World world;
  auto store = std::make_unique<FailingDocuments>(world.shared);
  auto& counted = *store;
  world.shared.documents = std::move(store);
  world.add("file:///w/a.req", "req R1 \"covered\"\n");
  world.add("file:///w/a.tst", "tst T1 tests R1\n");
  cursiv::BuildOptions options;
  options.validation = false;
  world.build(options);
  const auto& document = *world.opened.front();
  const auto& requirement = *static_cast<const req::ast::RequirementModel*>(
                                 document.parseResult.value)
                                 ->requirements[0];
  int diagnostics = 0;
  const auto sink = [&](cursiv::Diagnostic&&) { ++diagnostics; };
  cursiv::ValidationAcceptor accept(sink, document, "requirements");
  counted.counting = true;
  counted.failNext = true;
  bool failed = false;
  try {
    world.services.requirements.requirementsValidator
        ->checkRequirementIsCoveredByATest(requirement, accept);
  } catch (const std::runtime_error&) {
    failed = true;
  }
  CHECK(failed);
  world.services.requirements.requirementsValidator
      ->checkRequirementIsCoveredByATest(requirement, accept);
  CHECK(counted.scans == 2);
  CHECK(diagnostics == 0);
}

void simultaneous_coverage_checks_scan_the_workspace_once() {
  struct CountingDocuments : cursiv::DefaultDocuments {
    using cursiv::DefaultDocuments::DefaultDocuments;
    bool counting = false;
    mutable std::atomic<int> scans{0};

    void visit(Visitor visitor) const override {
      if (counting) {
        ++scans;
        // Keep the first miss open while the other validators arrive.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      cursiv::DefaultDocuments::visit(visitor);
    }
  };

  World world;
  auto store = std::make_unique<CountingDocuments>(world.shared);
  auto& counted = *store;
  world.shared.documents = std::move(store);
  world.add("file:///w/a.req", "req Req1 \"covered\"\n");
  world.add("file:///w/a.tst", "tst T1 tests Req1\n");
  cursiv::BuildOptions options;
  options.validation = false;
  world.build(options);
  const auto& document = *world.opened.front();
  const auto& requirement = *static_cast<const req::ast::RequirementModel*>(
                                 document.parseResult.value)
                                 ->requirements[0];
  counted.counting = true;

  const auto checkTogether = [&] {
    std::barrier start(4);
    std::atomic<int> diagnostics{0};
    std::vector<std::thread> validators;
    for (int i = 0; i < 4; ++i)
      validators.emplace_back([&] {
        const auto sink = [&](cursiv::Diagnostic&&) { ++diagnostics; };
        cursiv::ValidationAcceptor accept(sink, document, "requirements");
        start.arrive_and_wait();
        world.services.requirements.requirementsValidator
            ->checkRequirementIsCoveredByATest(requirement, accept);
      });
    for (auto& validator : validators) validator.join();
    CHECK(counted.scans.load() == 1);
    CHECK(diagnostics.load() == 0);
  };
  checkTogether();

  // An empty build still starts a new workspace generation. It keeps the
  // trees intact but invalidates a workspace answer, just as a changed URI
  // does.
  counted.counting = false;
  world.shared.documentBuilder->build({}, cursiv::kNoCancel, options);
  counted.scans.store(0);
  counted.counting = true;
  checkTogether();
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  for (bool missing : {false, true})
    each_requirement_keeps_its_own_environment_sites(missing);
  a_failed_coverage_scan_can_be_retried();
  simultaneous_coverage_checks_scan_the_workspace_once();
  return cursiv::test::report("requirements_robustness_test");
}
