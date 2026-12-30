// The arms the tokens that come prove, told ahead: at a split, the only arm
// that can read on, by the states under it and the few tokens past the one in
// hand.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/Pack.hpp"
#include "cursiv/engine/parser/Tables.hpp"

namespace cursiv::engine::gen {

// Interned prefix proofs and their decisions by cell, frame depth and state,
// with the walks they are made of, each read once.
struct PrefixPredictions {
  // `predecessors` lists per state those a step enters it from; `givesBack`
  // tells the productions whose reduction gives the token in hand back.
  PrefixPredictions(const Packed& packed,
                    const std::vector<std::vector<std::uint32_t>>& predecessors,
                    const std::vector<bool>& givesBack);
  // The states that may lie `depth` frames below `state`, none past `limit`.
  std::span<const std::uint32_t> ancestors(std::uint32_t state,
                                           std::uint32_t depth,
                                           std::size_t limit);
  const std::vector<std::vector<std::uint32_t>>& predecessors;
  const std::vector<bool>& givesBack;
  // Per nonterminal, whether its gotos have exactly one target.
  std::vector<bool> singleGoto;
  // Token choices for a reader stack, a byte per terminal: the number of the
  // row once emitted, the terminals it reads on and those that end a look.
  struct Shifts {
    std::uint32_t row = kNone;
    Bits taken, ends;
  };
  using ShiftRows = std::map<std::string, Shifts>;
  // A tentative row includes reductions or guarded shifts that the lookahead
  // alone cannot prove.
  struct Row {
    ShiftRows::value_type* shifts = nullptr;
    bool tentative = false, direct = false;
  };
  // The top state of a stack over the frame below, made once, and the stack's
  // row after reductions. The first frame is the empty stack.
  struct Frame {
    std::uint32_t state, parent, size;
    ShiftRows::value_type* next = nullptr;
  };
  // A reading of an arm still in play: the top frame of its stack, 0 where
  // unknown, and the terminal it reads the token in hand as, `kNoToken` for the
  // one it is held as. An open one may read otherwise too.
  struct Rival {
    std::uint32_t stack;
    std::uint32_t arm;
    std::uint16_t held;
    bool open;
    auto operator<=>(const Rival&) const = default;
  };
  // Per terminal, the place of the one action a state takes on it, and the
  // terminals whose text it may read again.
  struct Actions {
    std::vector<std::uint32_t> one;
    Bits doubted;
  };
  // The walks every cell's prediction shares, dropped once the cells are
  // predicted.
  struct Cache {
    // Per state, the target of each nonterminal, sorted by nonterminal.
    std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> gotos;
    // Per nonterminal, its target whatever the state, or kNone.
    std::vector<std::uint32_t> common;
    // Per mode, the terminals whose text it may read as another too.
    std::vector<Bits> tied;
    // The terminals that can leave the reader at the start of a line.
    Bits endsLine;
    std::vector<bool> reads;  // Per state, whether a prediction may read there.
    VisitMarks walked;
    std::vector<Actions> actions;
    std::vector<Row> rows;
    std::vector<Frame> frames{{}};
    std::unordered_map<std::uint64_t, std::uint32_t> frameOf;
    ShiftRows shifts;
    // The row of a stack by the states it depends on, from the top.
    std::unordered_map<std::vector<std::uint32_t>, ShiftRows::value_type*,
                       WordsHash>
        tops;
    std::map<std::vector<Rival>, PrefixPlan> plans;
    // The states below each state by depth, filled as they are asked for.
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> ancestors;
  };
  Cache cache;
  std::vector<std::uint8_t> shifts;
  // The arms that read one token, and the look past each terminal that leaves
  // several.
  using Steps = std::vector<std::pair<std::uint16_t, std::uint32_t>>;
  struct Look {
    std::vector<PrefixArm> arms;
    Steps steps{};
  };
  std::vector<Look> looks;
  // The state `depth` frames down selects a plan or takes the fallback. An
  // empty plan defers.
  struct Decision {
    std::uint32_t depth = 0;
    PrefixPlan fallback{};
    // State and plan pairs in strictly increasing state order.
    std::vector<std::pair<std::uint32_t, PrefixPlan>> contexts{};
    auto operator<=>(const Decision&) const = default;
  };
  // The distinct decisions, numbered, and the one each cell starts from.
  std::map<Decision, std::uint32_t> ways;
  std::map<std::uint32_t, std::uint32_t> cells;
  // Keeps one of the looks, and of the decisions, that tell arms alike.
  void share();
};

// The plan of the cell of state `state` whose arms are `actions`. Where it is
// of tied terminals, `told` is what `Rival::held` is for each arm.
void prefix_predictions(PrefixPredictions& out, const Cfg& cfg,
                        const Packed& packed, std::uint32_t state,
                        std::uint32_t cell,
                        std::span<const PackedAction> actions,
                        std::span<const std::uint16_t> told = {});

}  // namespace cursiv::engine::gen
