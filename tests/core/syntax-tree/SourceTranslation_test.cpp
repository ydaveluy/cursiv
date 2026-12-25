// A document read through a translator against the same parser reading the
// decoded text: every record, diagnostic and completion is the decoded
// parse's, at the document's offsets.

#include "cursiv/syntax-tree/SourceTranslation.hpp"

#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/parser/TranslationGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/Throws.hpp"
#include "support/UnicodeEscapeTranslator.hpp"
#include "support/World.hpp"
#include "translatelr/generated/Base/Module.hpp"

namespace {

using cursiv::TextOffset;
using cursiv::TextRange;

// C's line splice: a backslash before a line break joins the two lines.
class LineSpliceTranslator final : public cursiv::SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 cursiv::SourceTranslation& out,
                 const cursiv::CancellationToken& /*stop*/) const override {
    for (auto at = source.find("\\\n"); at != std::string_view::npos;
         at = source.find("\\\n", at + 2))
      out.replace(at, at + 2, "");
  }
};

// A sigil that spells a keyword and the blank after it, one piece and two
// tokens; another spells a declaration missing its name, which a repair
// inserts inside the piece.
class ClassSigilTranslator final : public cursiv::SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 cursiv::SourceTranslation& out,
                 const cursiv::CancellationToken& /*stop*/) const override {
    for (auto at = source.find_first_of("$%"); at != std::string_view::npos;
         at = source.find_first_of("$%", at + 1))
      out.replace(at, at + 1, source[at] == '$' ? "class " : "class ;");
  }
};

// A declaration after another may leave out its keyword, which is inserted
// after the semicolon.
class ImpliedKeywordTranslator final : public cursiv::SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 cursiv::SourceTranslation& out,
                 const cursiv::CancellationToken& /*stop*/) const override {
    for (auto at = source.find("; "); at != std::string_view::npos;
         at = source.find("; ", at + 1))
      out.replace(at + 1, at + 1, "class");
  }
};

// A language whose documents are read through its translator.
class TranslatingLanguage {
 public:
  TranslatingLanguage(
      std::unique_ptr<const cursiv::Parser> parser,
      std::unique_ptr<const cursiv::SourceTranslator> translator) {
    _services.parser = std::move(parser);
    _services.sourceTranslator = std::move(translator);
  }
  [[nodiscard]] cursiv::ParseResult parse(
      std::string_view text, const cursiv::CancellationToken& stop) const {
    return cursiv::parseDocumentText(_services, "file:///t", text, stop);
  }
  [[nodiscard]] const cursiv::Parser& parser() const {
    return *_services.parser;
  }
  // The text the translator makes of `text`.
  [[nodiscard]] std::string decoded(std::string_view text) const {
    cursiv::SourceTranslation t(text);
    _services.sourceTranslator->translate("file:///t", text, t,
                                          cursiv::kNoCancel);
    t.finish();
    return std::string(t.text());
  }

 private:
  cursiv::SharedCoreServices _shared;
  cursiv::CoreServices _services{_shared};
};

struct Engine {
  std::unique_ptr<const cursiv::Parser> plain;
  std::unique_ptr<const TranslatingLanguage> unicode;
  std::unique_ptr<const TranslatingLanguage> splices;
  std::unique_ptr<const TranslatingLanguage> sigils;
  std::unique_ptr<const TranslatingLanguage> implied;
};

template <class Make>
Engine engine(Make make) {
  return {make(),
          std::make_unique<TranslatingLanguage>(
              make(), std::make_unique<support::UnicodeEscapeTranslator>()),
          std::make_unique<TranslatingLanguage>(
              make(), std::make_unique<LineSpliceTranslator>()),
          std::make_unique<TranslatingLanguage>(
              make(), std::make_unique<ClassSigilTranslator>()),
          std::make_unique<TranslatingLanguage>(
              make(), std::make_unique<ImpliedKeywordTranslator>())};
}

std::vector<std::string> names(const cursiv::ParseResult& r) {
  std::vector<std::string> out;
  if (const auto* unit = r.valueAs<ttrans::Unit>())
    for (const ttrans::Decl* d : unit->decls) out.emplace_back(d->name);
  return out;
}

