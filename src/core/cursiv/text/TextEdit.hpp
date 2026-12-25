#pragma once

#include <optional>
#include <string>

#include "cursiv/text/Range.hpp"

namespace cursiv {

// A replacement an editor asks for, in the client's unit.
struct TextEdit {
  Range range;
  std::string newText;
};

// One notification's change: a ranged replacement, or -- range absent -- a
// text that replaces the whole document.
struct TextDocumentContentChangeEvent {
  std::optional<Range> range;
  std::string text;
};

}  // namespace cursiv
