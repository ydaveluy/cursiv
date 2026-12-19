#include "requirements/TestCoverage.hpp"

#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"

namespace req {

TestCoverage::TestCoverage(const cursiv::CoreServices& services)
    : DefaultCoreService(services) {
  shared.documentBuilder->addDocumentUpdateListener(*this);
}

TestCoverage::~TestCoverage() noexcept {
  shared.documentBuilder->removeDocumentUpdateListener(*this);
}

// A new test can cover a requirement without changing its outgoing links.
void TestCoverage::onUpdate(std::span<const std::string_view> changed,
                            std::span<const std::string_view> deleted) {
  if (changed.empty() && deleted.empty()) return;
  shared.documents->visit([&](const auto& document) {
    if (document->language == &services
        && document->state.load() == cursiv::DocumentState::Validated)
      shared.documentBuilder->resetToState(
          *document, cursiv::DocumentState::IndexedReferences);
  });
}

std::shared_ptr<const TestCoverage::Covered> TestCoverage::compute() const {
  // Concurrent misses share one scan by rechecking under the lock.
  const std::lock_guard lock(_mutex);
  return _covered.get([this] {
    auto referenced = std::make_shared<Covered>();
    shared.documents->visit([&](const auto& document) {
      const auto* model =
          cursiv::ast_cast<ast::TestModel>(document->parseResult.value);
      if (!model) return;
      for (const auto* test : model->tests) {
        if (test == nullptr) continue;
        for (const auto& reference : test->requirements)
          if (const ast::Requirement* const target = reference.get())
            referenced->insert(target);
      }
    });
    return referenced;
  });
}

}  // namespace req
