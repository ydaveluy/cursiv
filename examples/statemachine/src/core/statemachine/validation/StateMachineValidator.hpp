#pragma once

#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "statemachine/ast.hpp"

// The checks of this language: a naming convention, and two declarations with
// one name, which the document's local symbols tell.

namespace sm {

class StateMachineValidator final : public cursiv::DefaultCoreService {
 public:
  using cursiv::DefaultCoreService::DefaultCoreService;

  void checkStateNameStartsWithCapital(
      const ast::State& state, cursiv::ValidationAcceptor& accept) const;
  void checkUniqueStatesAndEvents(const ast::Statemachine& model,
                                  cursiv::ValidationAcceptor& accept,
                                  const cursiv::CancellationToken& token) const;
};

}  // namespace sm
