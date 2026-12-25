#pragma once

#include "cursiv/references/DefaultNameProvider.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace support {

// Names known to the scopes but written nowhere.
struct UnplacedNames final : cursiv::DefaultNameProvider {
  using DefaultNameProvider::DefaultNameProvider;

  cursiv::CstNodeView getNameNode(
      const cursiv::AstNode&, const cursiv::Document*,
      const cursiv::CancellationToken&) const override {
    return {};
  }
};

}  // namespace support
