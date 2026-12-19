#include "arithmetics/Interpreter.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory_resource>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#include "arithmetics/Operator.hpp"

namespace arith {

namespace {

// The stacks and bindings live for one expression or one module. A call
// into an active definition fails without using the native call stack.
class Machine {
 public:
  explicit Machine(std::size_t stepLimit) : _limit(stepLimit) {
    _tasks.reserve(32);
    _values.reserve(16);
    _frames.reserve(12);
  }

  // Between statements only constants survive, even if a call failed.
  void reset() {
    for (const Frame& frame : _frames) frame.state->phase = State::Idle;
    _tasks.clear();
    _values.clear();
    _frames.clear();
  }

  [[nodiscard]] std::optional<double> run(const ast::Expression& expression) {
    Task task{Kind::evaluate, &expression};
    for (;;) {
      switch (task.kind) {
        case Kind::evaluate:
          task = evaluate(static_cast<const ast::Expression&>(*task.node));
          break;
        case Kind::apply:
          if (!apply(static_cast<const ast::BinaryExpression&>(*task.node)))
            return std::nullopt;
          task = {Kind::done, nullptr};
          break;
        case Kind::call:
          task = enter(*task.state);
          break;
        case Kind::leave:
          leave();
          task = {Kind::done, nullptr};
          break;
        default:
          return std::nullopt;
      }
      if (task.kind == Kind::failed) return std::nullopt;
      if (task.kind != Kind::done) continue;
      if (_tasks.empty()) return _values.back();
      task = _tasks.back();
      _tasks.pop_back();
    }
  }

 private:
  enum class Kind : std::uint8_t { evaluate, apply, call, leave, done, failed };

  struct State {
    const ast::Definition* definition;
    enum Phase { Idle, Active, Known } phase;
    double constant;
  };

  // Both the local slots and the overflow table keep each state at a
  // stable address while tasks and frames point to it.
  State& stateOf(const ast::Definition& definition) {
    for (std::size_t i = 0; i < _used; ++i)
      if (_states[i].definition == &definition) return _states[i];
    const State fresh{&definition, State::Idle, 0.0};
    if (_used == std::size(_states))
      return _overflow.try_emplace(&definition, fresh).first->second;
    _states[_used] = fresh;
    return _states[_used++];
  }

  struct Task {
    Kind kind;
    const cursiv::AstNode* node;
    State* state = nullptr;
  };
  // A call being evaluated: its parameters occupy `_values` from `first`
  // on, in declaration order, below every temporary its body pushes.
  struct Frame {
    State* state;
    std::size_t first;
  };

  Task evaluate(const ast::Expression& expression) {
    if (_limit && _steps++ == _limit) return {Kind::failed, nullptr};

    if (expression.type == &cursiv::kAstTypeTag<ast::NumberLiteral>) {
      _values.push_back(
          static_cast<const ast::NumberLiteral&>(expression).value);
      return {Kind::done, nullptr};
    }

    if (expression.type == &cursiv::kAstTypeTag<ast::GroupedExpression>) {
      const ast::Expression* const inner =
          static_cast<const ast::GroupedExpression&>(expression).expression;
      if (inner == nullptr) return {Kind::failed, nullptr};
      return {Kind::evaluate, inner};
    }

    if (expression.type == &cursiv::kAstTypeTag<ast::BinaryExpression>) {
      const auto& binary =
          static_cast<const ast::BinaryExpression&>(expression);
      if (binary.left == nullptr || binary.right == nullptr)
        return {Kind::failed, nullptr};
      // Popped in reverse: the left operand first, then the right, then the
      // operator over both.
      _tasks.emplace_back(Kind::apply, &binary);
      _tasks.emplace_back(Kind::evaluate, binary.right);
      return {Kind::evaluate, binary.left};
    }

    if (expression.type == &cursiv::kAstTypeTag<ast::FunctionCall>)
      return call(static_cast<const ast::FunctionCall&>(expression));

    return {Kind::failed, nullptr};
  }

  Task call(const ast::FunctionCall& call) {
    const ast::AbstractDefinition* const target = call.func.get();
    if (target == nullptr) return {Kind::failed, nullptr};

    // A parameter used as a value: the name stands for what the enclosing
    // call bound, and it takes no argument.
    if (target->type == &cursiv::kAstTypeTag<ast::DeclaredParameter>) {
      if (_frames.empty() || !call.args.empty()) return {Kind::failed, nullptr};
      const Frame& frame = _frames.back();
      const auto* definition = frame.state->definition;
      if (target->parent != definition) return {Kind::failed, nullptr};
      const auto& args = definition->args;
      // Long parameter lists are in source order. The pointer identifies
      // the parameter even when two nodes share a record.
      auto start = args.begin();
      constexpr std::size_t kLinearSearch = 8;
      if (args.size() > kLinearSearch)
        start = std::ranges::lower_bound(args, target->cstNodeId, {},
                                         &cursiv::AstNode::cstNodeId);
      const auto place = std::find(start, args.end(), target);
      if (place == args.end()) return {Kind::failed, nullptr};
      const double value = _values[frame.first + (place - args.begin())];
      _values.push_back(value);
      return {Kind::done, nullptr};
    }

    if (target->type != &cursiv::kAstTypeTag<ast::Definition>)
      return {Kind::failed, nullptr};
    const auto& definition = static_cast<const ast::Definition&>(*target);
    if (!definition.expr || definition.args.size() != call.args.size()
        || (_limit && _limit - _steps < call.args.size()))
      return {Kind::failed, nullptr};
    State& state = stateOf(definition);
    if (state.phase == State::Active) return {Kind::failed, nullptr};
    if (state.phase == State::Known) {
      _values.push_back(state.constant);
      return {Kind::done, nullptr};
    }
    if (call.args.empty()) return enter(state);

    // Evaluate arguments in the caller's frame before entering the body.
    _tasks.emplace_back(Kind::call, nullptr, &state);
    for (std::size_t i = call.args.size(); i-- > 1;) {
      if (!definition.args[i] || !call.args[i]) return {Kind::failed, nullptr};
      _tasks.emplace_back(Kind::evaluate, call.args[i]);
    }
    if (!definition.args.front() || !call.args.front())
      return {Kind::failed, nullptr};
    return {Kind::evaluate, call.args.front()};
  }

