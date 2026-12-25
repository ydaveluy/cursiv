// The statemachine example's formatter, an LSP provider: how a state machine
// should look is the language's choice, not the framework's.
#pragma once

#include "cursiv/formatting/AbstractFormatter.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "statemachine/ast.hpp"

namespace sm {

using namespace cursiv;

class StatemachineFormatter final : public cursiv::AbstractFormatter {
 public:
  explicit StatemachineFormatter(const cursiv::CoreServices& core)
      : cursiv::AbstractFormatter(core) {
    on<ast::Statemachine>(&StatemachineFormatter::formatStatemachine);
    on<ast::State>(&StatemachineFormatter::formatState);
    on<ast::Transition>(&StatemachineFormatter::formatTransition);
  }

 private:
  using Builder = cursiv::FormattingBuilder;

  void formatStatemachine(Builder& builder,
                          const ast::Statemachine* model) const {
    auto formatter = builder.getNodeFormatter(model);
    formatter.keyword("statemachine").append(oneSpace);

    // The keyword moves only when the section exists: `events` with no event
    // is not written in this grammar.
    if (!model->events.empty()) {
      formatter.keyword("events").prepend(newLine);
      formatter.properties<&ast::Statemachine::events>().prepend(indent);
    }
    if (!model->commands.empty()) {
      formatter.keyword("commands").prepend(newLine);
      formatter.properties<&ast::Statemachine::commands>().prepend(indent);
    }

    formatter.keyword("initialState").prepend(newLine).append(oneSpace);
    formatter.properties<&ast::Statemachine::states>().prepend(newLines(2));
  }

  void formatState(Builder& builder, const ast::State* state) const {
    auto formatter = builder.getNodeFormatter(state);
    formatter.keyword("state").append(oneSpace);

    if (!state->actions.empty()) {
      formatter.keyword("actions").prepend(oneSpace);
      auto openBrace = formatter.keyword("{");
      auto closeBrace = formatter.keyword("}");
      openBrace.prepend(oneSpace).append(oneSpace);
      closeBrace.prepend(oneSpace);
      // The first action is spaced by the brace, every later one by this: the
      // slice keeps two rules off the same gap.
      formatter.properties<&ast::State::actions>().slice(1).prepend(oneSpace);
    }

    // All that stands before `end`, so that a comment after the last transition
    // is indented too.
    auto end = formatter.keyword("end");
    auto body = formatter.interior(state->actions.empty()
                                       ? formatter.property<&ast::State::name>()
                                       : formatter.keyword("}"),
                                   end);
    // An empty state stays on one line: `state Idle end`.
    if (body.empty()) {
      end.prepend(oneSpace);
      return;
    }
    body.prepend(indent);
    end.prepend(newLine);
  }

  void formatTransition(Builder& builder,
                        const ast::Transition* transition) const {
    auto formatter = builder.getNodeFormatter(transition);
    formatter.keyword("=>").prepend(oneSpace).append(oneSpace);
  }
};

}  // namespace sm
