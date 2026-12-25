#include "cursiv/engine/parser/Memo.hpp"

#include <algorithm>

#include "cursiv/engine/parser/Explorer.hpp"

namespace cursiv::engine {

void Memo::start(const Machine& m) {
  // The first round is read after a token that ends where the machine stands.
  _tokens.assign({Token{m.at, 0}, m.tok});
  _round = 1;
  _from = 0;
  _starts.assign(1, m.at);
  _known.clear();
  _frames = 0;
  _owed = 0;
}

void Memo::read_after(std::size_t token) {
  _from = token;
  _round = _tokens.size();
  _starts.push_back(_tokens[token].end);
  _known.clear();
}

// What an exploration may tell of `tok`, read at `from`: its terminal and
// marks, and whether trivia stands before it.
std::uint32_t Memo::looks(const Machine& m, const char* from, Token tok) {
  constexpr std::uint32_t kMarks = 0xFFFF | kLiteralBranch | kTold;
  return (static_cast<std::uint32_t>(tok.head) & kMarks) |
         std::uint32_t{tok.hasGroup()} << 16 |
         std::uint32_t{m.src + tok.begin() == from} << 19;
}

// With it, the first tokens of its round that end and that begin where it does.
// Tokens that end together but differ otherwise cannot be told.
std::uint32_t Memo::answer(const Machine& m, const char* from,
                           Token tok) const {
  constexpr std::size_t kMostTokens = 255, kMostBegins = 14;
  const std::size_t count = _tokens.size() - _round;
  const TextOffset begin = tok.begin();
  std::size_t ends = std::min(count, kMostTokens), begins = count;
  for (std::size_t i = count; i-- > 0;) {
    const Token& other = _tokens[_round + i];
    if (other.begin() == begin) begins = i;
    if (other.end != tok.end) continue;
    if (i >= kMostTokens ||
        (other.head != tok.head &&
         (other.terminal() == tok.terminal() || other.begin() != begin)))
      return kUntold;
    ends = i;
  }
  if (begins > kMostBegins) return kUntold;
  return looks(m, from, tok) |
         static_cast<std::uint32_t>(begins << 28 | ends << 20);
}

bool Memo::asks(Kind kind, std::size_t token, std::size_t operand) {
  if (token >> (kKindShift - kTokenShift) != 0 || operand >> kTokenShift != 0) {
    lose();
    return false;
  }
  const auto question = static_cast<std::uint32_t>(
      std::size_t{kind} << kKindShift | token << kTokenShift | operand);
  if (std::ranges::find(_known, question) != _known.end()) return false;
  _known.push_back(question);
  return true;
}

void Memo::told(std::uint32_t answer) {
  const std::uint32_t question = _known.back(), first = _nodes[_node].next;
  if (answer == kUntold || (first & kPlanned) != 0 ||
      (first != 0 && _nodes[first].question != question))
    return lose();
  std::uint32_t node = after(first, answer);
  if (node == 0) {
    node = static_cast<std::uint32_t>(_nodes.size());
    _nodes.push_back({question, answer, 0, first});
    _nodes[_node].next = node;
  }
  _node = node;
}

void Memo::frame(std::uint32_t depth, std::uint32_t state) {
  if (_node == 0) return;
  if (depth >= 64) return lose();
  const std::uint64_t bit = std::uint64_t{1} << depth;
  if ((_frames & bit) != 0) return;
  _frames |= bit;
  if (asks(kFrame, 0, depth)) told(state);
}

void Memo::lexed(const Machine& m, const char* at, std::uint16_t mode,
                 Token tok) {
  if (_node == 0) return;
  Kind kind = kLex;
  std::size_t token = _from;
  if (at != _starts.back()) {
    // Past a token of the round, or from the beginning of one.
    const std::size_t count = _tokens.size();
    std::size_t last = count, again = count;
    for (std::size_t i = count; i-- > _round;) {
      if (_tokens[i].end == at)
        last = i;
      else if (m.src + _tokens[i].begin() == at)
        again = i;
    }
    if ((last == count) == (again == count)) return lose();
    token = std::min(last, again);
    if (last != count)
      read_after(last);
    else
      kind = kLexAgain;
  }
  if (!asks(kind, token, mode)) return;
  told(answer(m, at, tok));
  _tokens.push_back(tok);
}

void Memo::asked(Ask ask, std::uint32_t operand, Token tok, bool holds) {
  if (_node == 0) return;
  // The token itself, or the first read that ends where it does.
  std::size_t token = _tokens.size();
  for (std::size_t i = _round; i < _tokens.size(); ++i) {
    if (_tokens[i].end != tok.end) continue;
    const bool same = _tokens[i].head == tok.head;
    if (same || token == _tokens.size()) token = i;
    if (same) break;
  }
  if (token == _tokens.size()) return lose();
  std::uint32_t as = 0;
  if (_tokens[token].head != tok.head) {
    if ((tok.head & kTold) == 0) return lose();
    as = static_cast<std::uint32_t>(tok.head);
  }
  const Asked question{ask, operand, as};
  const auto at = std::ranges::find(_asks, question) - _asks.begin();
  if (static_cast<std::size_t>(at) == _asks.size()) _asks.push_back(question);
  if (asks(kAsk, token, static_cast<std::size_t>(at))) told(holds);
}

void Memo::owes(const char* from) {
  const auto at = std::ranges::find(_starts, from);
  if (at == _starts.end()) return lose();
  _owed = static_cast<std::uint32_t>(at - _starts.begin()) + 1;
}

void Memo::keep(const std::vector<std::uint32_t>& plan) {
  if (_node == 0 || _nodes[_node].next != 0) return;
  _nodes[_node].next = kPlanned | static_cast<std::uint32_t>(_plans.size());
  _plans.push_back({static_cast<std::uint32_t>(_arms.size()),
                    static_cast<std::uint32_t>(plan.size()), _owed});
  _arms.insert(_arms.end(), plan.begin(), plan.end());
}

bool Memo::recall(Machine& m, Cactus& stacks, TextOffset& owed) {
  stacks.memo = nullptr;
  const bool full = _nodes.size() >= kMostNodes;
  const std::uint64_t cell =
      std::uint64_t{m.arms} << 32 | looks(m, m.at, m.tok);
  const std::uint32_t* const root = _roots.find(cell);
  // The first exploration of a cell on such a token is not kept: most never
  // come back.
  if (root == nullptr) {
    if (full) return false;
    _roots.try_emplace(cell, static_cast<std::uint32_t>(_nodes.size()));
    _nodes.push_back({});
    return false;
  }
  start(m);
  Explorer x(m, stacks, {0, 0, m.at, m.tok, m.indented});
  for (std::uint32_t node = *root; node != 0;) {
    const std::uint32_t first = _nodes[node].next;
    if ((first & kPlanned) != 0) {
      const Plan& plan = _plans[first & ~kPlanned];
      const auto arms = _arms.begin() + plan.begin;
      m.plan.assign(arms, arms + plan.count);
      if (plan.owed != 0)
        owed = std::max(
            owed, static_cast<TextOffset>(_starts[plan.owed - 1] - m.src) + 1u);
      return true;
    }
    const std::uint32_t question = _nodes[first].question;
    const std::uint32_t operand = question & ((1u << kTokenShift) - 1);
    const std::size_t token =
        (question & ((1u << kKindShift) - 1)) >> kTokenShift;
    std::uint32_t told = kUntold;
    const auto lex = [&](const char* from) {
      _tokens.push_back(m.t.modes[operand].read(m, from, operand));
      told = answer(m, from, _tokens.back());
    };
    switch (static_cast<Kind>(question >> kKindShift)) {
      case kFrame:
        if (static_cast<std::uint32_t>(m.top - m.frames) > operand)
          told = m.top[-1 - static_cast<std::ptrdiff_t>(operand)].state;
        break;
      case kLex:
        if (token != _from) read_after(token);
        lex(_starts.back());
        break;
      case kLexAgain:
        lex(m.src + _tokens[token].begin());
        break;
      case kAsk: {
        const Asked& asked = _asks[operand];
        Token tok = _tokens[token];
        if (asked.as != 0)
          tok.head = std::uint64_t{tok.begin()} << 32 | asked.as;
        told = asked.ask(x, _starts.back(), tok, asked.operand);
        break;
      }
    }
    node = after(first, told);
  }
  if (full) return false;
  start(m);
  _node = *root;
  stacks.memo = this;
  return false;
}

}  // namespace cursiv::engine
