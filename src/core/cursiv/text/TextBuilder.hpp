// Generated text, written as it goes into one buffer.
#pragma once

#include <concepts>
#include <cstddef>
#include <format>
#include <functional>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"

namespace cursiv {

namespace detail {

// What `joined` gives.
template <class Items, class Cell>
struct Joined {
  const Items& items;
  std::string_view separator;
  Cell cell;
};

// What `traced` gives: `content`, from `node` or from where its `member` was
// written.
template <class Content>
struct Traced {
  const AstNode& node;
  std::string_view member;
  std::size_t index;
  Content content;
};

// Whether a part holds a traced part.
template <class Part>
inline constexpr bool kTraces = false;
template <class Content>
inline constexpr bool kTraces<Traced<Content>> = true;
template <class Items, class Cell>
inline constexpr bool kTraces<Joined<Items, Cell>> =
    kTraces<std::remove_cvref_t<std::invoke_result_t<
        const Cell&, std::ranges::range_reference_t<const Items>>>>;

}  // namespace detail

// A piece of a generated text, where it comes from, and the pieces inside it.
struct TraceRegion {
  // The source document, as an index into `TextTrace::sources`.
  std::size_t source = 0;
  TextRange sourceSpan;
  Range sourceRange;
  TextRange targetSpan;
  Range targetRange;
  std::vector<TraceRegion> children;
};

// Where the pieces of a generated text come from: what `take()` gives the
// `TextBuilder` made with it.
struct TextTrace {
  // The URI of each source document, once each.
  std::vector<std::string> sources;
  // The outermost regions, in text order.
  std::vector<TraceRegion> regions;
};

// What it writes are parts: text, a number, a character, any type `std::format`
// knows, a list from `joined`, or a part from `traced`. A part may hold line
// breaks: each line starts at the current indentation and keeps no blanks at
// its end.
class TextBuilder {
 public:
  struct Options {
    // What `open` and `indented` add.
    std::size_t step = 4;
    // The indentation stops growing past this width.
    std::size_t maxIndent = std::numeric_limits<std::size_t>::max();
  };

  TextBuilder() = default;
  explicit TextBuilder(Options options) : _options(options) {}
  // Fills `trace` at `take()` with where the traced text comes from.
  explicit TextBuilder(TextTrace& trace) : _trace(&trace) {}
  TextBuilder(TextTrace& trace, Options options)
      : _options(options), _trace(&trace) {}

  // Lines written while this exists start further to the right.
  class Indented {
   public:
    Indented(const Indented&) = delete;
    Indented& operator=(const Indented&) = delete;
    ~Indented() { _builder._indent -= _by; }

   private:
    friend class TextBuilder;
    Indented(TextBuilder& builder, std::size_t by)
        : _builder(builder), _by(by) {
      _builder._indent += by;
    }
    TextBuilder& _builder;
    std::size_t _by;
  };

  // Writes `parts` on the current line, which goes on. Text, a character or a
  // list's separator may view this builder's text, in a write with no traced
  // part; a formatted value, an item or a cell may not.
  template <class... Parts>
  TextBuilder& write(const Parts&... parts) {
    if ((borrows(parts) || ...)) {
      if constexpr ((detail::kTraces<Parts> || ...))
        throw std::logic_error(
            "TextBuilder: a traced part in a write of its own text");
      TextBuilder copy;
      copy.write(parts...);
      addText(copy._text);
    } else {
      (add(parts), ...);
    }
    return *this;
  }

  // Writes `parts` and ends the line.
  template <class... Parts>
  TextBuilder& line(const Parts&... parts) {
    write(parts...);
    endLine();
    return *this;
  }

  // A line, if any, then what follows it further to the right, until `close`.
  template <class... Parts>
  TextBuilder& open(const Parts&... parts) {
    if constexpr (sizeof...(Parts) != 0) line(parts...);
    _indent += _options.step;
    return *this;
  }

  // Back to the left, then a line, if any.
  template <class... Parts>
  TextBuilder& close(const Parts&... parts) {
    if (_indent < _options.step)
      throw std::logic_error("TextBuilder: a close with no open");
    _indent -= _options.step;
    if constexpr (sizeof...(Parts) != 0) line(parts...);
    return *this;
  }

  [[nodiscard]] Indented indented() { return {*this, _options.step}; }
  [[nodiscard]] Indented indented(std::size_t by) { return {*this, by}; }

  // Writes what `content` writes on this builder, traced to `node` as a
  // `traced` part is.
  template <std::invocable Content>
  TextBuilder& traced(const AstNode& node, Content&& content) {
    const RegionEnd end{*this, openRegion(node, {}, 0)};
    std::invoke(std::forward<Content>(content));
    return *this;
  }

  [[nodiscard]] std::size_t size() const noexcept { return _text.size(); }
  // The text written since `at`, taken out with the regions it holds.
  [[nodiscard]] std::string cutFrom(std::size_t at);

  void reserve(std::size_t bytes) { _text.reserve(bytes); }

