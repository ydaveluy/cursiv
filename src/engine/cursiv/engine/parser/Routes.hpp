// The ways down stacks a reading shares with others, and the steps taken
// again down each.
#pragma once

#include <cstdint>
#include <vector>

#include "cursiv/engine/parser/Explorer.hpp"

namespace cursiv::engine {

// A pin selects a member of a shared stack. Parent links keep all paths.
// Only the active one links its pins forward, from head to tail.
struct Routes {
  struct Pin {
    std::uint32_t node, first, parent, next;
  };
  std::vector<Pin> pins;
  std::vector<std::uint32_t> forks;
  std::uint32_t head = kNoStack, tail = kNoStack;
  // As the reduction under way began: the node its reading stood on and the
  // split action it had still to derive; and whether a guard looked below.
  std::uint32_t top = kNoStack;
  std::uint32_t arm = kNoStack;
  bool inspected = false;
  // The machine's own election also groups the last fork a walk reaches
  // along its own ways.
  bool share = false;
  // Whether this step may follow a new parent and whether it did.
  enum class Propagation { off, allowed, followed };
  Propagation propagation = Propagation::off;
  // A step to take again along the way `pin` ends; with no step, the way a
  // reading goes down as it reads on again.
  struct Again {
    State<Explorer>* step = nullptr;
    const char* p = nullptr;
    NodeCount at = 0;
    std::uint32_t pin = kNoStack;
  };
  struct Entry {
    Reading reading;
    std::uint32_t arm;
    TextOffset invented;
    Again again;
    std::uint32_t path = kNoStack;
    // A split shares one reading across the arms in [reading.resume, armEnd).
    std::uint32_t armEnd = 0;
  };
  std::vector<Entry> entries;

  CURSIV_NOINLINE void branch(const Explorer& x, State<Explorer>* again,
                              const char* p, NodeCount cell, Token tok);
  CURSIV_NOINLINE void replay(const Cactus& stacks, const char* src,
                              std::uint32_t node);

  // The pin of `node`, taken at `first` after `parent`.
  std::uint32_t pin(std::uint32_t node, std::uint32_t first,
                    std::uint32_t parent) {
    pins.push_back({node, first, parent, kNoStack});
    return static_cast<std::uint32_t>(pins.size() - 1);
  }

  // Extend the active path without revisiting its prefix.
  void take(std::uint32_t node, std::uint32_t first) {
    const auto at = pin(node, first, tail);
    if (tail == kNoStack)
      head = at;
    else
      pins[tail].next = at;
    tail = at;
  }

  std::uint32_t save(Cactus& stacks) {
    if (const auto node = stacks.take_member(); node != kNoStack)
      take(node, stacks.first_of(node));
    return tail;
  }

  // Restore the path ending at this pin, cutting off any old continuation.
  CURSIV_ALWAYS_INLINE void follow(std::uint32_t at) {
    inspected = false;
    tail = at;
    head = kNoStack;
    for (; at != kNoStack; at = pins[at].parent) {
      pins[at].next = head;
      head = at;
    }
  }
};

// The next step of `x`, down the way `way` pins: the step `way` names taken
// again, else the step its reading stands at.
inline Exit step_down(Explorer& x, const Routes::Again& way) {
  x.options.routes->follow(way.pin);
  x.stacks.pinned(way.pin != kNoStack);
  if (way.step == nullptr) return x.step();
  ++x.text.explored;
  return way.step(x, way.p, way.at, x.tok.end, x.tok.head);
}

}  // namespace cursiv::engine
