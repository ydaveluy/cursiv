// The explorations of a text, known again by what they were told. An
// exploration reads the text and the stack only through the questions below:
// one that is told the same as an earlier one comes to the same plan.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/StampedMap.hpp"

namespace cursiv::engine {

class Cactus;
struct Explorer;

class Memo {
 public:
  // A question about the text of `tok`, read from `p`: it asks nothing of the
  // reading's stack.
  using Ask = bool (*)(Explorer& x, const char* p, Token tok,
                       std::uint32_t operand);

  // Gives `m` the plan of an earlier exploration of its split told the same,
  // and what that one owes as `resolve` tells it. Otherwise false: `stacks`
  // then tells the exploration to come, where it is worth keeping.
  bool recall(Machine& m, Cactus& stacks, TextOffset& owed);

  // What the exploration under way is told: the state `depth` frames down,
  // the token `mode` reads at `at`, the answer to a question.
  void frame(std::uint32_t depth, std::uint32_t state);
  void lexed(const Machine& m, const char* at, std::uint16_t mode, Token tok);
  void asked(Ask ask, std::uint32_t operand, Token tok, bool holds);
  // It owes its proof from `from` on.
  void owes(const char* from);
  // It depends on what no question tells: it is not kept.
  void lose() { _node = 0; }
  // It came to `plan`.
  void keep(const std::vector<std::uint32_t>& plan);

 private:
  // A question: a kind, the token asked about, read after or read again, by
  // its place among those read, and an operand.
  enum Kind : std::uint32_t { kFrame, kLex, kLexAgain, kAsk };
  static constexpr unsigned kKindShift = 30, kTokenShift = 16;
  static constexpr std::uint32_t kUntold = ~std::uint32_t{0};
  // An answer to a question, the first node of the question that follows it,
  // or the plan, and another answer to its own.
  struct Node {
    std::uint32_t question = 0, answer = kUntold, next = 0, other = 0;
  };
  static constexpr std::uint32_t kPlanned = std::uint32_t{1} << 31;
  // The memory a text may take: one megabyte.
  static constexpr std::size_t kMostNodes = std::size_t{1} << 16;

  struct Plan {
    std::uint32_t begin, count;
    // One past the round it owes its proof from, 0 for none.
    std::uint32_t owed;
  };

  // What was asked: a test, its operand, and the terminal and marks of a
  // token told as a tied terminal, 0 for one as it was read.
  struct Asked {
    Ask ask;
    std::uint32_t operand, as;
    friend bool operator==(const Asked&, const Asked&) = default;
  };

  // The node of `answer` from `node` on, 0 for none.
  std::uint32_t after(std::uint32_t node, std::uint32_t answer) const {
    while (node != 0 && _nodes[node].answer != answer)
      node = _nodes[node].other;
    return node;
  }
  void start(const Machine& m);
  void read_after(std::size_t token);
  static std::uint32_t looks(const Machine& m, const char* from, Token tok);
  std::uint32_t answer(const Machine& m, const char* from, Token tok) const;
  // Whether the round has not asked this question before.
  bool asks(Kind kind, std::size_t token, std::size_t operand);
  // Follows the answer to that question.
  void told(std::uint32_t answer);

  std::vector<Node> _nodes{Node{}};
  // By cell and what is told of its token, the node its explorations go on
  // from.
  StampedMap<std::uint64_t, std::uint32_t> _roots;
  std::vector<Plan> _plans;
  std::vector<std::uint32_t> _arms;
  std::vector<Asked> _asks;

  // The exploration under way: its node, 0 where it is not kept, the tokens
  // it read, those of its round from `_round` on, read after token `_from`.
  std::uint32_t _node = 0;
  std::vector<Token> _tokens;
  std::size_t _round = 0, _from = 0;
  // Where each round begins, and the questions this one asked.
  std::vector<const char*> _starts;
  std::vector<std::uint32_t> _known;
  std::uint64_t _frames = 0;
  std::uint32_t _owed = 0;
};

}  // namespace cursiv::engine
