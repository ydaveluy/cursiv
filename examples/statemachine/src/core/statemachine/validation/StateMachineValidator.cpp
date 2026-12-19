#include "statemachine/validation/StateMachineValidator.hpp"

#include <string>
#include <string_view>
#include <unordered_map>

namespace sm {

void StateMachineValidator::checkStateNameStartsWithCapital(
    const ast::State& state, cursiv::ValidationAcceptor& accept) const {
  if (!state.name.empty() && state.name.front() >= 'a'
      && state.name.front() <= 'z')
    accept.warning(accept.spanOfName(state.name, state),
                   "State name should start with a capital letter.");
}

// One table over both families: a state and an event with the same name
// collide as two states do, and each of the two is reported. A name's
// first holder is reported when its first duplicate turns up.
void StateMachineValidator::checkUniqueStatesAndEvents(
    const ast::Statemachine& model, cursiv::ValidationAcceptor& accept) const {
  const auto report = [&](const cursiv::AstNode& symbol,
                          std::string_view name) {
    const std::string message =
        "Duplicate identifier name: " + std::string(name);
    if (symbol.type == &cursiv::kAstTypeTag<ast::State>)
      accept.error(static_cast<const ast::State&>(symbol), message)
          .property<&ast::State::name>();
    else
      accept.error(static_cast<const ast::Event&>(symbol), message)
          .property<&ast::Event::name>();
  };
  struct First {
    const cursiv::AstNode* node;
    bool reported;
  };
  std::unordered_map<std::string_view, First> seen;
  seen.reserve(model.states.size() + model.events.size());
  const auto visit = [&](const cursiv::AstNode& symbol, std::string_view name) {
    const auto [at, fresh] = seen.try_emplace(name, First{&symbol, false});
    if (fresh) return;
    if (!at->second.reported) {
      report(*at->second.node, name);
      at->second.reported = true;
    }
    report(symbol, name);
  };
  for (const ast::State* const state : model.states)
    if (state != nullptr) visit(*state, state->name);
  for (const ast::Event* const event : model.events)
    if (event != nullptr) visit(*event, event->name);
}

}  // namespace sm
