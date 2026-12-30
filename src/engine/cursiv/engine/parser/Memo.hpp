// The explorations of a text, known again by what they were told. An
// exploration reads the text and the stack only through the questions below:
// one told the same as an earlier one comes to the same plan.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/StampedMap.hpp"

namespace cursiv::engine {

class Cactus;
struct Explorer;

class Memo {
 public:
  // A question about the text of `tok`, read from `p`.
  using Ask = bool (*)(Explorer& x, const char* p, Token tok,
                       std::uint32_t operand);

  // Gives the machine the plan of an earlier exploration told the same, and
  // `owed` as `keep` was given it. Where there is none `stacks` tells the
  // exploration to come.
  bool recall(Machine& m, Cactus& stacks, TextOffset& owed);

  // What the exploration under way is told: the state `depth` frames down,
  // the token `mode` reads at `at`, the answer to a question.
  void frame(std::uint32_t depth, std::uint32_t state);
  void lexed(const Machine& m, const char* at, std::uint16_t mode, Token tok);
  void asked(const Machine& m, const char* p, Ask ask, std::uint32_t operand,
             Token tok, bool holds);
  // It depends on what no question tells: it is not kept.
  void lose();
  // It came to `plan`, and ended one before `owed`, 0 for nowhere.
  void keep(const std::vector<std::uint32_t>& plan, TextOffset owed);
  void clear() {
    _nodes.assign(1, {});
    _roots.clear();
    _plans.clear();
    _arms.clear();
    _node = 0;
  }

 private:
  enum Kind : std::uint64_t { kFrame, kLex, kAsk };
  static constexpr std::uint64_t kUntold = ~std::uint64_t{0};
  static constexpr std::uint32_t kPlanned = std::uint32_t{1} << 31;
  static constexpr std::size_t kMostNodes = std::size_t{1} << 16;
  // An answer to a question, the first node of the question that follows it,
  // or the plan, and another answer to its own.
  struct Node {
    std::uint64_t question = 0, answer = kUntold;
    std::uint32_t next = 0, other = 0;
  };
  struct Plan {
    std::uint32_t begin, count, owed;
  };
  // A test, its operand and the marks of the token.
  struct Asked {
    Ask ask;
    std::uint32_t operand, marks;
    friend bool operator==(const Asked&, const Asked&) = default;
  };
  // A question as the text puts it, to know it again.
  struct Put {
    std::uint64_t what;
    TextOffset from, begin, end;
    friend bool operator==(const Put&, const Put&) = default;
  };

  static std::uint32_t marks(Token tok) {
    return static_cast<std::uint32_t>(tok.head);
  }
  // Where `at` comes among the places known, twice, one more where it is one.
  std::uint64_t place(TextOffset at) const {
    const auto found = std::ranges::lower_bound(_places, at);
    return 2 * static_cast<std::uint64_t>(found - _places.begin()) +
           (found != _places.end() && *found == at);
  }
  std::uint64_t placed(TextOffset at) {
    if (_places.back() < at) {
      _places.push_back(at);
      return 2 * _places.size() - 2;
    }
    const auto found = std::ranges::lower_bound(_places, at);
    const auto index = static_cast<std::uint64_t>(found - _places.begin());
    if (found != _places.end() && *found == at) return 2 * index + 1;
    _places.insert(found, at);
    return 2 * index;
  }
  // The token as the places known tell it, which then hold its own.
  std::uint64_t answer(const Machine& m, Token tok) {
    const auto begin = placed(tok.begin());
    const auto end = placed(static_cast<TextOffset>(tok.end - m.src));
    if (_places.size() > 60) return kUntold;
    return end << 48 | begin << 32 | marks(tok);
  }
  std::uint32_t after(std::uint32_t node, std::uint64_t answer) const {
    while (node != 0 && _nodes[node].answer != answer)
      node = _nodes[node].other;
    return node;
  }
  void start(const Machine& m, const char* at, Token tok);
  void told(std::uint64_t question, std::uint64_t answer);

  std::vector<Node> _nodes{Node{}};
  // By arm and what is told of its token, the node its explorations go on from.
  StampedMap<std::uint64_t, std::uint32_t> _roots;
  std::vector<Plan> _plans;
  std::vector<std::uint32_t> _arms;
  std::vector<Asked> _asks;

  // The exploration under way: its node, 0 where it is not kept.
  std::uint32_t _node = 0;
  std::vector<TextOffset> _places;
  // The questions put since a token was first read at `_furthest`: the same one
  // put again tells nothing new.
  std::vector<Put> _put;
  TextOffset _furthest = 0;
  std::uint64_t _frames = 0;
};

}  // namespace cursiv::engine
