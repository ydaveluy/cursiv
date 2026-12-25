#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/FunctionRef.hpp"

// One compiled grammar's AST types as data: classes, subtyping and
// members, written by the generator for `DefaultAstReflection`. Nothing here
// builds a node.

namespace cursiv::detail {

// 0xFFFF reads "no entry" in every column of the registries.
inline constexpr std::uint16_t kNoIndex = 0xFFFF;

using RefFn = const RefAccess& (*)(const AstNode&, std::uint32_t) noexcept;
using NewNodeFn = AstNodePtr (*)();
using YieldFn = void (*)(
    const AstNode&,
    cursiv::FunctionRef<void(std::string_view, std::uint32_t, AstNode&)>,
    std::size_t limit);

struct AstMetaData {
  const AstTypeTag* const* types = nullptr;
  // Per type: every class that is one, itself first.
  const std::span<const AstTypeTag* const>* subtypes = nullptr;
  std::uint16_t typeCount = 0;

  const PropertyMetaData* fields = nullptr;
  const RefFn* refs = nullptr;
  // Indexed by write action. Null for a grammar without narrowed sites.
  const ReferenceFilter* const* narrowOf = nullptr;
  const std::span<const PropertyMetaData* const>* propertyRows = nullptr;
  // Per member, what yields the nodes it holds; null for a member that holds
  // none.
  const YieldFn* yields = nullptr;
  // Per type, the members that hold nodes, the inherited ones first.
  const std::span<const std::uint16_t>* nodeRows = nullptr;
  // One per known type, null for a class no rule builds.
  const NewNodeFn* newNodes = nullptr;
  std::uint16_t fieldCount = 0;

  // Read the current slot even after a list has moved its elements.
  [[nodiscard]] const RefAccess& reference(const RefHandle& h) const noexcept {
    return refs[h.field](*h.owner, h.index);
  }

  // The handle names a live reference of this grammar.
  [[nodiscard]] ReferenceInfo referenceInfo(
      const RefHandle& h, const RefAccess* ref = nullptr,
      const Document* document = nullptr) const noexcept {
    ReferenceInfo site;
    site.container = h.owner;
    site.document = document;
    site.property = &fields[h.field];
    if (narrowOf != nullptr) site.narrow = narrowOf[h.action];
    if (site.property->storage == FieldStorage::vector) site.index = h.index;
    const RefAccess& access = ref ? *ref : reference(h);
    site.referenceText = access.text();
    site.rank = access.handle;
    return site;
  }

  // The tag of type `i`, null past the last type.
  constexpr const AstTypeTag* tag_of(std::uint16_t i) const {
    return i < typeCount ? types[i] : nullptr;
  }
};
}  // namespace cursiv::detail
