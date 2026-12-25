#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/DecodedSemanticTokens.hpp"
#include "cursiv/ExpectedFoldings.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "duallr/generated/D2/Module.hpp"
#include "support/Editor.hpp"
#include "support/SessionClient.hpp"
#include "support/Throws.hpp"
#include "support/UnicodeEscapeTranslator.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

// Semantic tokens are off by default: this language turns them on.
struct World : support::LspWorkspace {
  World()
      : WorkspaceWorld([](cursiv::LspServices& language) {
          language.semanticTokenProvider =
              std::make_unique<const cursiv::GrammarSemanticTokenProvider>(
                  language);
        }) {}
};

// One token, absolute: what the client reconstructs from the deltas.
struct Decoded {
  std::uint32_t line = 0;
  std::uint32_t start = 0;
  std::uint32_t length = 0;
  std::uint32_t type = 0;
  std::uint32_t modifiers = 0;
  bool operator==(const Decoded&) const = default;
};

// Neither ending before the range nor starting after it.
[[nodiscard]] bool touches(const Decoded& token, const cursiv::Range& range) {
  const bool before = token.line < range.start.line ||
                      (token.line == range.start.line &&
                       token.start + token.length <= range.start.character);
  const bool after =
      token.line > range.end.line ||
      (token.line == range.end.line && token.start >= range.end.character);
  return !before && !after;
}

[[nodiscard]] std::vector<Decoded> decode(const lsp::SemanticTokens& tokens) {
  std::vector<Decoded> out;
  std::uint32_t line = 0;
  std::uint32_t start = 0;
  for (std::size_t at = 0; at + 4 < tokens.data.size(); at += 5) {
    const std::uint32_t deltaLine = tokens.data[at];
    const std::uint32_t deltaStart = tokens.data[at + 1];
    line += deltaLine;
    start = deltaLine == 0 ? start + deltaStart : deltaStart;
    out.push_back({line, start, tokens.data[at + 2], tokens.data[at + 3],
                   tokens.data[at + 4]});
  }
  return out;
}

[[nodiscard]] bool carries(const std::vector<ct::DecodedSemanticToken>& tokens,
                           std::string_view type) {
  for (const ct::DecodedSemanticToken& token : tokens)
    if (token.tokenType == type) return true;
  return false;
}

[[nodiscard]] lsp::SemanticTokensParams whole(
    const cursiv::Document& document) {
  lsp::SemanticTokensParams params;
  params.textDocument.uri = document.uri;
  return params;
}

[[nodiscard]] lsp::SemanticTokensRangeParams cut(
    const cursiv::Document& document, const cursiv::Range& range) {
  lsp::SemanticTokensRangeParams params;
  params.textDocument.uri = document.uri;
  params.range = range;
  return params;
}

// The index of `name` in the protocol's legend, which the grammar provider
// uses.
[[nodiscard]] std::uint32_t row(std::string_view name) {
  return static_cast<std::uint32_t>(
      std::ranges::find(lsp::SemanticTokenTypes::kValues, name) -
      lsp::SemanticTokenTypes::kValues.begin());
}

// The checks below number its lines from 0.
constexpr std::string_view kModel =
    "/* a comment */\n"
    "datatype String\n"
    "entity Person {\n"
    "  name : String\n"
    "}\n";

// A keyword is told by the spelling the parser read: written with an escape,
// it is still a keyword.
void an_escaped_keyword_is_a_keyword() {
  struct Translated : support::LspWorkspace {
    Translated()
        : WorkspaceWorld([](cursiv::LspServices& language) {
            language.semanticTokenProvider =
                std::make_unique<const cursiv::GrammarSemanticTokenProvider>(
                    language);
            language.sourceTranslator =
                std::make_unique<support::UnicodeEscapeTranslator>();
          }) {}
  };
  const Translated world;
  const ct::DecodedSemanticTokensWithRanges coloured =
      ct::highlightHelper(*world.ws, {.text = "<|\\u0064atatype|> String\n"});
  ct::expectSemanticToken(coloured, {.rangeIndex = 0, .tokenType = "keyword"});
}