  // The arguments are on the value stack, the first deepest.
  Task enter(State& state) {
    state.phase = State::Active;
    _frames.push_back({&state, _values.size() - state.definition->args.size()});
    _tasks.emplace_back(Kind::leave, nullptr);
    return {Kind::evaluate, state.definition->expr};
  }

  void leave() {
    const Frame frame = _frames.back();
    _frames.pop_back();
    const double result = _values.back();
    _values[frame.first] = result;
    _values.erase(_values.begin() + frame.first + 1, _values.end());
    frame.state->phase =
        frame.state->definition->args.empty() ? State::Known : State::Idle;
    frame.state->constant = result;
  }

  bool apply(const ast::BinaryExpression& binary) {
    const double right = _values.back();
    _values.pop_back();
    const double left = _values.back();
    // A zero divisor leaves the expression without a value.
    if ((binary.op == ast::Operator::divide
         || binary.op == ast::Operator::modulo)
        && right == 0.0) {
      _values.pop_back();
      return false;
    }
    // The left operand's slot now holds the result; the stack only shrinks.
    _values.back() = apply_operator(binary.op)(left, right);
    return true;
  }

  const std::size_t _limit;
  std::size_t _steps = 0;
  // Short evaluations fit on the stack. The arena grows for deeper walks.
  std::byte _storage[3072];
  std::pmr::monotonic_buffer_resource _arena{_storage, sizeof _storage};
  std::pmr::vector<Task> _tasks{&_arena};
  std::pmr::vector<double> _values{&_arena};
  std::pmr::vector<Frame> _frames{&_arena};
  State _states[12];
  std::size_t _used = 0;
  std::unordered_map<const ast::Definition*, State> _overflow;
};

}  // namespace

std::optional<double> DefaultInterpreter::evaluate(
    const ast::Expression& expression, std::size_t stepLimit) const {
  if (const auto* number = cursiv::ast_cast<ast::NumberLiteral>(&expression))
    return number->value;
  return Machine(stepLimit).run(expression);
}

EvaluationResult DefaultInterpreter::evaluateModule(
    const ast::Module& module) const {
  EvaluationResult results;
  Machine machine(0);
  for (const auto* statement : module.statements) {
    const auto* evaluation = cursiv::ast_cast<ast::Evaluation>(statement);
    if (!evaluation) continue;
    machine.reset();
    const auto* expression = evaluation->expression;
    results.emplace_back(evaluation,
                         expression ? machine.run(*expression) : std::nullopt);
  }
  return results;
}

std::string number_text(double value) {
  if (std::isnan(value)) return "NaN";
  if (value == 0.0) return "0";
  if (std::isinf(value)) return value < 0 ? "-Infinity" : "Infinity";

  // The shortest digits that read back as the value, `d.ddde+x`, taken apart
  // into the digits and the position of the decimal point after the first n.
  std::array<char, 32> buffer{};
  const auto [end, failure] =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                    std::fabs(value), std::chars_format::scientific);
  if (failure != std::errc{}) return {};
  const std::string_view written(buffer.data(),
                                 static_cast<std::size_t>(end - buffer.data()));
  const std::size_t e = written.find('e');
  std::string digits(1, written.front());
  if (e > 1) digits += written.substr(2, e - 2);
  std::string_view power = written.substr(e + 1);
  if (power.front() == '+') power.remove_prefix(1);
  int exponent = 0;
  (void)std::from_chars(power.data(), power.data() + power.size(), exponent);
  const int n = exponent + 1;
  const int k = static_cast<int>(digits.size());

  std::string text = value < 0 ? "-" : "";
  if (k <= n && n <= 21) {
    text += digits;
    text.append(static_cast<std::size_t>(n - k), '0');
  } else if (0 < n && n <= 21) {
    text += digits.substr(0, static_cast<std::size_t>(n));
    text += '.';
    text += digits.substr(static_cast<std::size_t>(n));
  } else if (-6 < n && n <= 0) {
    text += "0.";
    text.append(static_cast<std::size_t>(-n), '0');
    text += digits;
  } else {
    text += digits.front();
    if (k > 1) {
      text += '.';
      text += digits.substr(1);
    }
    text += n - 1 < 0 ? "e-" : "e+";
    text += std::to_string(std::abs(n - 1));
  }
  return text;
}

}  // namespace arith
