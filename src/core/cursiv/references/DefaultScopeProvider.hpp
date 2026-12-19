#pragma once

#include <string_view>

#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/NameQuery.hpp"

// A scope visits the enclosing containers from the inside out, then the
// global scope. All three queries use the same type and visibility filters.

namespace cursiv {

class DefaultScopeProvider : public ScopeProvider,
                             protected DefaultCoreService {
 public:
  using DefaultCoreService::DefaultCoreService;

  [[nodiscard]] const AstNodeDescription* getScopeEntry(
      const ReferenceInfo& context, std::string_view name) const override;

  [[nodiscard]] bool visitScopeEntries(
      const ReferenceInfo& context,
      cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor)
      const override;
  [[nodiscard]] bool visitScopeEntries(
      const ReferenceInfo& context, std::string_view name,
      cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor)
      const override;
  ~DefaultScopeProvider() noexcept override = default;

 protected:
  // The case policy, asked once per query. Matching never changes what a
  // description spells, only what it answers to.
  [[nodiscard]] virtual bool isCaseSensitive(
      const ReferenceInfo&) const noexcept {
    return true;
  }

  // An empty query enumerates all global entries. Delegate each alias to
  // the base implementation to track dependencies on its indexed spelling.
  [[nodiscard]] virtual bool visitGlobalScope(
      const ReferenceInfo& context, const NameQuery& query,
      FunctionRef<bool(const AstNodeDescription&)> visitor) const;

  // Filters type-compatible local and global entries for linking and
  // completion.
  [[nodiscard]] virtual bool isVisible(const ReferenceInfo&,
                                       const AstNodeDescription&) const {
    return true;
  }

 private:
  template <class Visit>
  bool visitScope(const ReferenceInfo& context, std::string_view name,
                  Visit visit) const;
};

}  // namespace cursiv