bool same(const cursiv::ParseDiagnostic& a, const cursiv::ParseDiagnostic& b) {
  return a.kind == b.kind && a.element == b.element && a.also == b.also &&
         a.begin == b.begin && a.end == b.end && a.message == b.message;
}

// The leaf whose span starts at `begin`, visible or hidden.
TextRange leaf_at(const cursiv::Cst& cst, TextOffset begin) {
  TextRange found{~0u, ~0u};
  cst.visitLeaves([&](const cursiv::CstLeaf& l) {
    if (l.begin == begin && found.begin == ~0u) found = {l.begin, l.end};
  });
  return found;
}

std::vector<cursiv::NextFeature> features(const cursiv::Parser& p,
                                          const cursiv::Cst& cst,
                                          TextOffset at) {
  std::vector<cursiv::NextFeature> out;
  p.nextFeaturesAt(cst, at, at, out, cursiv::kNoCancel);
  return out;
}

// The translated parse is the decoded parse at the document's offsets: same
// records, repairs and AST, and completion answers the decoded text's except
// strictly inside a replaced piece.
cursiv::ParseResult check_against_decoded(
    const Engine& e, const TranslatingLanguage& translating,
    const std::string& text) {
  cursiv::ParseResult r = translating.parse(text, cursiv::kNoCancel);
  const std::string plainText = translating.decoded(text);
  const cursiv::ParseResult p = e.plain->parse(plainText, cursiv::kNoCancel);
  const cursiv::SourceTranslation* t = r.cst().translation();
  CHECK(t != nullptr);
  if (t == nullptr) return r;
  CHECK(t->text() == plainText);
  CHECK(r.cst().text() == text);
  CHECK(names(r) == names(p));
  CHECK(r.accepted == p.accepted && !r.value == !p.value);
  const cursiv::Cst& rc = r.cst();
  const cursiv::Cst& pc = p.cst();
  CHECK(rc.size() == pc.size());
  CHECK(rc.entryRoot() == pc.entryRoot());
  for (cursiv::NodeId id = 0; id < rc.size() && id < pc.size(); ++id) {
    const cursiv::CstNode& a = rc[id];
    const cursiv::CstNode& b = pc[id];
    const TextRange moved = t->original({b.begin, b.end});
    CHECK(a.begin == moved.begin && a.end == moved.end);
    CHECK(rc.spelling(id) == pc.text(id));
    CHECK(a.subtreeSize == b.subtreeSize && a.isHidden() == b.isHidden() &&
          a.isRecovered() == b.isRecovered());
  }
  CHECK(rc.recovered() == pc.recovered());
  const std::size_t errors = t->errors().size();
  CHECK(r.diagnostics.size() == p.diagnostics.size() + errors);
  for (std::size_t i = 0; i < p.diagnostics.size() && i < r.diagnostics.size();
       ++i) {
    cursiv::ParseDiagnostic moved = p.diagnostics[i];
    const TextRange span = t->original({moved.begin, moved.end});
    moved.begin = span.begin;
    moved.end = span.end;
    CHECK(same(r.diagnostics[i], moved));
  }
  for (TextOffset at = 0; at <= text.size(); ++at) {
    const auto inText = t->translated(at);
    const auto got = features(translating.parser(), rc, at);
    if (!inText)
      CHECK(got.empty());
    else
      CHECK(got == features(*e.plain, pc, *inText));
  }
  return r;
}

void a_keyword_spelled_with_an_escape(const Engine& e) {
  const auto r = check_against_decoded(e, *e.unicode, "cl\\u0061ss A;");
  CHECK(r && names(r) == std::vector<std::string>{"A"});
  CHECK(leaf_at(r.cst(), 0).end == 10);
  CHECK(r.diagnostics.empty());
}

void an_escape_ends_a_line_comment(const Engine& e) {
  const auto r = check_against_decoded(e, *e.unicode, "// note\\u000aclass B;");
  CHECK(r && names(r) == std::vector<std::string>{"B"});
  CHECK(leaf_at(r.cst(), 0).end == 7);
  CHECK(leaf_at(r.cst(), 13).end == 18);
}

void an_escape_inside_an_identifier(const Engine& e) {
  const auto r = check_against_decoded(e, *e.unicode,
                                       "class f\\u006fo; class caf\\uu00e9;");
  CHECK(r && names(r) == std::vector<std::string>{"foo", "caf\xc3\xa9"});
  CHECK(leaf_at(r.cst(), 6).end == 14);
  CHECK(leaf_at(r.cst(), 22).end == 32);
}

