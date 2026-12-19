#include "cursiv/syntax-tree/DefaultAstReflection.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace cursiv {

DefaultAstReflection::DefaultAstReflection(const detail::AstMetaData& meta)
    : _f(meta) {
  // A power of two at least twice the class count: half-full, so the linear
  // probe stops within a slot or two.
  std::size_t n = 8;
  while (n < std::size_t{meta.typeCount} * 2) n *= 2;
  _byTag.resize(n);
  _mask = n - 1;
  for (std::uint16_t i = 0; i < meta.typeCount; ++i) {
    const AstTypeTag* const tag = meta.types[i];
    std::size_t at = slot(tag);
    while (_byTag[at].tag != nullptr) at = (at + 1) & _mask;
    _byTag[at] = {tag, i};
  }
}

TypeMetaData DefaultAstReflection::getTypeMetaData(
    const AstTypeTag* type) const noexcept {
  const std::uint16_t i = typeIndexOf(type);
  // An unknown class still gives its name.
  if (i == kNoType)
    return TypeMetaData{
        type != nullptr ? type->name : std::string_view{}, {}, {}};
  return {type->name, type->directBases(), _f.propertyRows[i]};
}

std::span<const AstTypeTag* const> DefaultAstReflection::getAllTypes()
    const noexcept {
  return {_f.types, _f.typeCount};
}

std::span<const AstTypeTag* const> DefaultAstReflection::getAllSubTypes(
    const AstTypeTag* type) const noexcept {
  const std::uint16_t i = typeIndexOf(type);
  if (i == kNoType) return {};
  return _f.subtypes[i];
}

}  // namespace cursiv
