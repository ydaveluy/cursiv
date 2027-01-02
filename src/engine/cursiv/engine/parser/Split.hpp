// A state with several actions for its token: each is read ahead, on a reading
// of its own that writes no tree, until one is left. Readings that meet go on
// as one; the tokens they read, then the grammar's order, elect among them.
#pragma once

#include <cstdint>
#include <set>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/utils/FunctionRef.hpp"

namespace cursiv::engine {

// The actions a split reads on with: its ordinary ones where one `takes` the
// token in hand, else its fallbacks: those that read the text again, else its
// implied tokens. `apart` is a node standing for others, if any, whose stacks
// answer otherwise.
struct Followed {
  std::uint32_t begin, end;
  bool fallback;
  std::uint32_t apart = kNoStack;
  [[nodiscard]] constexpr bool single() const { return end - begin == 1; }
};
constexpr Followed followed(Arms arms, bool takes) {
  return takes || arms.rereads == 0
             ? Followed{arms.first, arms.fallbacks(), false}
             : Followed{arms.fallbacks(), arms.end(), true};
}

// Readings read depth first, the one opened last first, each with its
// context. `first` tells a split met again at its place under the same key,
// which opens nothing.
template <class Context>
struct Walk {
  struct Open {
    Reading reading;
    Context context;
  };
  std::vector<Open> open;

  void clear() {
    open.clear();
    _seen.clear();
  }
  // Whether split `x` is met at its place under `key` for the first time.
  bool first(const Explorer& x, std::uint64_t key = 0) {
    return _seen.emplace(x.site(x.arms.first), key).second;
  }
  // Opens the actions of a split `at` stands at from `arms.begin` to
  // `arms.end`, the first to be read first.
  void branch(const Reading& at, Followed arms, const Context& context) {
    Reading r = at;
    for (std::uint32_t arm = arms.end; arm-- > arms.begin;) {
      r.resume = arm;
      open.push_back({r, context});
    }
  }

 private:
  std::set<std::pair<SplitSite, std::uint64_t>> _seen;
};

// The steps readings took before: the empty reductions, and those down
// one way of a shared stack.
struct Explorer::Closure {
  struct Step {
    std::uint32_t node, fresh, reduction;
    TextOffset at, end;
    std::uint64_t token, context;
    Indented indent;
    bool operator==(const Step&) const = default;
    struct Hash {
      std::size_t operator()(const Step& s) const {
        return (std::uint64_t{s.node} * 0x9E3779B97F4A7C15ull) ^ s.token ^
               (std::uint64_t{s.reduction} << 32) ^ s.at ^
               (std::uint64_t{s.fresh} << 48) ^ s.indent.level ^
               s.indent.bracket ^ s.end ^ s.context;
      }
    };
  };
  std::unordered_set<Step, Step::Hash> seen{};
  std::uint64_t context = 0;
};

// Reads every action of a split ahead and appends to `plan` the actions of the
// elected reading, there and at the splits it meets: those they share where the
// text refuses them all, none past `work` steps. A `brief` one ends once one
// reading is left, and returns where it stands, null where the others fell long
// enough before.
const char* resolve(Machine& text, std::span<const Frame> stack,
                    std::span<const std::uint32_t> above, const char* at,
                    Token tok, Indented indented, Arms arms,
                    std::vector<std::uint32_t>& plan,
                    std::uint64_t work = ~std::uint64_t{0}, bool brief = false);

// Whether an arm takes the held token, any token with `kAnyToken` or, given
// another `terminal`, shifts a token of it there, the longest of which
// `shifted` then holds. `plan` receives the arm and those after it that are the
// only way to the held token. `apart` receives the first node met that stands
// for others, where their stacks answer otherwise and one of the `rereads` arms
// that follow goes on.
inline constexpr std::uint16_t kAnyToken = kNoToken - 1;
bool takes(Machine& text, Cactus& stacks, const Reading& from,
           std::uint32_t first, std::uint32_t count,
           std::uint16_t terminal = kNoToken, Token* shifted = nullptr,
           std::vector<std::uint32_t>* plan = nullptr,
           std::uint32_t* apart = nullptr, std::uint32_t rereads = 0);

// The actions a split of `from` reads on with, its ordinary ones asked of
// `takes`.
Followed followed(Machine& text, Cactus& stacks, const Reading& from, Arms arms,
                  std::vector<std::uint32_t>* plan = nullptr);

// The arm proved at the split the machine stopped at: the only one of `alive`,
// or the only one that reads the tokens that come, as way `way` of `table` less
// one tells it, zero for none.
Prediction predict_arm(Machine& m, const PrefixTable& table, std::uint32_t way,
                       std::uint32_t alive = 0);

// The action the machine goes on from where a split stopped it: the next of its
// plan, else the text read ahead; none where the text refuses every reading.
std::uint32_t arm(Machine& m);

// Where every reading of the machine's last window at its place fell, and the
// one that read furthest took enough real tokens to hold, the machine takes its
// plan.
bool follow_furthest(Machine& m);

// Runs to the next stop, a split where `stops` holds included. A `whole` text
// is read to its end.
Exit run(
    Machine& m, bool whole = false,
    FunctionRef<bool()> stops = [] { return false; });

}  // namespace cursiv::engine
