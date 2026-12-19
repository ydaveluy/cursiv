#pragma once

#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <unordered_set>

#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/utils/WorkspaceCache.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "requirements/ast.hpp"

namespace req {

class TestCoverage final : public cursiv::DefaultCoreService,
                           private cursiv::DocumentUpdateListener {
 public:
  explicit TestCoverage(const cursiv::CoreServices& services);
  ~TestCoverage() noexcept override;

  [[nodiscard]] bool covers(const ast::Requirement& requirement) const {
    bool covered = false;
    _covered.withValue([this] { return compute(); },
                       [&](const auto& targets) {
                         covered = targets->contains(&requirement);
                       });
    return covered;
  }

 private:
  void onUpdate(std::span<const std::string_view> changed,
                std::span<const std::string_view> deleted) override;

  using Covered = std::unordered_set<const ast::Requirement*>;
  [[nodiscard]] std::shared_ptr<const Covered> compute() const;

  cursiv::WorkspaceCache<std::shared_ptr<const Covered>> _covered{shared};
  mutable std::mutex _mutex;
};

}  // namespace req
