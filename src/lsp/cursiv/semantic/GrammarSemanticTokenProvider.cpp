#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/word_scalar.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

namespace {

// What this provider tells apart, each coloured with the legend's type of the
// same name.
enum class Category : std::uint8_t {
  Keyword,   // a guarded literal: a word the grammar reserved
  Type,      // a declaration whose class can hold others
  Variable,  // a reference: a name standing for a declaration elsewhere
  Property,  // a declaration whose class holds none
  Number,    // a leaf whose text opens like a number
  String,    // a leaf whose text opens with a quote
  Comment,   // a record of the grammar's `hidden` list
  Operator,  // an unguarded literal: punctuation
};
constexpr std::array<std::string_view, 8> kCategoryTypes = {
    "keyword", "type",   "variable", "property",
    "number",  "string", "comment",  "operator"};

// The CST does not say what a terminal lexes: the first character tells a
// string from a number.
[[nodiscard]] bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

[[nodiscard]] bool literal_token(std::string_view text, Category& category) {
  if (text.empty()) return false;
  const char head = text.front();
  if (head == '"' || head == '\'') {
    category = Category::String;
    return true;
  }
  if (const bool signedNumber = (head == '-' || head == '+' || head == '.') &&
                                text.size() > 1 && is_digit(text[1]);
      is_digit(head) || signedNumber) {
    category = Category::Number;
    return true;
  }
  return false;
}

// The classes with a member that can hold a named node, directly or through
// classes without a name.
[[nodiscard]] std::unordered_set<const AstTypeTag*> owner_classes(
    const AstReflection& reflection) {
  std::unordered_map<const AstTypeTag*, std::vector<const AstTypeTag*>> holders;
  std::vector<const AstTypeTag*> pending;
  for (const AstTypeTag* const type : reflection.getAllTypes()) {
    if (type->readName != nullptr) pending.push_back(type);
    for (const auto* const property :
         reflection.getTypeMetaData(type).properties) {
      if (property->isReference()) continue;
      for (const AstTypeTag* const target : property->targets)
        for (const AstTypeTag* const held : reflection.getAllSubTypes(target))
          holders[held].push_back(type);
    }
  }
  std::unordered_set<const AstTypeTag*> owners;
  while (!pending.empty()) {
    const AstTypeTag* const held = pending.back();
    pending.pop_back();
    for (const AstTypeTag* const holder : holders[held])
      if (owners.insert(holder).second && holder->readName == nullptr)
        pending.push_back(holder);
  }
  return owners;
}

}  // namespace

GrammarSemanticTokenProvider::GrammarSemanticTokenProvider(
    const CoreServices& core)
    : DefaultCoreService(core), _owners(owner_classes(*core.astReflection)) {}

void GrammarSemanticTokenProvider::computeHighlighting(
    const Document& document, TextOffset begin, TextOffset end,
    SemanticTokenAcceptor accept, const CancellationToken& token) const {
  throwIfCancelled(token);
  if (!document.hasAst()) return;

  // Resolved per request: a derived provider may rename the legend's rows.
  std::array<std::optional<std::uint32_t>, kCategoryTypes.size()> types;
  for (std::size_t i = 0; i < types.size(); ++i)
    types[i] = tokenType(kCategoryTypes[i]);
  // A name accepted before the leaf inside it covers the same bytes, so the
  // name is what survives.
  const auto colour = [&](TextOffset from, TextOffset to, Category category) {
    if (const auto& type = types[static_cast<std::size_t>(category)])
      accept(SemanticToken{.begin = from, .end = to, .type = *type});
  };

  const ParseResult& parsed = document.parseResult;
  const Cst& cst = parsed.cst();
  const Grammar& grammar = services.parser->getGrammar();
  // A token touches the window when it neither ends before it nor starts
  // after it; one cut by the edge is coloured whole.
  const auto touches = [&](TextOffset from, TextOffset to) {
    return from < end && to > begin;
  };

  // The window's leaves: from the first one ending past `begin` to the last
  // one starting before `end`, `past` the leaf after it or `size()`.
  const NodeId first = cst.leafAfter(begin);
  NodeId past = first;
  while (past < cst.size() && cst[past].begin < end) {
    throwIfCancelled(token);
    past = cst.nextLeaf(past);
  }

  // 1. Declarations. A name lies in its node's record, so only the nodes whose
  // record holds a leaf of the window, or the gap it falls in, are asked.
  const auto declare = [&](const AstNode& node) {
    throwIfCancelled(token);
    const auto name =
        services.nameProvider->getNameNode(node, &document, token);
    if (!name || name.end() <= name.begin() ||
        !touches(name.begin(), name.end()))
      return;
    colour(name.begin(), name.end(),
           _owners.contains(node.type) ? Category::Type : Category::Property);
  };
  if (first < cst.size() && past > 0) {
    const NodeId last = cst.leafBefore(past);
    const OwnedNodes all = parsed.nodes();
    auto at = std::ranges::lower_bound(all, first, {}, &AstNode::cstNodeId);
    for (; at != all.end() && (*at)->cstNodeId <= last; ++at) declare(**at);
    for (const AstNode* p = at != all.end() ? *at : nullptr; p != nullptr;
         p = p->parent)
      if (p->cstNodeId < cst.size() && cst.subtreeBegin(p->cstNodeId) <= last)
        declare(*p);
  }

  // 2. References, read from the document's table since only the grammar can
  // resolve one. An unresolved name is still coloured.
  if (const DocumentReferences* const refs = parsed.references.get()) {
    const auto reference = [&](TextOffset from, TextOffset to) {
      if (to > from && touches(from, to)) colour(from, to, Category::Variable);
    };
    refs->visitIn(
        begin, end, token,
        [&](TextOffset lo, TextOffset hi, const AstNode&, bool) {
          reference(lo, hi);
        },
        [&](LinkingErrorKind, TextOffset lo, TextOffset hi,
            const ReferenceInfo&) { reference(lo, hi); });
  }

  // 3. The window's leaves, those before the entry too: a comment ahead of the
  // first keyword is coloured.
  const auto colourLeaf = [&](const CstLeaf& leaf) {
    throwIfCancelled(token);
    if (leaf.end <= leaf.begin) return;
    // `hidden` means comment: the grammar's `hidden` list is recorded, its
    // `ignored` list is not, so whitespace never appears here to be mistaken
    // for one.
    if (leaf.hidden) {
      colour(leaf.begin, leaf.end, Category::Comment);
      return;
    }
    // Read as the parser spelled it; coloured at the document's offsets.
    const std::string_view text = cst.spelling(leaf.id);
    Category category = Category::Keyword;
    if (grammar.recordIsLiteral(cst[leaf.id])) {
      // A literal that opens with a letter or `_` is a keyword the grammar
      // reserved; the rest of them is punctuation.
      std::size_t len = 0;
      const char32_t head =
          text.empty() ? U'\0' : scalarAt(text.data(), text.size(), len);
      const bool word =
          detail::word_scalar(head) && (head < U'0' || head > U'9');
      category = word ? Category::Keyword : Category::Operator;
    } else if (!literal_token(text, category)) {
      return;  // an identifier that is neither declared nor referenced
    }
    colour(leaf.begin, leaf.end, category);
  };
  for (NodeId id = first; id < past; id = cst.nextLeaf(id))
    colourLeaf(cst.asLeaf(id));
}

}  // namespace cursiv
