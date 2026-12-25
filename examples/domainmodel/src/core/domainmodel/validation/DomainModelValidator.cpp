#include "domainmodel/validation/DomainModelValidator.hpp"

#include <bit>
#include <cstddef>
#include <string_view>

namespace dm {

namespace {

bool starts_lower(std::string_view name) {
  return !name.empty() && name.front() >= 'a' && name.front() <= 'z';
}

}  // namespace

void DomainModelValidator::checkEntityNameStartsWithCapital(
    const ast::Entity& entity, cursiv::ValidationAcceptor& accept) const {
  if (starts_lower(entity.name))
    accept.warning(entity, "Type name should start with a capital.")
        .property<&ast::AbstractElement::name>();
}

void DomainModelValidator::checkDataTypeNameStartsWithCapital(
    const ast::DataType& dataType, cursiv::ValidationAcceptor& accept) const {
  if (starts_lower(dataType.name))
    accept.warning(dataType, "Type name should start with a capital.")
        .property<&ast::AbstractElement::name>();
}

// Brent's cycle detection compares each ancestor to the last one reached
// at a power of two. A tail leading into a cycle has the same error.
void DomainModelValidator::checkEntityDoesNotExtendItself(
    const ast::Entity& entity, cursiv::ValidationAcceptor& accept) const {
  const auto* checkpoint = &entity;
  bool cycle = false;
  std::size_t steps = 0;
  for (auto* at = entity.superType.get(); at; at = at->superType.get()) {
    if (at == checkpoint) {
      cycle = true;
      break;
    }
    if (const auto known = _cycles.get(at)) {
      cycle = *known;
      break;
    }
    if (std::has_single_bit(++steps)) checkpoint = at;
  }

  // Memoize every eighth step: a lookup costs several steps, and a later walk
  // still meets a known answer soon.
  constexpr std::size_t kStride = 8;
  for (auto* at = &entity; steps >= kStride; at = at->superType.get(), --steps)
    if (steps % kStride == 0) (void)_cycles.get(at, [cycle] { return cycle; });

  if (cycle)
    accept.error(entity, "The inheritance chain contains a cycle.")
        .property<&ast::Entity::superType>();
}

}  // namespace dm
