// The ways down stacks a reading shares with others, and the steps taken
// again down each.
#pragma once

#include <cstdint>
#include <vector>

#include "cursiv/engine/parser/Explorer.hpp"

namespace cursiv::engine {

// The ways down the stack where nodes stand for others. A walk follows
// `path`, the pins of the nodes it takes from the top where one tells; the
// pins of the other ways wait in `forks` until the reduction under way is
// over, then in `entries` to be read from that reduction again.
struct Routes {
  // The node taken at `first`, after the pin `parent`.
  struct Pin { std::uint32_t node, first, parent, depth; };
  std::vector<Pin> pins;
  std::vector<std::uint32_t> path, forks;
  // As the reduction under way began: the node its reading stood on and the
  // split action it had still to derive; and whether a guard looked below.
  std::uint32_t top = kNoStack;
  std::uint32_t arm = kNoStack;
  bool inspected = false;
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
  };
  std::vector<Entry> entries;

  // The pin of `node`, taken at `first` after `parent`.
  std::uint32_t pin(std::uint32_t node, std::uint32_t first, std::uint32_t parent) {
    pins.push_back({node, first, parent, parent == kNoStack ? 1 : pins[parent].depth + 1});
    return static_cast<std::uint32_t>(pins.size() - 1);
  }
  [[nodiscard]] std::uint32_t last() const { return path.empty() ? kNoStack : path.back(); }

  // The walks of the next step follow the way `pin` ends.
  CURSIV_ALWAYS_INLINE void follow(std::uint32_t pin) {
    inspected = false;
    if (pin == kNoStack && path.empty()) return;
    path.resize(pin == kNoStack ? 0 : pins[pin].depth, kNoStack);
    for (auto i = path.size(); i != 0; pin = pins[pin].parent) path[--i] = pin;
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