// A keyword a data rule reads alone is still a keyword.
void a_keyword_alone_in_a_data_rule_is_a_keyword(
    std::unique_ptr<cursiv::Parser> parser,
    std::unique_ptr<cursiv::AstReflection> reflection) {
  support::World<cursiv::SharedLspServices> world;
  const cursiv::LspServices* const language =
      &support::add_language<cursiv::LspServices>(
          world.shared, {"dual", {".dual"}, {}}, std::move(parser),
          std::move(reflection), [](cursiv::LspServices& services) {
            services.semanticTokenProvider =
                std::make_unique<const cursiv::GrammarSemanticTokenProvider>(
                    services);
          });
  const ct::DecodedSemanticTokensWithRanges coloured =
      ct::highlightHelper(*language, {.text = "tone <|high|>"});
  ct::expectSemanticToken(coloured, {.rangeIndex = 0, .tokenType = "keyword"});
}

void every_expected_category_is_coloured() {
  const World world;
  // Each marked span is one category: the comment, a declaration that can own
  // no other, one that can, its feature, and a reference.
  const ct::DecodedSemanticTokensWithRanges coloured =
      ct::highlightHelper(*world.ws, {.text = "<|/* a comment */|>\n"
                                              "datatype <|String|>\n"
                                              "entity <|Person|> {\n"
                                              "  <|name|> : <|String|>\n"
                                              "}\n"});
  CHECK(!coloured.tokens.empty());

  const std::string_view expected[] = {"comment", "property", "type",
                                       "property", "variable"};
  std::size_t marked = 0;
  for (const std::string_view type : expected)
    ct::expectSemanticToken(
        coloured, {.rangeIndex = marked++, .tokenType = std::string(type)});

  // `datatype`/`entity` are words the grammar reserved; `{`/`:` are not.
  CHECK(carries(coloured.tokens, "keyword"));
  CHECK(carries(coloured.tokens, "operator"));
}

// The encoding cannot place a token before the previous one, so tokens come
// in source order and never overlap: a byte coloured twice gets either colour.
void the_tokens_are_ordered_and_never_overlap() {
  const World world;
  const cursiv::Document* const document =
      world.built("file:///w/a.ws", std::string(kModel));
  const lsp::SemanticTokens raw =
      world.ws->semanticTokenProvider->semanticHighlight(
          *document, whole(*document), cursiv::kNoCancel);
  // Five integers per token, exactly.
  CHECK(raw.data.size() % 5 == 0);

  const std::vector<Decoded> tokens = decode(raw);
  for (std::size_t at = 1; at < tokens.size(); ++at) {
    const Decoded& previous = tokens[at - 1];
    const Decoded& current = tokens[at];
    const bool ordered = current.line > previous.line ||
                         (current.line == previous.line &&
                          current.start >= previous.start + previous.length);
    CHECK(ordered);
  }
  // The grammar's colours claim no modifier.
  for (const Decoded& token : tokens) CHECK(token.modifiers == 0);
}

// Every type index must be inside the legend sent to the client. By default
// the legend is the protocol's, with `full`, `delta` and `range`.
void every_index_names_a_row_of_the_legend() {
  const World world;
  const cursiv::Document* const document =
      world.built("file:///w/a.ws", std::string(kModel));
  const cursiv::SemanticTokenProvider& provider =
      *world.ws->semanticTokenProvider;
  const std::vector<Decoded> tokens = decode(provider.semanticHighlight(
      *document, whole(*document), cursiv::kNoCancel));
  const lsp::SemanticTokensOptions options = provider.semanticTokensOptions();
  CHECK(std::ranges::equal(options.legend.tokenTypes,
                           lsp::SemanticTokenTypes::kValues));
  CHECK(std::ranges::equal(options.legend.tokenModifiers,
                           lsp::SemanticTokenModifiers::kValues));
  for (const Decoded& token : tokens)
    CHECK(token.type < options.legend.tokenTypes.size());
  const auto* const full =
      options.full.has_value()
          ? std::get_if<lsp::SemanticTokensFullDelta>(&*options.full)
          : nullptr;
  CHECK(full != nullptr && full->delta.value_or(false));
  CHECK(options.range.has_value());
}

