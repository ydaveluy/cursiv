// A state with several actions for its token: each is read ahead, on a
// reading of its own that writes no tree, until one reading is left. Where
// readings meet they go on as one; the tokens they read, then the grammar's
// order, elect among what they derived.
#pragma once

#include <algorithm>
#include <array>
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
constexpr Followed followed(std::uint32_t first, std::uint32_t count, std::uint32_t rereads,
                            bool takes) {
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

// The empty reductions a reading with no forest took.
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
               (std::uint64_t{s.production} << 32) ^ s.at ^ (std::uint64_t{s.fresh} << 48) ^
               s.indent.level ^ s.indent.bracket ^ s.end ^ s.context ^
               (std::uint64_t{s.guards} * 0xC2B2AE3D27D4EB4Full);
      }
    };
  };
  const std::uint32_t* guards = nullptr;
  std::unordered_set<Step, Step::Hash> seen{};
  std::uint64_t context = 0;
};

// Slot n holds one plus the latest offset needing n + 1 more real tokens, or zero.
using Owed = std::array<TextOffset, kValidateShifts>;

// Reads ahead from a state that has the `count` actions from `first` on for
// `tok`, on top of `stack` and the states `above` it, the text read up to
// `at` at indentation `indented`. The last `rereads` actions are its
// fallbacks. `plan` gains the action of each split the elected reading met,
// in the order it met them: the first is this split's. Where the text refuses
// every reading, they stop at the split where the furthest parts from one a
// repair may still take. With `owed`, the last reading can be elected early
// and its outstanding tokens are recorded there.
void resolve(Machine& text, std::span<const Frame> stack, std::span<const std::uint32_t> above,
             const char* at, Token tok, Indented indented, std::uint32_t first,
             std::uint32_t count, std::uint32_t rereads, std::vector<std::uint32_t>& plan,
             Owed* owed = nullptr);

// A proved repetition reads through its loop to the token that can leave it.
inline Token read_prefix(Machine& m, const char* at, std::uint32_t mode,
                         const std::uint8_t* shifts, std::uint32_t exitMode) {
  const auto read = m.t.modes[mode].read;
  for (;;) {
    const Token next = read(m, at, mode);
    if (next.hasGroup() || next.end <= m.src + next.begin(m)) return next;
    if (next.end <= at) return token(static_cast<TextOffset>(at - m.src), at, next.terminal());
    switch (shifts[next.terminal()]) {
      case 3:
        throwIfCancelled(m.stop);
        at = next.end;
        continue;
      case 2: {
        const Token after = m.t.modes[exitMode].read(m, next.end, exitMode);
        if (!after.hasGroup() && after.terminal() == m.t.terminalCount) return after;
        break;
      }
    }
    return next;
  }
}

// The only arm eligible for the token its reader sees at the end of the prefix.
Prediction predict_prefix(Machine& m, std::span<const PrefixArm> arms, const std::uint8_t* rows,
                          const char* at, bool sole);

template <bool nested>
inline Prediction predict_prefix(Machine& m, std::span<const PrefixArm> arms, const std::uint8_t* rows,
                          const char* at, bool sole) {
  // Only the arms of tied terminals tell a token several terminals read.
  if (m.tok.hasGroup() && arms.front().terminal == kNoToken) return {};
  std::uint32_t chosen = kNoStack;
  Token token{nullptr, 0};
  Token next{};
  for (const PrefixArm& arm : arms) {
    if (arm.mode != kNoPlan) {
      next = m.t.modes[arm.mode].read(m, at, arm.mode);
      if (next.hasGroup()) return {};
    }
    const unsigned shifts = rows[arm.shifts + next.terminal()];
    if (shifts == 0) {
      sole &= next.terminal() == m.t.terminalCount;
      continue;
    }
    if (arm.terminal != kNoToken && !m.takes_tied(m.tok, arm.terminal)) continue;
    if (shifts == 1 || next.end <= m.src + next.begin(m) || (!nested && token.end)) return {};
    token = next;
    if constexpr (nested) {
      const auto origin = arm.arm + (shifts >> kPrefixArmShift);
      if (chosen != kNoStack && chosen != origin) return {};
      chosen = origin;
    } else {
      chosen = arm.arm;
    }
  }
  if (chosen == kNoStack) return {};
  return {m.arms + chosen, sole ? static_cast<TextOffset>(token.end - m.src) : 0};
}

