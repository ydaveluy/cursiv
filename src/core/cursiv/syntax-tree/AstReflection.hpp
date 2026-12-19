#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/FunctionRef.hpp"

// Type-erased questions about a language's AST types, for services.
// Implemented by `DefaultAstReflection`.

namespace cursiv {

// A class as its language sees it: its direct bases, and its properties in
// declaration order, the inherited ones first.
struct TypeMetaData {
  std::string_view name;
  std::span<const AstTypeTag* const> superTypes;
  std::span<const PropertyMetaData* const> properties;
};

struct AstReflection {
  constexpr virtual ~AstReflection() = default;

  // Over AST classes, in the reference's own argument order -- (subtype,
  // supertype): `subtype` is `supertype`, or derives from it. A null
  // `supertype` accepts everything.
  [[nodiscard]] virtual bool isSubtype(
      const AstTypeTag* subtype,
      const AstTypeTag* supertype) const noexcept = 0;

  // A new node of `type`, its members at their defaults, its parent null. Empty
  // for a class this grammar's rules do not build. A completion stands such a
  // node where a reference is about to be written.
  [[nodiscard]] virtual AstNodePtr createNode(const AstTypeTag* type) const = 0;

  // An unknown tag gives its name and nothing else; it never throws.
  [[nodiscard]] virtual TypeMetaData getTypeMetaData(
      const AstTypeTag* type) const noexcept = 0;

  // Every AST class this grammar names.
  [[nodiscard]] virtual std::span<const AstTypeTag* const> getAllTypes()
      const noexcept = 0;

  // Every type that is this one, itself included.
  [[nodiscard]] virtual std::span<const AstTypeTag* const> getAllSubTypes(
      const AstTypeTag* type) const noexcept = 0;

  [[nodiscard]] virtual bool isInstance(
      const AstNode& node, const AstTypeTag* type) const noexcept = 0;

  // Every node `node` directly contains, with the member that holds it and,
  // for a list member, its index; `kNoIndex` for a member that holds one.
  static constexpr std::uint32_t kNoIndex = ~std::uint32_t{0};
  virtual void visitProperties(
      const AstNode& node,
      cursiv::FunctionRef<void(std::string_view property, std::uint32_t index,
                               AstNode& child)>
          yield) const = 0;

  // A later declaration hides an inherited property of the same name.
  [[nodiscard]] const PropertyMetaData* referenceProperty(
      const AstTypeTag* container, std::string_view name) const noexcept {
    const auto properties = getTypeMetaData(container).properties;
    for (auto it = properties.rbegin(); it != properties.rend(); ++it)
      if ((*it)->name == name) return (*it)->isReference() ? *it : nullptr;
    return nullptr;
  }
};

}  // namespace cursiv