// The colour of a declaration follows its class: it does not change with the
// first member typed.
void an_empty_declaration_has_the_colour_of_a_full_one() {
  const World world;
  const std::string marked =
      "entity <|Empty|> { }\n"
      "package <|p.q|> { }\n"
      "entity <|Full|> { <|x|> : Empty }\n";
  const ct::DecodedSemanticTokensWithRanges coloured =
      ct::highlightHelper(*world.ws, {.text = marked});
  std::size_t at = 0;
  for (const std::string_view type : {"type", "type", "type", "property"})
    ct::expectSemanticToken(
        coloured, {.rangeIndex = at++, .tokenType = std::string(type)});
  const cursiv::Document* const document =
      world.built("file:///w/empty.ws", "entity Empty { }\npackage p.q { }\n");
  CHECK(decode(world.ws->semanticTokenProvider->semanticHighlightRange(
            *document, cut(*document, {{0, 7}, {0, 12}}), cursiv::kNoCancel)) ==
        std::vector<Decoded>{{0, 7, 5, row("type")}});
}

// A range answers the tokens that touch it, nothing beyond: the full answer
// cut to the range, for whole lines, a cut word, or everything.
void a_range_is_the_full_answer_cut_to_it() {
  const World world;
  cursiv::Document* const document =
      world.built("file:///w/a.ws", std::string(kModel));
  const std::vector<Decoded> full =
      decode(world.ws->semanticTokenProvider->semanticHighlight(
          *document, whole(*document), cursiv::kNoCancel));
  const cursiv::Range ranges[] = {
      {{2, 0}, {4, 0}},
      {{3, 3}, {3, 5}},
      {{2, 0}, {2, 9}},
      {{0, 0}, {5, 0}},
  };
  for (const cursiv::Range& range : ranges) {
    std::vector<Decoded> expected;
    for (const Decoded& token : full)
      if (touches(token, range)) expected.push_back(token);
    CHECK(!expected.empty());
    const std::vector<Decoded> part =
        decode(world.ws->semanticTokenProvider->semanticHighlightRange(
            *document, cut(*document, range), cursiv::kNoCancel));
    CHECK(part == expected);
  }
  // The word alone, cut through: coloured whole.
  const std::vector<Decoded> word =
      decode(world.ws->semanticTokenProvider->semanticHighlightRange(
          *document, cut(*document, ranges[1]), cursiv::kNoCancel));
  CHECK(word.size() == 1 && word.front().line == 3 && word.front().start == 2 &&
        word.front().length == 4);
}

// A document of several slices is coloured as each of its parts is alone, and
// a comment longer than a slice keeps every line.
void a_large_document_is_coloured_whole() {
  constexpr std::size_t kParts = 1000;
  constexpr std::uint32_t kPartLines = 5;
  constexpr std::uint32_t kCommentLines = 9000;
  std::string text;
  for (std::size_t i = 0; i < kParts; ++i) text += kModel;
  text += "/*\n";
  for (std::uint32_t i = 2; i < kCommentLines; ++i) text += " line\n";
  text += "*/\n";
  text += kModel;
  const World world;
  const auto colours = [&](std::string_view uri, std::string source) {
    const auto* document = world.built(uri, std::move(source));
    return decode(world.ws->semanticTokenProvider->semanticHighlight(
        *document, whole(*document), cursiv::kNoCancel));
  };
  const auto part = colours("file:///w/part.ws", std::string(kModel));
  std::vector<Decoded> expected;
  const auto shifted = [&](std::uint32_t line) {
    for (Decoded token : part) {
      token.line += line;
      expected.push_back(token);
    }
  };
  for (std::uint32_t i = 0; i < kParts; ++i) shifted(i * kPartLines);
  const auto comment = static_cast<std::uint32_t>(kParts) * kPartLines;
  for (std::uint32_t i = 0; i < kCommentLines; ++i)
    expected.push_back({comment + i, 0,
                        i == 0 || i + 1 == kCommentLines ? 2U : 5U,
                        row("comment")});
  shifted(comment + kCommentLines);
  CHECK(colours("file:///w/large.ws", std::move(text)) == expected);
}

