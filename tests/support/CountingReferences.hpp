#pragma once

#include <span>
#include <vector>

#include "cursiv/references/DefaultReferences.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"

namespace support {

// Counts the nodes and the sites a reference search visits.
struct CountingReferences final : cursiv::DefaultReferences {
  using DefaultReferences::DefaultReferences;
  mutable int nodes = 0;
  mutable int sites = 0;
  std::vector<const cursiv::AstNode*> getSelfNodes(
      const cursiv::AstNode& node,
      const cursiv::CancellationToken& token) const override {
    ++nodes;
    return DefaultReferences::getSelfNodes(node, token);
  }
  std::vector<cursiv::ReferenceDescription> getSelfReferences(
      std::span<const cursiv::AstNode* const> members,
      const cursiv::CancellationToken& token) const override {
    ++sites;
    return DefaultReferences::getSelfReferences(members, token);
  }
};

}  // namespace support