// The arm selected by the language's cell and stack context tables.
template <const PrefixTable& table, bool nested = false>
Prediction predict_cell(Machine& m) {
  const std::size_t cell = m.arms - table.first;
  if (cell >= table.wayOf.size() || table.wayOf[cell] == 0) return {};
  const PrefixWay& way = table.ways[table.wayOf[cell] - 1];
  if (way.depth != 0 && static_cast<std::size_t>(m.top - m.frames) <= way.depth) return {};
  std::uint32_t plan = way.fallback;
  if (table.states && way.count) {
    const std::span states{table.states + way.contexts, way.count};
    const std::uint32_t state = m.top[-static_cast<std::ptrdiff_t>(way.depth) - 1].state;
    const auto found = std::ranges::lower_bound(states, state);
    if (found != states.end() && *found == state)
      plan = table.plans[way.contexts + (found - states.begin())];
  }
  if (plan == kNoPlan) return {};
  if ((plan & kPlanArm) != 0) return {m.arms + (plan & ~kPlanArm)};
  const char* at = m.tok.end;
  if (table.routes && (plan & kPlanRoute) != 0) {
    const PrefixRoute& route = table.routes[plan & ~kPlanRoute];
    if (route.stack.size() > static_cast<std::size_t>(m.top - m.frames) ||
        !std::equal(route.stack.begin(), route.stack.end(), m.top - route.stack.size(),
                    [](std::uint32_t state, Frame f) { return state == f.state; })) return {};
    for (const auto& [mode, terminal] : route.tokens) {
      const Token tok = m.t.modes[mode].read(m, at, mode);
      if (tok.hasGroup() || tok.terminal() != terminal || tok.end <= m.src + tok.begin(m)) return {};
      at = tok.end;
    }
    if constexpr (nested) {
      if (route.readers)
        return predict_prefix<true>(m, {table.arms + route.plan, route.readers}, table.shifts, at, false);
    }
    plan = route.plan | kPlanReplay;
  }
  return predict_prefix(m, {table.arms + (plan & ~kPlanReplay), m.armCount}, table.shifts,
                        at, (plan & kPlanReplay) == 0);
}

// Whether an arm takes the held token or, given `terminal`, whether a reading
// shifts a token of it there, the longest of which `shifted` then holds.
bool takes(Machine& text, Cactus& stacks, const Reading& from,
           std::uint32_t first, std::uint32_t count, std::uint16_t terminal = kNoToken, Token* shifted = nullptr);

// The actions a split of `from` reads on with, its ordinary ones asked of
// `takes`.
inline Followed followed(Machine& text, Cactus& stacks, const Reading& from, std::uint32_t first,
                         std::uint32_t count, std::uint32_t rereads) {
  return followed(first, count, rereads,
                  rereads == 0 || takes(text, stacks, from, first, count - rereads));
}

// The action the machine goes on from where a split stopped it: the next of
// its plan, the text read ahead where it has none for this split; none where
// the text refuses every reading. A caller requesting a prediction receives
// its evidence; `owed` is `resolve`'s.
std::uint32_t arm(Machine& m, Prediction* prediction = nullptr, Owed* owed = nullptr);

// Where every reading of the machine's last window at its place fell, and the
// one that read furthest took enough real tokens to hold, the machine takes its plan.
bool follow_furthest(Machine& m);

// Runs to the next stop, a split where `stops` holds included. With `retry`,
// predicts where it can and tells a split as soon as one reading is left;
// `retry` then reports a text it refuses that must be read again with the
// full elections before it is repaired.
Exit run(Machine& m, bool* retry = nullptr, FunctionRef<bool()> stops = [] { return false; });

}  // namespace cursiv::engine
