#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "cursiv/navigation/DefaultRenameProvider.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"

// Renaming a package also renames the qualified names under it: `foo.bar.E2`
// written elsewhere becomes `foo.baz.E2`.

namespace dm {

class DomainModelRenameProvider final : public cursiv::DefaultRenameProvider {
 public:
  using DefaultRenameProvider::DefaultRenameProvider;

  [[nodiscard]] std::optional<cursiv::Range> prepareRename(
      const cursiv::Document& document, cursiv::Position position,
      const cursiv::CancellationToken& token) const override;

 protected:
  [[nodiscard]] std::vector<RenameSite> renameSites(
      std::span<const cursiv::AstNode* const> targets, std::string_view newName,
      const cursiv::CancellationToken& token) const override;
};

}  // namespace dm
