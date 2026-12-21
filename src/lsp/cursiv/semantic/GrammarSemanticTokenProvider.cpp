#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/NamedNodes.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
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
  Type,      // a declaration that owns other declarations
  Variable,  // a reference: a name standing for a declaration elsewhere
  Property,  // a declaration that owns none: a member of its owner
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

// Whether a declaration lies below `node`, as `collect_named_nodes` nests
// them; found among the nodes of its record's subtree, the nearest first, so
// a chain of declarations climbs one step each.
[[nodiscard]] bool owns_a_name(const Document& document,
                               const NameProvider& names, const AstNode& node,
                               const CancellationToken& token) {
  const Cst& cst = document.parseResult.cst();
  const OwnedNodes all = document.parseResult.nodes();
  const NodeId id = node.cstNodeId;
  const NodeId from = cst.subtreeBegin(id);
  for (auto at = std::ranges::upper_bound(all, id, {}, &AstNode::cstNodeId);
       at != all.begin() && (*std::prev(at))->cstNodeId >= from;) {
    const AstNode* const candidate = *--at;
    throwIfCancelled(token);
    if (candidate == &node || !names.getNameNode(*candidate, token, &document))
      continue;
    // A parent's record never comes before its child's.
    for (const AstNode* p = candidate->parent;
         p != nullptr && p->cstNodeId <= id; p = p->parent)
      if (p == &node) return true;
  }
  return false;
}

}  // namespace

GrammarSemanticTokenProvider::GrammarSemanticTokenProvider(
    const CoreServices& core)
    : DefaultCoreService(core) {
  const auto* session = dynamic_cast<const SharedLspServices*>(&shared);
  if (!session || !session->languageServer) return;
  session->languageServer->onInitialize(
      [delta = _delta](const lsp::InitializeParams& params) {
        const auto& text = params.capabilities.textDocument;
        const auto* full =
            text && text->semanticTokens && text->semanticTokens->requests.full
                ? std::get_if<lsp::ClientSemanticTokensRequestFullDelta>(
                      &*text->semanticTokens->requests.full)
                : nullptr;
        *delta = full && full->delta.value_or(false);
      });
}

lsp::SemanticTokensOptions GrammarSemanticTokenProvider::semanticTokensOptions()
    const {
  auto options = AbstractSemanticTokenProvider::semanticTokensOptions();
  options.full = lsp::SemanticTokensFullDelta{.delta = *_delta};
  return options;
}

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
  const bool whole = begin == 0 && end >= cst.text().size();
  const NodeId first = whole ? 0 : cst.leafAfter(begin);
  NodeId past = first;
  while (!whole && past < cst.size() && cst[past].begin < end) {
    throwIfCancelled(token);
    past = cst.nextLeaf(past);
  }

  // 1. Declarations and their owners, nested as the outline nests them.
  const auto declare = [&](const CstNodeView& nameNode, bool owner) {
    if (nameNode.end() <= nameNode.begin() ||
        !touches(nameNode.begin(), nameNode.end()))
      return;
    colour(nameNode.begin(), nameNode.end(),
           owner ? Category::Type : Category::Property);
  };
  if (whole) {
    const detail::NamedNodes named =
        detail::collect_named_nodes(document, services, token);
    std::vector<bool> owns(named.nodes.size(), false);
    for (const std::size_t owner : named.owners) {
      throwIfCancelled(token);
      if (owner != detail::NamedNodes::kNoOwner) owns[owner] = true;
    }
    for (std::size_t i = 0; i < named.nodes.size(); ++i)
      declare(named.nameNodes[i], owns[i]);
  } else if (first < cst.size() && past > 0) {
    // A name lies in its node's record, so only the nodes whose record holds a
    // leaf of the window, or the gap it falls in, are asked.
    const NodeId lo = first;
    const NodeId hi = cst.leafBefore(past);
    const OwnedNodes all = parsed.nodes();
    std::vector<const AstNode*> touching;
    auto at = std::ranges::lower_bound(all, lo, {}, &AstNode::cstNodeId);
    for (; at != all.end() && (*at)->cstNodeId <= hi; ++at) {
      throwIfCancelled(token);
      touching.push_back(*at);
    }
    for (const AstNode* p = at != all.end() ? *at : nullptr; p != nullptr;
         p = p->parent) {
      throwIfCancelled(token);
      if (p->cstNodeId < cst.size() && cst.subtreeBegin(p->cstNodeId) <= hi)
        touching.push_back(p);
    }
    for (const AstNode* const node : touching) {
      throwIfCancelled(token);
      if (const auto nameNode =
              services.nameProvider->getNameNode(*node, token, &document);
          nameNode && nameNode.end() > nameNode.begin() &&
          touches(nameNode.begin(), nameNode.end()))
        declare(nameNode,
                owns_a_name(document, *services.nameProvider, *node, token));
    }
  }

  // 2. References, read from the document's table since only the grammar can
  // resolve one. Both walks run: an unresolved name is still coloured. A
  // window asks the table for the names that touch it only.
  if (const DocumentReferences* const refs = parsed.references.get()) {
    const auto reference = [&](TextOffset from, TextOffset to) {
      if (to > from && touches(from, to)) colour(from, to, Category::Variable);
    };
    const auto resolved = [&](TextOffset lo, TextOffset hi, const AstNode&,
                              bool) { reference(lo, hi); };
    const auto unresolved = [&](LinkingErrorKind, TextOffset lo, TextOffset hi,
                                const ReferenceInfo&) { reference(lo, hi); };
    if (whole) {
      refs->visitResolved(refs->handles, token, resolved);
      refs->visitUnresolved(token, unresolved);
    } else {
      refs->visitIn(begin, end, token, resolved, unresolved);
    }
  }

  // 3. Every leaf of the whole tree, not just the entry's range: a comment
  // before the first keyword sits before `entryBegin` but is still text the
  // editor colours.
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
  if (whole) {
    cst.visitLeaves(colourLeaf);
  } else {
    for (NodeId id = first; id < past; id = cst.nextLeaf(id))
      colourLeaf(cst.asLeaf(id));
  }
}

}  // namespace cursiv