// Columns count UTF-16 units even after non-ASCII comments. Newline spelling
// does not affect the answer, and a multiline comment omits its empty line.
void unicode_and_multiline_tokens_keep_their_positions() {
  const auto comment = row("comment");
  const auto keyword = row("keyword");
  const auto property = row("property");
  const auto owner = row("type");
  const auto op = row("operator");
  const auto variable = row("variable");
  const std::vector<Decoded> expected = {
      {0, 0, 10, comment},  {0, 11, 8, keyword}, {0, 20, 6, property},
      {1, 0, 8, comment},   {3, 0, 14, comment}, {3, 15, 6, keyword},
      {3, 22, 6, owner},    {3, 29, 1, op},      {4, 2, 7, comment},
      {4, 10, 4, property}, {4, 15, 1, op},      {4, 17, 6, variable},
      {5, 0, 1, op},
  };
  for (const std::string eol : {"\n", "\r\n", "\r"}) {
    const World world;
    const auto* document =
        world.built("file:///w/unicode.ws",
                    "/* é 😀 */ datatype String" + eol + "/* début" + eol +
                        eol + "  中文 😀 fin */ entity Person {" + eol +
                        "  /* é */ name : String" + eol + "}" + eol);
    const auto full = decode(world.ws->semanticTokenProvider->semanticHighlight(
        *document, whole(*document), cursiv::kNoCancel));
    CHECK(full == expected);
    const cursiv::Range ranges[] = {
        {{0, 4}, {0, 6}}, {{1, 1}, {3, 4}}, {{4, 11}, {4, 12}}};
    const std::vector<Decoded> cuts[] = {
        {expected[0]}, {expected[3], expected[4]}, {expected[9]}};
    for (std::size_t i = 0; i < std::size(ranges); ++i)
      CHECK(decode(world.ws->semanticTokenProvider->semanticHighlightRange(
                *document, cut(*document, ranges[i]), cursiv::kNoCancel)) ==
            cuts[i]);
  }
}

// A language's own legend: the grammar's colours keep the types it names, at
// its indices, and drop the rest; a derived provider marks each declaration.
struct OwnLegend final : cursiv::GrammarSemanticTokenProvider {
  using GrammarSemanticTokenProvider::GrammarSemanticTokenProvider;

  static constexpr std::array<std::string_view, 4> kTypes = {
      "keyword", "property", "type", "label"};
  static constexpr std::array<std::string_view, 2> kModifiers = {"readonly",
                                                                 "declaration"};

  [[nodiscard]] std::span<const std::string_view> tokenTypes() const override {
    return kTypes;
  }
  [[nodiscard]] std::span<const std::string_view> tokenModifiers()
      const override {
    return kModifiers;
  }

 protected:
  void computeHighlighting(
      const cursiv::Document& document, cursiv::TextOffset begin,
      cursiv::TextOffset end, cursiv::SemanticTokenAcceptor accept,
      const cursiv::CancellationToken& token) const override {
    const std::uint32_t declaration = tokenModifier("declaration");
    const std::optional<std::uint32_t> keyword = tokenType("keyword");
    GrammarSemanticTokenProvider::computeHighlighting(
        document, begin, end,
        [&](cursiv::SemanticToken coloured) {
          if (coloured.type != keyword) coloured.modifiers |= declaration;
          accept(coloured);
        },
        token);
  }
};

