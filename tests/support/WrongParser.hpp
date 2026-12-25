#pragma once

#include <functional>
#include <optional>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/FunctionRef.hpp"

namespace support {

// Reads another text than the one it is given, or refuses it.
struct WrongParser final : cursiv::Parser {
  using Reading =
      std::function<std::optional<std::string_view>(std::string_view)>;

  WrongParser(const cursiv::Parser& parser, Reading reading)
      : inner(parser), reads(std::move(reading)) {}

  [[nodiscard]] const cursiv::Grammar& getGrammar() const noexcept override {
    return inner.getGrammar();
  }
  using Parser::parse;
  [[nodiscard]] cursiv::ParseResult parse(
      std::string_view text,
      const cursiv::CancellationToken& cancel) const override {
    const auto read = reads(text);
    return read ? inner.parse(*read, cancel) : cursiv::ParseResult{};
  }

  const cursiv::Parser& inner;
  Reading reads;
};

// The failures `run` counts, taken back out of the verdict.
[[nodiscard]] inline int failures_of(cursiv::FunctionRef<void()> run) {
  const int before = cursiv::test::failures;
  run();
  return std::exchange(cursiv::test::failures, before) - before;
}

}  // namespace support
