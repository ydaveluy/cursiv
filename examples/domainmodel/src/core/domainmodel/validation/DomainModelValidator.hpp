#pragma once

#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/utils/WorkspaceCache.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "domainmodel/ast.hpp"

namespace dm {

class DomainModelValidator final : public cursiv::DefaultCoreService {
 public:
  using DefaultCoreService::DefaultCoreService;

  void checkEntityNameStartsWithCapital(
      const ast::Entity& entity, cursiv::ValidationAcceptor& accept) const;
  void checkDataTypeNameStartsWithCapital(
      const ast::DataType& dataType, cursiv::ValidationAcceptor& accept) const;
  void checkEntityDoesNotExtendItself(const ast::Entity& entity,
                                      cursiv::ValidationAcceptor& accept) const;

 private:
  cursiv::WorkspaceCache<const ast::Entity*, bool> _cycles{
      shared, cursiv::DocumentState::Linked};
};

}  // namespace dm
