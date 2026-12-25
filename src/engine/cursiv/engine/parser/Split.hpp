// A state with several actions for its token: each is read ahead, on a reading
// of its own that writes no tree, until one is left. Readings that meet go on
// as one; the tokens they read, then the grammar's order, elect among them.
#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/utils/FunctionRef.hpp"

namespace cursiv::engine {

// The actions a split reads on with: of the `count` from `first`, its
// ordinary ones where one `takes` the token in hand, else the last
// `rereads`, its fallbacks: its implied tokens, then its lexical ones.
struct Followed {
  std::uint32_t begin, end;
  bool fallback;
};
constexpr Followed followed(std::uint32_t first, std::uint32_t count,
                            std::uint32_t rereads, bool takes) {
  const std::uint32_t fallbacks = first + count - rereads;
  return takes || rereads == 0 ? Followed{first, fallbacks, false}
                               : Followed{fallbacks, first + count, true};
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
    return _seen.emplace(x.site(x.arms), key).second;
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

// The steps readings with no forest took: the empty reductions, and those down
// one way of a shared stack.
struct Explorer::Closure {
  struct Step {
    std::uint32_t node, fresh, production, guards;
    TextOffset at, end;
    std::uint64_t token, context;
    Indented indent;
    bool operator==(const Step&) const = default;
    struct Hash {
      std::size_t operator()(const Step& s) const {
        return (std::uint64_t{s.node} * 0x9E3779B97F4A7C15ull) ^ s.token ^
               (std::uint64_t{s.production} << 32) ^ s.at ^
               (std::uint64_t{s.fresh} << 48) ^ s.indent.level ^
               s.indent.bracket ^ s.end ^ s.context ^
               (std::uint64_t{s.guards} * 0xC2B2AE3D27D4EB4Full);
      }
    };
  };
  const std::uint32_t& guards;
  std::unordered_set<Step, Step::Hash> seen{};
  std::uint64_t context = 0;
};

struct ResolveOptions {
  // One past the offset where the choices taken unproven start to need
  // `kValidateShifts` real tokens, zero for none.
  TextOffset* owed = nullptr;
  // The steps the readings may take before they give up unelected.
  std::uint64_t work = ~std::uint64_t{0};
};

// Appends the elected split actions, stopping at the shared prefix on refusal.
// A machine can owe validation shifts. A repair can abandon the election
// without a plan once its work is spent.
void resolve(Machine& text, std::span<const Frame> stack,
             std::span<const std::uint32_t> above, const char* at, Token tok,
             Indented indented, std::uint32_t first, std::uint32_t count,
             std::uint32_t rereads, std::vector<std::uint32_t>& plan,
             ResolveOptions options = {});

// The only arm eligible for the tokens the readers of `look` and of the steps
// past it see.
Prediction predict_prefix(Machine& m, const PrefixTable& table,
                          std::uint32_t look);

// The arm selected by way `way` less one, zero for none, and the stack.
template <const PrefixTable& table>
Prediction predict_cell(Machine& m, std::uint32_t way) {
  if (way == 0) return {};
  PrefixPlan plan{way - 1, kPlanWay};
  while (plan.kind == kPlanWay) {
    const PrefixWay& way = table.ways[plan.code];
    if (static_cast<std::size_t>(m.top - m.frames) <= way.depth) return {};
    plan = way.fallback;
    if (table.states && way.count) {
      const std::span states{table.states + way.contexts, way.count};
      const std::uint32_t state =
          m.top[-static_cast<std::ptrdiff_t>(way.depth) - 1].state;
      const auto found = std::ranges::lower_bound(states, state);
      if (found != states.end() && *found == state)
        plan = table.plans[way.contexts + (found - states.begin())];
    }
  }
  switch (plan.kind) {
    case kPlanArm:
      // The other arms are refused for the one terminal it names.
      if (m.tok.hasGroup()) return {};
      return {m.arms + plan.code};
    case kPlanLook:
      return predict_prefix(m, table, plan.code);
    default:
      return {};
  }
}

// Whether an arm takes the held token or, given `terminal`, shifts a token of
// it there, the longest of which `shifted` then holds. `plan` receives the arm
// and those after it that are the only way to the held token.
bool takes(Machine& text, Cactus& stacks, const Reading& from,
           std::uint32_t first, std::uint32_t count,
           std::uint16_t terminal = kNoToken, Token* shifted = nullptr,
           std::vector<std::uint32_t>* plan = nullptr);

// The actions a split of `from` reads on with, its ordinary ones asked of
// `takes`.
inline Followed followed(Machine& text, Cactus& stacks, const Reading& from,
                         std::uint32_t first, std::uint32_t count,
                         std::uint32_t rereads,
                         std::vector<std::uint32_t>* plan = nullptr) {
  const bool taken =
      rereads == 0 || takes(text, stacks, from, first, count - rereads,
                            kNoToken, nullptr, plan);
  if (!taken) stacks.asked(from.node);
  return followed(first, count, rereads, taken);
}

// The action the machine goes on from where a split stopped it: the next of its
// plan, else the text read ahead; none where the text refuses every reading.
// `prediction` receives its evidence if given; `owed` is `resolve`'s.
std::uint32_t arm(Machine& m, Prediction* prediction = nullptr,
                  TextOffset* owed = nullptr);

// Where every reading of the machine's last window at its place fell, and the
// one that read furthest took enough real tokens to hold, the machine takes its
// plan.
bool follow_furthest(Machine& m);

// Runs to the next stop, a split where `stops` holds included. With `retry`, it
// predicts where it can and tells a split once one reading is left, and sets
// `retry` for a refused text to read again with full elections first.
Exit run(
    Machine& m, bool* retry = nullptr,
    FunctionRef<bool()> stops = [] { return false; });

}  // namespace cursiv::engine