  [[nodiscard]] const std::string& text() const noexcept { return _text; }

  // The text, handed over: the builder starts again from nothing. The trace
  // gets the regions of the text, those still open ending with it, and
  // nothing more.
  [[nodiscard]] std::string take();

 private:
  // Whether a part views this builder's text, which a write moves as it grows.
  template <class Part>
  [[nodiscard]] bool borrows(const Part& part) const {
    if constexpr (std::is_convertible_v<const Part&, std::string_view>)
      return holds(part);
    else if constexpr (std::is_same_v<Part, char>)
      return holds(std::string_view(&part, 1));
    else
      return false;
  }

  template <class Items, class Cell>
  [[nodiscard]] bool borrows(const detail::Joined<Items, Cell>& list) const {
    return holds(list.separator);
  }

  template <class Content>
  [[nodiscard]] bool borrows(const detail::Traced<Content>& part) const {
    return borrows(part.content);
  }

  template <class Part>
  void add(const Part& part) {
    if constexpr (std::is_convertible_v<const Part&, std::string_view>) {
      addText(part);
    } else if constexpr (std::is_same_v<Part, char>) {
      addText(std::string_view(&part, 1));
    } else if constexpr (std::integral<Part> && !std::is_same_v<Part, bool>) {
      if constexpr (std::is_signed_v<Part>)
        addNumber(static_cast<long long>(part));
      else
        addNumber(static_cast<unsigned long long>(part));
    } else {
      addText(std::format("{}", part));
    }
  }

  template <class Items, class Cell>
  void add(const detail::Joined<Items, Cell>& list) {
    std::string_view separator;
    for (const auto& item : list.items) {
      addText(separator);
      add(std::invoke(list.cell, item));
      separator = list.separator;
    }
  }

  template <class Content>
  void add(const detail::Traced<Content>& part) {
    const RegionEnd end{*this, openRegion(part.node, part.member, part.index)};
    add(part.content);
  }

  // Out of line: generators are compiled without optimisation, where a string
  // operation written here would cost many times what it costs there.
  [[nodiscard]] bool holds(std::string_view text) const noexcept;
  void addText(std::string_view text);
  void addNumber(long long value);
  void addNumber(unsigned long long value);
  void startLine();
  void endLine();
  void append(std::string_view piece);

  static constexpr std::size_t kNoRegion = static_cast<std::size_t>(-1);

  // A region of the text, in `_regions` from its first visible character.
  struct OpenRegion {
    std::size_t source;
    TextRange sourceSpan;
    Range sourceRange;
    std::size_t region;
  };

  // In the order they start, each after the region it is in.
  struct WrittenRegion {
    std::size_t parent;
    std::size_t source;
    TextRange sourceSpan;
    Range sourceRange;
    std::size_t begin;
    std::size_t end;
  };

  // Ends the region it opened, if any, when it goes.
  struct RegionEnd {
    TextBuilder& builder;
    bool open;
    ~RegionEnd() {
      if (open) builder.closeRegion();
    }
  };

  // `member` empty: the node's own record.
  [[nodiscard]] bool openRegion(const AstNode& node, std::string_view member,
                                std::size_t index);
  void startRegions(std::size_t begin);
  void closeRegion() noexcept;

  std::string _text;
  std::size_t _indent = 0;
  bool _started = false;
  Options _options;
  TextTrace* _trace = nullptr;
  std::vector<OpenRegion> _open;
  std::vector<WrittenRegion> _regions;
  std::unordered_map<std::string, std::size_t, detail::TransparentStringHash,
                     std::equal_to<>>
      _sources;
};

// A list to write: `items` in turn with `separator` between two, each as what
// `cell` gives, the item itself by default. Use it where it stands: it keeps a
// reference to `items`. No item or cell may view the builder's text.
template <class Items, class Cell = std::identity>
  requires std::ranges::input_range<const Items>
[[nodiscard]] detail::Joined<Items, Cell> joined(const Items& items,
                                                 std::string_view separator,
                                                 Cell cell = {}) {
  return {items, separator, std::move(cell)};
}

// A part to write: `content`, traced to `node` from its first to its last
// visible character; a node no document holds adds no region. Use it where it
// stands: it keeps a reference to `content` unless that is a temporary.
template <class Content>
[[nodiscard]] detail::Traced<Content> traced(const AstNode& node,
                                             Content&& content) {
  return {node, {}, 0, std::forward<Content>(content)};
}

// The same, traced to where `Member` of `node` was written: the `index`-th
// time for a list member, clamped to the last, as a check's `property<Member>`
// finds it.
template <auto Member, class Node, class Content>
  requires std::derived_from<Node, typename detail::field_tag<Member>::owner>
[[nodiscard]] detail::Traced<Content> traced(const Node& node,
                                             Content&& content,
                                             std::size_t index = 0) {
  return {node, detail::field_tag<Member>::name, index,
          std::forward<Content>(content)};
}

}  // namespace cursiv