void a_malformed_escape_is_reported_where_it_stands(const Engine& e) {
  const auto r = check_against_decoded(e, *e.unicode, "class A\\u00zz;");
  CHECK(names(r) == std::vector<std::string>{"Azz"});
  CHECK(r.diagnostics.size() == 1);
  if (r.diagnostics.size() == 1) {
    const auto& d = r.diagnostics.front();
    CHECK(d.kind == cursiv::DiagnosticKind::ConversionError);
    CHECK(d.begin == 7 && d.end == 11 && d.message == "malformed escape");
  }
}

void a_repair_after_an_escape_is_reported_in_the_document(const Engine& e) {
  const std::string text = "class \\u0041\\u0042 class C;";
  const auto r = check_against_decoded(e, *e.unicode, text);
  CHECK(!r.diagnostics.empty());
  for (const auto& d : r.diagnostics) CHECK(d.begin >= 18 && d.end >= 18);
}

void completion_refuses_a_caret_inside_an_escape(const Engine& e) {
  const std::string text = "cl\\u0061ss A; ";
  const auto r = check_against_decoded(e, *e.unicode, text);
  CHECK(!features(e.unicode->parser(), r.cst(), 2).empty());
  CHECK(features(e.unicode->parser(), r.cst(), 3).empty());
  CHECK(!features(e.unicode->parser(), r.cst(), 8).empty());
  CHECK(
      !features(e.unicode->parser(), r.cst(), TextOffset(text.size())).empty());
}

void a_translated_completion_requires_a_document_range(const Engine& e) {
  const auto joined = e.splices->parse("\\\n", cursiv::kNoCancel);
  CHECK(!features(e.splices->parser(), joined.cst(), 0).empty());
  std::vector<cursiv::NextFeature> out;
  e.splices->parser().nextFeaturesAt(joined.cst(), 2, 0, out,
                                     cursiv::kNoCancel);
  CHECK(out.empty());

  const auto expanded = e.sigils->parse("$A;", cursiv::kNoCancel);
  const auto past = static_cast<TextOffset>(cursiv::kMaxDocument);
  CHECK(!expanded.cst().translation()->translated(past));
  CHECK(features(e.sigils->parser(), expanded.cst(), past).empty());
}

// A stopped completion throws wherever the caret stands, inside an escape too.
void a_stopped_completion_throws(const Engine& e) {
  const auto r = e.unicode->parse("cl\\u0061ss A; ", cursiv::kNoCancel);
  cursiv::CancellationTokenSource source;
  source.request_stop();
  for (const TextOffset at : {TextOffset(2), TextOffset(3)}) {
    std::vector<cursiv::NextFeature> out;
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      e.unicode->parser().nextFeaturesAt(r.cst(), at, at, out,
                                         source.get_token());
    }));
  }
}

void a_name_span_maps_back_to_the_document(const Engine& e) {
  cursiv::Document document(cursiv::TextDocument::create(
      "file:///t", "t", 0, "class f\\u006fo; class bar;"));
  document.parseResult =
      e.unicode->parse(document.textDocument().getText(), cursiv::kNoCancel);
  const auto* unit = document.parseResult.valueAs<ttrans::Unit>();
  CHECK(unit != nullptr && unit->decls.size() == 2);
  if (unit == nullptr || unit->decls.size() != 2) return;
  const auto discard = [](cursiv::Diagnostic&&) {};
  const cursiv::ValidationAcceptor accept(discard, document, "t");
  const ttrans::Decl& escaped = *unit->decls[0];
  const TextRange a = accept.spanOfName(escaped.name, escaped);
  CHECK(a.begin == 6 && a.end == 14);
  const ttrans::Decl& plain = *unit->decls[1];
  const TextRange b = accept.spanOfName(plain.name, plain);
  CHECK(b.begin == 22 && b.end == 25);
}

