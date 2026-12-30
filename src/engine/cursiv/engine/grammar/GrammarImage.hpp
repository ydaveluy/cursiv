#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cursiv/grammar/Association.hpp"

// A grammar as flat data: its types become constant descriptors
// (`ImageOf.hpp`) interned into vectors that ordinary code reads. Two
// spellings of one type are one node.

namespace cursiv::engine {

struct RowDesc;

namespace gen {

using ImageId = std::uint32_t;
inline constexpr ImageId kNoImage = ~ImageId{0};

enum class ImageKind : std::uint8_t {
  epsilon,
  lit,
  cpset,
  byte,
  eof,
  indent,
  dedent,
  gapHas,
  gapIs,
  implied,
  through,
  mark,
  same,
  seq,
  choice,
  unordered,
  repeat,
  notOf,
  andOf,
  trigger,
  ref,
  create,
  nest,
  assign,
  append,
  flag,
  skip,
  doc,
  commit,
  scan,
};

inline constexpr std::uint8_t kLitFolded = 1;
inline constexpr std::uint8_t kLitGuardWord = 2;
inline constexpr std::uint8_t kCpNot = 1;
inline constexpr std::uint8_t kGapLine = 1;
// A choice or sequence `paths` made on a cycle that no terminal call breaks:
// a reader stops where it goes round the cycle again.
inline constexpr std::uint8_t kSideCycle = 1;

enum class ImageRuleKind : std::uint8_t { terminal, data, node, infix };

struct ImageRuleDesc;
struct ImageStageDesc;
struct ImageGrammarDesc;

using ImageRules = std::span<const ImageRuleDesc* const>;
struct ImageTrivia {
  ImageRules ignored, hidden;
};

struct ImageClassDesc {
  std::uint64_t props = 0;
  bool complement = false;
  std::string_view scalars{};
  bool operator==(const ImageClassDesc&) const = default;
};

struct ImageDesc {
  ImageKind kind{};
  std::uint8_t flags = 0;
  std::span<const ImageDesc* const> children{};
  // A call's rule, or a skip's trivia.
  const ImageRuleDesc* rule = nullptr;
  const ImageTrivia* trivia = nullptr;
  std::uint64_t m = 0;
  std::uint64_t n = 0;
  std::string_view text{};
  std::string_view text2{};
  // The directive's action.
  const RowDesc* row = nullptr;
};

// A rule from the stage, its body and its actions.
struct ImageOpDesc {
  const ImageDesc* op = nullptr;
  const RowDesc* row = nullptr;
};

struct ImageStageLevelDesc {
  Association group = Association::Left;
  std::span<const ImageOpDesc> ops{};
  // A prefix or postfix level's own node, and the member its operand goes to.
  const RowDesc* climbRow = nullptr;
  const RowDesc* operandRow = nullptr;
};

struct ImageStageDesc {
  ImageRuleKind kind = ImageRuleKind::terminal;
  // The type a rule returns, where it is not plain text; an infix rule's node.
  std::string_view returns{};
  const ImageDesc* body = nullptr;
  // The action its record ends with.
  const RowDesc* closeRow = nullptr;
  const ImageRuleDesc* primary = nullptr;
  const RowDesc* climbRow = nullptr;
  const RowDesc* leftRow = nullptr;
  const RowDesc* rightRow = nullptr;
  // The member an infix rule's binary operators go to.
  std::string_view op{};
  std::span<const ImageStageLevelDesc> levels{};
};

struct ImageRuleDesc {
  std::string_view name{};
  std::string_view qualified{};
  bool anonymous = false;
  const ImageStageDesc* stage = nullptr;
};

struct ImageGrammarDesc {
  std::string_view name{};
  const ImageRuleDesc* entry = nullptr;
  ImageTrivia trivia{};
  ImageClassDesc bound{};
  bool caseInsensitive = false;
  // The brackets between which indentation says nothing, those that bring
  // line ends back, the terminal that ends a line and the trivia whose line
  // ends end one too; none where not named.
  const ImageDesc* indentOpen = nullptr;
  const ImageDesc* indentBlock = nullptr;
  const ImageDesc* indentClose = nullptr;
  const ImageRuleDesc* indentNewline = nullptr;
  const ImageDesc* indentNewlineIn = nullptr;
  // The actions it publishes, in the order that numbers them.
  std::span<const RowDesc* const> rows{};
};

struct ImageNode {
  ImageKind kind{};
  std::uint8_t flags = 0;
  ImageId first = 0;
  std::uint32_t count = 0;
  std::uint32_t a = kNoImage;
  std::uint64_t m = 0;
  std::uint64_t n = 0;
  std::string_view text{};
  std::string_view text2{};
  union {
    const RowDesc* row = nullptr;
    const ImageTrivia* trivia;
  };

  ImageClassDesc characterClass() const {
    return {m, (flags & kCpNot) != 0, text};
  }
};

// An image interns nodes and rules as they are read. It belongs to one reader
// at a time.
struct GrammarImage {
  std::vector<ImageNode> nodes;
  std::vector<ImageId> children;
  std::vector<const ImageRuleDesc*> rules;
  std::string_view name;
  ImageTrivia trivia;
  ImageClassDesc bound;
  bool caseInsensitive = false;
  ImageId indentOpen = kNoImage;
  ImageId indentBlock = kNoImage;
  ImageId indentClose = kNoImage;
  std::uint32_t indentNewline = kNoImage;
  ImageId indentNewlineIn = kNoImage;
  std::span<const RowDesc* const> rows;

  const ImageStageDesc& stage(std::uint32_t rule) const {
    return *rules[rule]->stage;
  }

  void open(const ImageGrammarDesc& grammar);
  // A case-insensitive grammar folds every literal that has a letter.
  ImageId node(const ImageDesc& desc);
  // A sequence or a choice of the nodes `parts`, made anew.
  ImageId group(ImageKind kind, std::span<const ImageId> parts);
  std::uint32_t rule(const ImageRuleDesc& desc);
  // Whether literal `n` reads only where no word goes on past it: a keyword
  // whose spelling ends in the grammar's word class.
  [[nodiscard]] bool wordGuarded(const ImageNode& n) const;
  // `id` past the comments written on it and the calls to terminals that
  // read nothing else, each chain followed once.
  ImageId bare(ImageId id);
  // The one part of sequence `seq` that reads, the others only testing the
  // text around it; `seq.count` where none or several do.
  std::uint32_t reading_part(const ImageNode& seq);
  // The paths of `body` through its choices, past parts that only test, by
  // where they end: a keyword, another literal, anything else. A side is one
  // node, none if unused, or the shared `kSideCycle` cycle where paths loop.
  std::array<ImageId, 3> paths(ImageId body);

 private:
  std::vector<ImageId> _bare;
  // The nodes of the cycles `paths` made, by the node and side each stands for.
  std::map<std::pair<ImageId, std::uint8_t>, ImageId> _cycles;

  std::unordered_map<const ImageDesc*, ImageId> _nodes;
  std::unordered_map<const ImageRuleDesc*, std::uint32_t> _rules;
};

}  // namespace gen

}  // namespace cursiv::engine
