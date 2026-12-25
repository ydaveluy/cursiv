// The tree builder: one pass over the records a parse wrote, in the order
// they closed, each record running the code of its element.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ParseResultBuilder.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

class AstBuilder;
struct GrammarFacts;

inline constexpr std::uint16_t kNoAction = 0xFFFF;

// A value waiting for the node that takes it: the record it was read at, the
// write it waits for and the number of that write's member, none for a node
// no write names yet, and the node it carries, null for text.
struct Pending {
  NodeId record;
  std::uint16_t action;
  std::uint16_t member;
  AstNode* node;
};

// A write: its action, and the number of the member it writes.
struct DeferredWrite {
  std::uint16_t action = kNoAction;
  std::uint16_t member = detail::kNoIndex;
};
// What a record does to the tree: `run`, then `write` of the node the record
// holds where `write` names an action. Given the end of the waiting values, it
// returns their new end.
struct AstRecord {
  Pending* (*run)(AstBuilder&, NodeId, const CstNode&, Pending* top,
                  DeferredWrite write) = nullptr;
  DeferredWrite write;
};
// Writes the values waiting from `first` up to `top`, of which there is one.
using AstFill = void (*)(AstBuilder&, AstNode* owner, const Pending* first,
                         const Pending* top);
// The text a record denotes through its own conversions, given the texts of
// its parts; false where a conversion failed. Where a conversion takes no
// input, `reads` is false: the record's parts are not gathered.
struct AstText {
  bool (*convert)(AstBuilder&, NodeId, std::span<const std::string_view> parts,
                  std::string_view& out) = nullptr;
  bool reads = true;
  bool joined = false;
  // The first step takes one text and no rule underneath converts it.
  bool tokens = false;
};
// The value a record's conversion gives: `type` stands for the type by its
// address, and `read` writes an `optional` of it.
struct AstValue {
  const char* type = nullptr;
  bool (*read)(AstBuilder&, NodeId, void* out) = nullptr;
};
// Writes a waiting value, the first of those up to `top`, into an owner whose
// class is checked at run time.
using AstWrite = void (*)(AstBuilder&, AstNode* owner, const Pending&,
                          const Pending* top);

// The words a state gives a completion, told by the top two bits: a shifted
// terminal and the write above bit 16; a rule called there, with its write and
// set of terminals; a node begun there; and, alone, a repetition led to it.
inline constexpr std::uint32_t kCaretRule = 0x80000000u;
inline constexpr std::uint32_t kCaretNode = 0x40000000u;
inline constexpr std::uint32_t kCaretTurn = 0xC0000000u;

// Each conversion block is stored once, including the all-empty block.
template <class T>
struct AstSlots {
  static constexpr std::size_t kBlock = 16;
  const T* const* blocks = nullptr;
  explicit operator bool() const { return blocks != nullptr; }
  const T& operator[](std::size_t i) const {
    return blocks[i / kBlock][i % kBlock];
  }
};

// A language's tree builder as its generated source states it, all constant.
struct AstTables {
  // Elements below writeCount leave a member waiting. The next ones, up to
  // recordCount, run their tree action.
  const DeferredWrite* deferred = nullptr;
  const AstRecord* records = nullptr;
  std::uint32_t writeCount = 0;
  std::uint32_t recordCount = 0;
  std::uint32_t elementCount = 0;
  AstWrite write = nullptr;
  // Per element, the conversions of its record's text and the value it
  // gives; each null for a language that has none.
  AstSlots<AstText> texts;
  AstSlots<AstValue> values;
  const detail::AstMetaData* meta = nullptr;
  // The grammar's answers, among them the words it reads in any letter case.
  const GrammarFacts* grammar = nullptr;
  // What a completion reads: per action the member of `meta` it writes; per
  // state its list `k` of the words above (`caretOf`, 0 for none), `caretWord`
  // from `caretAt[k - 1]` to `caretAt[k]`; `caretSets` has the table's width.
  const std::uint16_t* memberOf = nullptr;
  const std::uint32_t* caretOf = nullptr;
  const std::uint32_t* caretAt = nullptr;
  const std::uint32_t* caretWord = nullptr;
  const std::uint64_t* caretSets = nullptr;
};

class AstBuilder {
 public:
  // The tree of `tree`'s records, which the result keeps.
  static ParseResult build(const AstTables& tables, Cst&& tree,
                           const CancellationToken& cancelToken);

  // What the code of a record or a write reads, and the result it writes.
  const AstTables& tables;
  ParseResultBuilder out;
  const Cst& cst;
  // The parse repaired the text: a token it invented denotes nothing, and a
  // write that reads one leaves its member as it was.
  const bool repaired;
  const CancellationToken& stop;
  static constexpr NodeCount kStopRecords = 64 * 1024;
  // Asks whether to stop at the last of each `kStopRecords` steps.
  CURSIV_ALWAYS_INLINE void poll(NodeCount step) const {
    if (step % kStopRecords == kStopRecords - 1) throwIfCancelled(stop);
  }
  // Whether a repair invented the text of record `id`: the token itself, or
  // one of those a data rule read.
  [[nodiscard]] bool invented(NodeId id);