// A keyword is found by the text the parser read: written with an escape, or
// inside a piece that spells several tokens.
void a_keyword_anchor_reads_the_parsed_spelling(const Engine& e) {
  const auto anchor = [](const auto& parser, std::string text) {
    cursiv::Document document(
        cursiv::TextDocument::create("file:///t", "t", 0, std::move(text)));
    document.parseResult =
        parser.parse(document.textDocument().getText(), cursiv::kNoCancel);
    const auto* unit = document.parseResult.valueAs<ttrans::Unit>();
    CHECK(unit != nullptr && unit->decls.size() == 1);
    std::optional<TextRange> found;
    if (unit == nullptr || unit->decls.size() != 1) return found;
    if (const auto keyword = cursiv::findNodeForKeyword(
            *unit->decls[0], "class", 0, &document)) {
      CHECK(keyword.cst->spelling(keyword.id) == "class");
      found = TextRange{keyword.begin(), keyword.end()};
    }
    return found;
  };
  const auto plain = anchor(*e.plain, "class A;");
  CHECK(plain && plain->begin == 0 && plain->end == 5);
  const auto escaped = anchor(*e.unicode, "cl\\u0061ss A;");
  CHECK(escaped && escaped->begin == 0 && escaped->end == 10);
  const auto sigil = anchor(*e.sigils, "$A;");
  CHECK(sigil && sigil->begin == 0 && sigil->end == 1);
}

// A caret behind a token stands in a word when the parsed spelling ends in
// one: an escape that spells `;` is punctuation, one that spells `o` a letter.
void a_word_is_read_in_the_parsed_spelling(const Engine& e) {
  const std::string punctuation = "class A\\u003b";
  const auto p = e.unicode->parse(punctuation, cursiv::kNoCancel);
  CHECK(!cursiv::detail::word_at(p.cst(), TextOffset(punctuation.size())));
  const std::string letter = "class f\\u006f";
  const auto l = e.unicode->parse(letter, cursiv::kNoCancel);
  CHECK(cursiv::detail::word_at(l.cst(), TextOffset(letter.size())));
}

void line_splices_join_tokens_and_comments(const Engine& e) {
  const auto keyword = check_against_decoded(e, *e.splices, "cla\\\nss A;");
  CHECK(keyword && names(keyword) == std::vector<std::string>{"A"});
  CHECK(leaf_at(keyword.cst(), 0).end == 7);
  const auto name = check_against_decoded(e, *e.splices, "class B\\\nC;");
  CHECK(name && names(name) == std::vector<std::string>{"BC"});
  CHECK(leaf_at(name.cst(), 6).end == 10);
  const auto comment =
      check_against_decoded(e, *e.splices, "// x \\\nclass C;\nclass D;");
  CHECK(comment && names(comment) == std::vector<std::string>{"D"});
}

// A piece whose spelling holds several tokens widens each of them to the
// whole piece in the document; completion still reads the spans the engine
// wrote, so it answers as the decoded text does.
void a_piece_spelling_several_tokens_completes_as_decoded(const Engine& e) {
  const std::string text = "$A; $B; ";
  const auto r = check_against_decoded(e, *e.sigils, text);
  CHECK(r && names(r) == std::vector<std::string>{"A", "B"});
  CHECK(leaf_at(r.cst(), 0).end == 1);
  const auto keyword = cursiv::detail::word_at(r.cst(), 0);
  CHECK(keyword && keyword.end == 1 && r.cst().spelling(keyword.id) == "class");
  const auto name = cursiv::detail::word_at(r.cst(), 1);
  CHECK(name && name.begin == 1 && r.cst().spelling(name.id) == "A");
  CHECK(
      !features(e.sigils->parser(), r.cst(), TextOffset(text.size())).empty());
  const auto repaired = check_against_decoded(e, *e.sigils, "% $B; ");
  CHECK(!cursiv::detail::word_at(repaired.cst(), 1));
  CHECK(repaired.diagnostics.size() == 1);
  if (repaired.diagnostics.size() == 1)
    CHECK(repaired.diagnostics[0].begin == 0 &&
          repaired.diagnostics[0].end == 1);
}

// An inserted keyword shares a document offset with the token before it:
// each still spells what the parser read.
void an_inserted_keyword_keeps_the_spans_around_it(const Engine& e) {
  const std::string text = "class A; B; C";
  const auto r = check_against_decoded(e, *e.implied, text);
  CHECK(names(r) == std::vector<std::string>{"A", "B", "C"});
  CHECK(leaf_at(r.cst(), 7).end == 8);
  CHECK(!cursiv::detail::word_at(r.cst(), 8));
  CHECK(
      !features(e.implied->parser(), r.cst(), TextOffset(text.size())).empty());
}

