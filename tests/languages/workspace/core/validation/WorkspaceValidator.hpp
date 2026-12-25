#pragma once

#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "workspace/core/ast.hpp"

// Each check's first parameter is the node type it runs on, so the list in
// `CoreModule.cpp` is the whole registration.

namespace ws {

class WorkspaceValidator final : public cursiv::DefaultCoreService {
 public:
  using DefaultCoreService::DefaultCoreService;

  void checkEntityNameStartsWithCapital(
      const ast::Entity& entity, cursiv::ValidationAcceptor& accept) const;
  void checkDataTypeNameStartsWithCapital(
      const ast::DataType& dataType, cursiv::ValidationAcceptor& accept) const;
};

}  // namespace ws