void a_language_declares_its_own_types_and_modifiers() {
  const World world;
  const OwnLegend provider(*world.ws);
  const lsp::SemanticTokensOptions options = provider.semanticTokensOptions();
  CHECK(std::ranges::equal(options.legend.tokenTypes, OwnLegend::kTypes));
  CHECK(
      std::ranges::equal(options.legend.tokenModifiers, OwnLegend::kModifiers));
  CHECK(provider.tokenType("label") == 3u);
  CHECK(!provider.tokenType("comment").has_value());
  CHECK(provider.tokenModifier("declaration") == 2u);
  CHECK(provider.tokenModifier("static") == 0u);

  // The protocol's integers stop below 2^31: the 31st modifier has the last
  // bit, and one more has none.
  struct LongLegend final : cursiv::GrammarSemanticTokenProvider {
    using GrammarSemanticTokenProvider::GrammarSemanticTokenProvider;
    std::array<std::string, 32> names;
    std::array<std::string_view, 32> views;
    [[nodiscard]] std::span<const std::string_view> tokenModifiers()
        const override {
      return views;
    }
  };
  LongLegend longer(*world.ws);
  for (std::size_t i = 0; i != longer.names.size(); ++i) {
    longer.names[i] = "m" + std::to_string(i);
    longer.views[i] = longer.names[i];
  }
  CHECK(longer.tokenModifier("m30") == std::uint32_t{1} << 30);
  CHECK(longer.tokenModifier("m31") == 0u);

  const cursiv::Document* const document =
      world.built("file:///w/a.ws", std::string(kModel));
  // No comment, operator or reference: the legend does not name them.
  const std::vector<Decoded> expected = {
      {1, 0, 8, 0, 0}, {1, 9, 6, 1, 2}, {2, 0, 6, 0, 0},
      {2, 7, 6, 2, 2}, {3, 2, 4, 1, 2},
  };
  CHECK(decode(provider.semanticHighlight(*document, whole(*document),
                                          cursiv::kNoCancel)) == expected);
}

lsp::InitializeParams delta_client() {
  lsp::InitializeParams params;
  auto& tokens =
      params.capabilities.textDocument.emplace().semanticTokens.emplace();
  tokens.requests.full =
      lsp::ClientSemanticTokensRequestFullDelta{.delta = true};
  return params;
}

// `data` with `edits` applied, as the client applies them.
[[nodiscard]] std::vector<std::uint32_t> applied(
    std::vector<std::uint32_t> data, const lsp::SemanticTokensDelta& delta) {
  for (auto it = delta.edits.rbegin(); it != delta.edits.rend(); ++it) {
    const auto at = data.begin() + it->start;
    data.erase(at, at + it->deleteCount);
    if (it->data.has_value())
      data.insert(data.begin() + it->start, it->data->begin(), it->data->end());
  }
  return data;
}

