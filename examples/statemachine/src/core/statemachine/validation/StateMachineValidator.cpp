#include "statemachine/validation/StateMachineValidator.hpp"

#include <algorithm>
#include <ranges>
#include <span>
#include <string>

#include "cursiv/workspace/Document.hpp"

namespace sm {

void StateMachineValidator::checkStateNameStartsWithCapital(
    const ast::State& state, cursiv::ValidationAcceptor& accept) const {
  if (!state.name.empty() && state.name.front() >= 'a'
      && state.name.front() <= 'z')
    accept.warning(accept.spanOfName(state.name, state),
                   "State name should start with a capital letter.");
}

// A state and an event with the same name collide as two states do, and each
// holder of the name is reported.
void StateMachineValidator::checkUniqueStatesAndEvents(
    const ast::Statemachine& model, cursiv::ValidationAcceptor& accept,
    const cursiv::CancellationToken& token) const {
  accept.document().localSymbols.visitHomonyms(
      &model, token,
      [&](std::span<const cursiv::AstNodeDescription* const> same) {
        const auto collides = [](const cursiv::AstNodeDescription* holder) {
          return holder->type != &cursiv::kAstTypeTag<ast::Command>;
        };
        if (std::ranges::count_if(same, collides) < 2) return;
        for (const auto* holder : same | std::views::filter(collides))
          accept.error(
              accept.spanOfName(holder->name, *holder->node),
              "Duplicate identifier name: " + std::string(holder->name));
      });
}

}  // namespace sm