// Untouched text takes the plain parser's path: no translation, and the very
// result the plain parser gives.
void untouched_text_is_parsed_as_it_is(const Engine& e) {
  const std::string text = "class A; // plain\nclass B";
  const auto r = e.unicode->parse(text, cursiv::kNoCancel);
  const auto p = e.plain->parse(text, cursiv::kNoCancel);
  CHECK(r.cst().translation() == nullptr);
  CHECK(names(r) == names(p) && r.accepted == p.accepted);
  CHECK(r.cst().size() == p.cst().size());
  for (cursiv::NodeId id = 0; id < r.cst().size() && id < p.cst().size(); ++id)
    CHECK(std::memcmp(&r.cst()[id], &p.cst()[id], sizeof(cursiv::CstNode)) ==
          0);
  CHECK(r.diagnostics.size() == p.diagnostics.size());
  for (std::size_t i = 0; i < r.diagnostics.size() && i < p.diagnostics.size();
       ++i)
    CHECK(same(r.diagnostics[i], p.diagnostics[i]));
  for (TextOffset at = 0; at <= text.size(); ++at)
    CHECK(features(e.unicode->parser(), r.cst(), at) ==
          features(*e.plain, p.cst(), at));
}

// A cancelled read throws before the translator starts.
void a_cancelled_read_does_not_translate() {
  class RefusingTranslator final : public cursiv::SourceTranslator {
   public:
    void translate(std::string_view /*uri*/, std::string_view /*source*/,
                   cursiv::SourceTranslation& /*out*/,
                   const cursiv::CancellationToken& /*stop*/) const override {
      CHECK(false && "a cancelled parse must not start translation");
    }
  };
  const TranslatingLanguage stopped(ttrans::generated::Base::createParser(),
                                    std::make_unique<RefusingTranslator>());
  cursiv::CancellationTokenSource source;
  source.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)stopped.parse("class A;", source.get_token()); }));
}

// The document factory hands the translator the URI of the document it reads.
void the_translator_reads_the_document_uri() {
  class RecordingTranslator final : public cursiv::SourceTranslator {
   public:
    explicit RecordingTranslator(std::vector<std::string>& uris)
        : _uris(uris) {}
    void translate(std::string_view uri, std::string_view /*source*/,
                   cursiv::SourceTranslation& /*out*/,
                   const cursiv::CancellationToken& /*stop*/) const override {
      _uris.emplace_back(uri);
    }

   private:
    std::vector<std::string>& _uris;
  };
  std::vector<std::string> uris;
  support::World<> world;
  (void)support::add_language<cursiv::CoreServices>(
      world.shared, {"ttrans", {".t"}, {}},
      ttrans::generated::Base::createParser(),
      ttrans::generated::Base::createAstReflection(),
      [&](cursiv::CoreServices& services) {
        services.sourceTranslator = std::make_unique<RecordingTranslator>(uris);
      });
  const cursiv::Document* const document =
      world.built("file:///w/a.t", "class A;");
  CHECK(uris == std::vector<std::string>{document->uri});
}

}  // namespace

int main() {
  const Engine e = engine(&ttrans::generated::Base::createParser);
  a_keyword_spelled_with_an_escape(e);
  an_escape_ends_a_line_comment(e);
  an_escape_inside_an_identifier(e);
  a_malformed_escape_is_reported_where_it_stands(e);
  a_repair_after_an_escape_is_reported_in_the_document(e);
  completion_refuses_a_caret_inside_an_escape(e);
  a_stopped_completion_throws(e);
  a_translated_completion_requires_a_document_range(e);
  a_name_span_maps_back_to_the_document(e);
  a_keyword_anchor_reads_the_parsed_spelling(e);
  a_word_is_read_in_the_parsed_spelling(e);
  line_splices_join_tokens_and_comments(e);
  a_piece_spelling_several_tokens_completes_as_decoded(e);
  an_inserted_keyword_keeps_the_spans_around_it(e);
  untouched_text_is_parsed_as_it_is(e);
  a_cancelled_read_does_not_translate();
  the_translator_reads_the_document_uri();
  return cursiv::test::report("SourceTranslation_test");
}