// A full answer has a result id, and a delta from it sends only the edits. A
// delta from an id not kept gets a full answer; a range answer has no id.
void a_delta_sends_only_what_changed() {
  constexpr std::string_view kA = "file:///w/a.ws";
  World world;
  auto& server = *world.shared.languageServer;
  support::SessionClient client(world.shared);
  (void)client.initialize(delta_client());
  const auto delta = [&](const lsp::SemanticTokensDeltaParams& params) {
    return client.ask<lsp::SemanticTokensDeltaRequest>(params).value();
  };
  support::open(server, kA, "workspace", kModel);

  lsp::SemanticTokensParams full;
  full.textDocument.uri = std::string(kA);
  const lsp::SemanticTokens first =
      client.ask<lsp::SemanticTokensRequest>(full).value();
  CHECK(first.resultId.has_value() && !first.data.empty());
  if (!first.resultId.has_value()) return;

  lsp::SemanticTokensDeltaParams since;
  since.textDocument = full.textDocument;
  since.previousResultId = *first.resultId;
  const auto same = delta(since);
  const auto* const unchanged = std::get_if<lsp::SemanticTokensDelta>(&same);
  CHECK(unchanged != nullptr && unchanged->edits.empty() &&
        unchanged->resultId.has_value() &&
        unchanged->resultId != first.resultId);
  if (unchanged == nullptr || !unchanged->resultId.has_value()) return;

  // One more feature, in the middle of the document.
  support::change(server, kA, 2,
                  "/* a comment */\n"
                  "datatype String\n"
                  "entity Person {\n"
                  "  name : String\n"
                  "  nick : String\n"
                  "}\n");
  since.previousResultId = *unchanged->resultId;
  const auto moved = delta(since);
  const auto* const edited = std::get_if<lsp::SemanticTokensDelta>(&moved);
  CHECK(edited != nullptr && edited->edits.size() == 1);
  if (edited == nullptr || edited->edits.empty()) return;
  const std::vector<std::uint32_t> now =
      client.ask<lsp::SemanticTokensRequest>(full).value().data;
  CHECK(applied(first.data, *edited) == now);
  CHECK(edited->edits.front().data.has_value() &&
        edited->edits.front().data->size() < now.size());

  // An answer older than the last one is not kept.
  const auto stale = delta(since);
  const auto* const replaced = std::get_if<lsp::SemanticTokens>(&stale);
  CHECK(replaced != nullptr && replaced->data == now &&
        replaced->resultId.has_value());
  if (replaced == nullptr || !replaced->resultId.has_value()) return;

  lsp::SemanticTokensRangeParams range;
  range.textDocument = full.textDocument;
  range.range = {{0, 0}, {2, 0}};
  CHECK(!client.ask<lsp::SemanticTokensRangeRequest>(range)
             .value()
             .resultId.has_value());

  // Reopening immediately at the same URI needs a new full answer.
  lsp::DidCloseTextDocumentParams closing;
  closing.textDocument.uri = full.textDocument.uri;
  server.didClose(closing);
  support::open(server, kA, "workspace", kModel);
  since.previousResultId = *replaced->resultId;
  const auto reopened = delta(since);
  CHECK(std::holds_alternative<lsp::SemanticTokens>(reopened));

  // A document no tab holds keeps no answer: once opened, it is coloured
  // whole again.
  constexpr std::string_view kC = "file:///w/c.ws";
  const cursiv::Document* const closed = world.built(kC, std::string(kModel));
  lsp::SemanticTokensParams unopened;
  unopened.textDocument.uri = std::string(kC);
  const lsp::SemanticTokens kept =
      world.ws->semanticTokenProvider->semanticHighlight(*closed, unopened,
                                                         cursiv::kNoCancel);
  CHECK(!closed->isOpen && kept.resultId.has_value());
  if (!kept.resultId.has_value()) return;
  support::open(server, kC, "workspace", kModel);
  since.textDocument = unopened.textDocument;
  since.previousResultId = *kept.resultId;
  CHECK(std::holds_alternative<lsp::SemanticTokens>(delta(since)));
}

// A cancelled full or delta request leaves the client's previous result valid.
void a_cancelled_answer_keeps_the_last_base() {
  struct Cancels final : cursiv::GrammarSemanticTokenProvider {
    using GrammarSemanticTokenProvider::GrammarSemanticTokenProvider;
    mutable cursiv::CancellationTokenSource* cancel = nullptr;

   protected:
    void computeHighlighting(
        const cursiv::Document& document, cursiv::TextOffset begin,
        cursiv::TextOffset end, cursiv::SemanticTokenAcceptor accept,
        const cursiv::CancellationToken& token) const override {
      GrammarSemanticTokenProvider::computeHighlighting(document, begin, end,
                                                        accept, token);
      if (cancel) cancel->request_stop();
    }
  };
  const Cancels* provider = nullptr;
  support::LspWorkspace world([&](cursiv::LspServices& language) {
    auto held = std::make_unique<const Cancels>(language);
    provider = held.get();
    language.semanticTokenProvider = std::move(held);
  });
  constexpr std::string_view kA = "file:///w/a.ws";
  (void)world.shared.languageServer->initialize(delta_client());
  support::open(*world.shared.languageServer, kA, "workspace", kModel);
  const cursiv::Document& document = *world.shared.documents->getDocument(kA);
  const lsp::SemanticTokensParams full = whole(document);
  const lsp::SemanticTokens first =
      provider->semanticHighlight(document, full, cursiv::kNoCancel);
  CHECK(first.resultId.has_value() && !first.data.empty());
  if (!first.resultId.has_value()) return;
  lsp::SemanticTokensDeltaParams since;
  since.textDocument = full.textDocument;
  since.previousResultId = *first.resultId;

  for (const bool requestDelta : {false, true}) {
    cursiv::CancellationTokenSource source;
    provider->cancel = &source;
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      if (requestDelta)
        (void)provider->semanticHighlightDelta(document, since,
                                               source.get_token());
      else
        (void)provider->semanticHighlight(document, full, source.get_token());
    }));
    provider->cancel = nullptr;
    const auto next =
        provider->semanticHighlightDelta(document, since, cursiv::kNoCancel);
    const auto* const delta = std::get_if<lsp::SemanticTokensDelta>(&next);
    CHECK(delta != nullptr && delta->edits.empty() &&
          delta->resultId.has_value());
    if (delta == nullptr || !delta->resultId.has_value()) return;
    since.previousResultId = *delta->resultId;
  }
}