  // The waiting values end at `top`, which each record's code hands on.
  [[nodiscard]] CURSIV_ALWAYS_INLINE Pending* push(Pending* top,
                                                   const Pending& item) {
    if (top == _limit) [[unlikely]]
      top = grow();
    *top = item;
    return top + 1;
  }
  // The first of the waiting values inside the record.
  [[nodiscard]] CURSIV_ALWAYS_INLINE static Pending* inside(NodeId id,
                                                            const CstNode& node,
                                                            Pending* top) {
    const NodeId begin = id - (node.subtreeSize - 1);
    while (top[-1].record + 1 > begin) --top;
    return top;
  }
  [[nodiscard]] Pending* nestBody(NodeId id, Pending* top) const {
    for (const NodeId child : cst.reverseChildren(id))
      if (cst[child].element() < kSkippedElement)
        return inside(child, cst[child], top);
    broken(id);
  }
  // The node a nest wraps: the one among the values from `first` up to `end`
  // that no write names yet, the other values there written into it.
  AstNode* wrapped(Pending* first, Pending* end, NodeId id);
  // The node of class `type` among the values from `first` up to `top` that no
  // write names yet: it takes record `id`, the one its rule closes.
  AstNode* adopt(const AstTypeTag* type, Pending* first, Pending* top,
                 NodeId id);
  // The first node read inside record `id` that no write names yet and
  // `takes` accepts.
  AstNode* take(bool (*takes)(const AstTypeTag*) noexcept, NodeId id,
                const CstNode& node, Pending* top);
  [[noreturn]] void broken(NodeId id) const;

  // Where a write's value is: the record's one visible child, else the record
  // itself.
  [[nodiscard]] CURSIV_ALWAYS_INLINE NodeId payload(NodeId id) const {
    return cst[id].subtreeSize == 1 ? id : payload_below(id);
  }
  // The texts of the parts of record `id`, in order, trivia left out: its
  // tokens, and each rule read inside it whose text is converted as one part,
  // converted. Valid until the next call; false where a conversion failed.
  [[nodiscard]] bool parts(NodeId id, std::span<const std::string_view>& out,
                           bool forConverter = true);
  // Texts as one: a view of the source where they all touch, else text the
  // tree keeps.
  [[nodiscard]] std::string_view join(std::span<const std::string_view> parts);
  // The text record `id` denotes: its parts joined, through its own
  // conversions. A language that converts no text on the way reads a token
  // here.
  [[nodiscard]] CURSIV_ALWAYS_INLINE bool denoted(NodeId id,
                                                  std::string_view& out,
                                                  bool forConverter) {
    const CstNode& top = cst[id];
    if (tables.texts && tables.texts[element(top)].convert != nullptr)
        [[unlikely]]
      return converted(id, out, forConverter);
    if (top.subtreeSize != 1) return joined(id, out, forConverter);
    out = cst.text(top);
    return forConverter ? top.hasMatchedText()
                        : !(out.empty() && top.isRecovered());
  }
  // The value of type `type` that record `id` gives, or the one record under
  // it that does, written to the `optional` at `out`.
  [[nodiscard]] bool value(NodeId id, const char* type, void* out);
  // Whether each token of record `id` was read as a word in any letter case.
  [[nodiscard]] bool folds(NodeId id);
  // A converter's view already lives as long as the tree. Copy owned text.
  template <class Text>
  [[nodiscard]] std::string_view keep(Text&& text) const {
    const std::string_view view = text;
    if constexpr (std::is_same_v<std::remove_cvref_t<Text>, std::string_view>)
      return view;
    return out.keepText({&view, 1});
  }
  // A conversion that failed, said at the record it read.
  CURSIV_COLD void fail(std::string message, NodeId at);

 private:
  AstBuilder(const AstTables& tables, ParseResult& result,
             const CancellationToken& cancelToken);
  ~AstBuilder();
  AstBuilder(const AstBuilder&) = delete;
  AstBuilder& operator=(const AstBuilder&) = delete;

  // The end of the values left waiting by the records from `first` to `root`.
  [[nodiscard]] Pending* run(NodeId first, NodeId root);
  // Makes room above a full stack, and returns its end.
  CURSIV_COLD Pending* grow();
  [[nodiscard]] NodeId payload_below(NodeId id) const;

  // The element of a record that has one, else the one past the last, which
  // every table holds an empty answer for: trivia and a record with no
  // action stand past every element.
  [[nodiscard]] CURSIV_ALWAYS_INLINE std::uint32_t element(
      const CstNode& node) const {
    const std::uint32_t e = node.element();
    return e < tables.elementCount ? e : tables.elementCount;
  }
  // The tokens of record `id`, a view of the source where they all touch;
  // false where a repair invented one.
  [[nodiscard]] bool joined(NodeId id, std::string_view& out,
                            bool forConverter);
  [[nodiscard]] bool converted(NodeId id, std::string_view& out,
                               bool forConverter);

  // A record whose parts are being gathered: how many records under it are
  // still to read, the last first, where its parts begin, and the largest
  // part the tree keeps, which their join grows in place.
  struct Gathering {
    NodeId record;
    NodeId begin;
    NodeCount left;
    bool grouped, forConverter;
    std::size_t base;
    ParseResultBuilder::Joined kept{};
  };

  std::vector<std::string_view> _parts;
  std::vector<Gathering> _gathering;
  // Invented leaves in [cst.entryBegin(), _unchecked), in record order.
  std::vector<NodeId> _invented;
  NodeId _unchecked = cst.entryBegin();
  // The waiting values, the last read on top: in `_small` until a tree needs
  // more.
  static constexpr std::size_t kSmallStack = 64;
  // The sentinel in slot zero has record + 1 equal to zero.
  Pending _small[kSmallStack];
  Pending* _base = _small;
  Pending* _limit = _small + kSmallStack;
};

}  // namespace cursiv::engine
