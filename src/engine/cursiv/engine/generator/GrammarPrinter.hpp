#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/text/unicode/UnicodeRange.hpp"
#include "cursiv/utils/Descent.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"

// Renders a grammar image as reviewable text: `{T}` marks where a node is
// allocated, `'kw'` a literal, `"kw"` a keyword that ends at a word boundary.

namespace cursiv::engine::gen {

// Writes the members of a bracketed character class, escaping its
// metacharacters.
void append_class_ranges(std::string& out,
                         std::span<const unicode::Range> ranges,
                         std::string_view escaped);

// The printed grammar: each rule's span of `text` and the rules it uses, by
// index.
struct GrammarDump {
  struct Rule {
    std::uint32_t imageRule;
    std::string name;
    std::size_t begin = 0;
    std::size_t size = 0;
    std::vector<std::size_t> dependencies;
  };
  std::string text;
  std::vector<Rule> rules;
};

// Rules are named in order of first appearance, never two alike: the second
// `Dup` gets its qualified name, or that name spelled from the global scope.
class GrammarPrinter {
 public:
  explicit GrammarPrinter(GrammarImage& image) : _image(image) {}

  // The whole grammar, a rule per line: one longer than `width` is broken at
  // its top-level alternatives and filled.
  [[nodiscard]] GrammarDump dump(std::size_t width = 92) &&;
  std::string spell(ImageId node);

 private:
  // Enough precedence to decide brackets: `(name=X)*` and `name=X*` print
  // apart.
  enum class Prec { Choice, Sequence, Prefix, Item };

  std::size_t index_for(std::uint32_t rule);
  const std::string& reference_name(std::uint32_t rule);
  void name_list(std::string& out, ImageRules rules);
  void trivia(std::string& out, const ImageTrivia& scope);
  void hold(std::string& out, std::string_view text);
  void refer(std::string& out, std::uint32_t rule);
  void fold(std::string& out, std::string_view line, std::size_t width) const;
  void line(std::string& out, std::uint32_t rule);
  void infix_line(std::string& out, std::uint32_t rule);

  Prec prec(ImageId node) const;
  detail::Descent<void> emit(std::string& out, ImageId node, bool top = false);
  detail::Descent<void> item(std::string& out, ImageId node, Prec here);
  detail::Descent<void> emit_lit(std::string& out, const ImageNode& n);
  detail::Descent<void> emit_choice(std::string& out, const ImageNode& n,
                                    bool top);
  detail::Descent<void> emit_repeat(std::string& out, const ImageNode& n);
  detail::Descent<void> emit_write(std::string& out, const ImageNode& n,
                                   std::string_view op);
  bool printed_by_next(const ImageNode& choice, std::uint32_t arm) const;

  GrammarImage& _image;
  std::vector<GrammarDump::Rule> _entries;
  struct Visit {
    std::uint32_t entry = kNoImage;
    std::uint32_t caller = kNoImage;
  };
  std::vector<Visit> _visits;
  std::unordered_map<std::string, std::size_t, detail::TransparentStringHash,
                     std::equal_to<>>
      _names;
  std::uint32_t _current = kNoImage;
  // In the line being printed: where its body begins, and the spaces of the
  // body where it may not break.
  std::size_t _head = 0;
  std::vector<std::size_t> _held;
  std::size_t _synth = 0;
};

}  // namespace cursiv::engine::gen