// The slices of a document do not outgrow the threads: each one may visit the
// whole block it is in.
void a_long_document_is_cut_in_few_slices() {
  struct Counts final : cursiv::AbstractSemanticTokenProvider {
    mutable int asked = 0;
    void computeHighlighting(const cursiv::Document&, cursiv::TextOffset,
                             cursiv::TextOffset, cursiv::SemanticTokenAcceptor,
                             const cursiv::CancellationToken&) const override {
      ++asked;
    }
  };
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  const auto* document = world.built(
      "file:///w/a.ws", "/*" + std::string(1 << 20, ' ') + "*/ datatype A\n");
  const Counts provider;
  (void)provider.semanticHighlight(*document, whole(*document),
                                   cursiv::kNoCancel);
  CHECK(provider.asked == 4);
}

// A language may interleave declarations, references and leaves. The
// longest span wins, with equal spans resolved in acceptance order.
void merging_sorted_runs_preserves_priority() {
  struct Colours final : cursiv::AbstractSemanticTokenProvider {
    void computeHighlighting(const cursiv::Document&, cursiv::TextOffset,
                             cursiv::TextOffset,
                             cursiv::SemanticTokenAcceptor accept,
                             const cursiv::CancellationToken&) const override {
      accept({9, 10, 1});
      accept({2, 4, 2});
      accept({9, 10, 3});
      accept({0, 1, 4});
      accept({2, 6, 5});
      accept({3, 5, 6});
      accept({9, 10, 7});
    }
  };
  const World world;
  const auto* document = world.built("file:///w/a.ws", "datatype A\n");
  const auto tokens = Colours{}.semanticHighlight(*document, whole(*document),
                                                  cursiv::kNoCancel);
  const std::vector<Decoded> expected = {
      {0, 0, 1, 4}, {0, 2, 4, 5}, {0, 9, 1, 1}};
  CHECK(decode(tokens) == expected);
}

// A document that never parsed is answered with an empty array, which the
// client reads as "no colouring" -- never with an error.
void a_document_with_no_tree_is_coloured_with_nothing() {
  const World world;
  cursiv::Document* const document = world.built("file:///w/empty.ws", "");
  const lsp::SemanticTokens tokens =
      world.ws->semanticTokenProvider->semanticHighlight(
          *document, whole(*document), cursiv::kNoCancel);
  CHECK(tokens.data.empty());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  every_expected_category_is_coloured();
  an_escaped_keyword_is_a_keyword();
  a_keyword_alone_in_a_data_rule_is_a_keyword(
      tdual::generated::D2::createParser(),
      tdual::generated::D2::createAstReflection());
  the_tokens_are_ordered_and_never_overlap();
  every_index_names_a_row_of_the_legend();
  an_empty_declaration_has_the_colour_of_a_full_one();
  a_range_is_the_full_answer_cut_to_it();
  a_large_document_is_coloured_whole();
  unicode_and_multiline_tokens_keep_their_positions();
  a_language_declares_its_own_types_and_modifiers();
  a_delta_sends_only_what_changed();
  a_cancelled_answer_keeps_the_last_base();
  a_long_document_is_cut_in_few_slices();
  merging_sorted_runs_preserves_priority();
  a_document_with_no_tree_is_coloured_with_nothing();
  return cursiv::test::report("GrammarSemanticTokenProvider_test");
}
