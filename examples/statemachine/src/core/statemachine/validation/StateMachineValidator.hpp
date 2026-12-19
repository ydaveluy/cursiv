#pragma once

#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "statemachine/ast.hpp"

// The two checks of this language: a naming convention, and the one fact no
// single node can see (two declarations with one name).

namespace sm {

class StateMachineValidator final : public cursiv::DefaultCoreService {
 public:
  using cursiv::DefaultCoreService::DefaultCoreService;

  void checkStateNameStartsWithCapital(
      const ast::State& state, cursiv::ValidationAcceptor& accept) const;
  void checkUniqueStatesAndEvents(const ast::Statemachine& model,
                                  cursiv::ValidationAcceptor& accept) const;
};

}  // namespace sm
