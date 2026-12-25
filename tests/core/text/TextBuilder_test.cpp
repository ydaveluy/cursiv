// Text laid out part by part, and traced to the nodes it was written for.
#include "cursiv/text/TextBuilder.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "core/parser/TranslationGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/Throws.hpp"
#include "translatelr/generated/Base/Module.hpp"

using namespace cursiv;

void a_builder_lays_out_its_parts() {
  TextBuilder w;
  w.line("int a = ", 42, ';');
  w.line(std::numeric_limits<long long>::min(), ' ', std::int8_t{-128}, ' ',
         std::uint64_t{18446744073709551615u}, ' ', true, ' ', 1.5);
  {
    const auto in = w.indented();
    w.line("first");
    w.write("second");
    w.write(" go on\nthird \t\r\n\n");
    w.line("fourth   ");
  }
  w.line();
  w.open("if (x) {");
  w.line("y();");
  w.close("}");
  CHECK(w.take() ==
        "int a = 42;\n"
        "-9223372036854775808 -128 18446744073709551615 true 1.5\n"
        "    first\n"
        "    second go on\n"
        "    third\n"
        "\n"
        "    fourth\n"
        "\n"
        "if (x) {\n"
        "    y();\n"
        "}\n");
}

void a_builder_joins_a_list() {
  struct Item {
    std::string_view name;
  };
  const std::string_view names[] = {"a", "b", "c"};
  const Item items[] = {{"x"}, {"y"}};
  TextBuilder w;
  w.line("f(", joined(names, ", "), ");");
  w.line(joined(names, "|", [](std::string_view n) { return n.size(); }));
  w.line(joined(items, ", ", &Item::name));
  w.line(joined(std::span<const std::string_view>{}, ", "));
  CHECK(w.text() == "f(a, b, c);\n1|1|1\nx, y\n\n");
}

void a_builder_stays_within_its_indentation() {
  TextBuilder w({.step = 4, .maxIndent = 6});
  w.open();
  w.open();
  w.line("deep");
  w.close();
  w.line("back");
  w.close();
  CHECK(w.text() == "      deep\n    back\n");
  CHECK(support::throws<std::logic_error>([&] { w.close(); }));
}

void a_builder_hands_over_its_text() {
  TextBuilder w;
  w.write("a ");
  CHECK(w.take() == "a ");
  CHECK(w.text().empty());
  w.open();
  w.line("b");
  CHECK(w.take() == "    b\n");
}

// A part may view the builder's own text, which a part twice its size moves:
// every part, a list's separator too, reads the text the call started from.
void a_builder_writes_its_own_text() {
  TextBuilder empty;
  empty.write("a", empty.text());
  CHECK(empty.text() == "a");
  TextBuilder w;
  const std::string first(100, 'a');
  w.line(first);
  w.line("b");
  w.write(w.text());
  std::string want = first + "\nb\n" + first + "\nb\n";
  CHECK(w.text() == want);
  const std::string grows(2 * w.text().size(), 'c');
  w.line(grows, std::string_view(w.text()).substr(0, 3), w.text()[101]);
  CHECK(w.text() == (want += grows + "aaab\n"));
  w.write("x", w.text());
  CHECK(w.text() == (want += "x" + want));
  const std::string more(2 * w.text().size(), 'd');
  w.line(joined(std::vector<std::string>{more, "e"},
                std::string_view(w.text()).substr(99, 3)));
  CHECK(w.text() == (want += more + "a\nbe\n"));
}

namespace {

// `$` spells `class `.
class ClassSigilTranslator final : public SourceTranslator {
 public:
  void translate(std::string_view /*uri*/, std::string_view source,
                 SourceTranslation& out,
                 const CancellationToken& /*cancelToken*/) const override {
    for (auto at = source.find('$'); at != std::string_view::npos;
         at = source.find('$', at + 1))
      out.replace(at, at + 1, "class ");
  }
};

// The translation test grammar as a language.
struct TraceLanguage {
  SharedCoreServices shared;
  CoreServices services{shared};
  explicit TraceLanguage(
      std::unique_ptr<const SourceTranslator> translator = nullptr) {
    services.parser = ttrans::generated::Base::createParser();
    services.sourceTranslator = std::move(translator);
  }
};

// A document read as a workspace reads it.
struct ParsedUnit {
  Document document;
  ParsedUnit(const CoreServices& language, std::string text)
      : document(TextDocument::create("file:///t.trans", "ttrans", 0,
                                      std::move(text))) {
    document.parseResult = parseDocumentText(
        language, document.uri, document.textDocument().getText(), kNoCancel);
    document.parseResult.value->parent = &document;
  }
  [[nodiscard]] const ttrans::Unit& unit() const {
    return *document.parseResult.valueAs<ttrans::Unit>();
  }
  [[nodiscard]] std::string_view text() const {
    return document.textDocument().getText();
  }
};

// The regions, each before those inside it, with their depth.
using Flat = std::vector<std::pair<std::size_t, const TraceRegion*>>;

void flatten(const std::vector<TraceRegion>& regions, std::size_t depth,
             Flat& out) {
  for (const TraceRegion& r : regions) {
    out.emplace_back(depth, &r);
    flatten(r.children, depth + 1, out);
  }
}

using Pieces =
    std::vector<std::tuple<std::size_t, std::string_view, std::string_view>>;

// Each region as its depth, the generated text it covers and the source text
// it names.
Pieces pieces(const TextTrace& trace, std::string_view text,
              std::string_view source) {
  Flat flat;
  flatten(trace.regions, 0, flat);
  Pieces out;
  for (const auto& [depth, r] : flat)
    out.emplace_back(depth,
                     text.substr(r->targetSpan.begin,
                                 r->targetSpan.end - r->targetSpan.begin),
                     source.substr(r->sourceSpan.begin,
                                   r->sourceSpan.end - r->sourceSpan.begin));
  return out;
}

using Places = std::vector<std::pair<Range, Range>>;

// Each region as its source and generated ranges.
Places places(const TextTrace& trace) {
  Flat flat;
  flatten(trace.regions, 0, flat);
  Places out;
  for (const auto& [depth, r] : flat)
    out.emplace_back(r->sourceRange, r->targetRange);
  return out;
}

}  // namespace

// A region covers what was written for a node, or for a member, with the
// regions written inside it as children.
void a_builder_traces_text_to_its_nodes() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;\nclass Bc;");
  TextTrace trace;
  TextBuilder w(trace);
  for (const ttrans::Decl* const decl : parsed.unit().decls)
    w.traced(*decl, [&] {
      w.open("struct ", traced<&ttrans::Decl::name>(*decl, decl->name), " {");
      w.close("};");
    });
  const std::string text = w.take();
  CHECK(text == "struct A {\n};\nstruct Bc {\n};\n");
  CHECK(trace.sources == std::vector<std::string>{"file:///t.trans"});
  CHECK(pieces(trace, text, parsed.text()) ==
        Pieces{{0, "struct A {\n};", "class A;"},
               {1, "A", "A"},
               {0, "struct Bc {\n};", "class Bc;"},
               {1, "Bc", "Bc"}});
  CHECK(places(trace) == Places{{{{0, 0}, {0, 8}}, {{0, 0}, {1, 2}}},
                                {{{0, 6}, {0, 7}}, {{0, 7}, {0, 8}}},
                                {{{1, 0}, {1, 9}}, {{2, 0}, {3, 2}}},
                                {{{1, 6}, {1, 8}}, {{2, 7}, {2, 9}}}});
}

// A list member is traced to its item at the index, the last one past the
// end. Columns count UTF-16 code units, as a client does.
void a_trace_follows_a_list_member() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;\nclass Bc;");
  const ttrans::Unit& unit = parsed.unit();
  TextTrace trace;
  TextBuilder w(trace);
  w.write("\u00e9 ", traced<&ttrans::Unit::decls>(unit, 'a'), ' ',
          traced<&ttrans::Unit::decls>(unit, "b", 1), ' ',
          traced<&ttrans::Unit::decls>(unit, "c", 9));
  const std::string text = w.take();
  CHECK(pieces(trace, text, parsed.text()) == Pieces{{0, "a", "class A;"},
                                                     {0, "b", "class Bc;"},
                                                     {0, "c", "class Bc;"}});
  CHECK(places(trace) == Places{{{{0, 0}, {0, 8}}, {{0, 2}, {0, 3}}},
                                {{{1, 0}, {1, 9}}, {{0, 4}, {0, 5}}},
                                {{{1, 0}, {1, 9}}, {{0, 6}, {0, 7}}}});
}

// No indentation, blank or line end at a region's edges, and no region for
// what writes nothing visible.
void a_traced_region_holds_what_shows() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;");
  const ttrans::Decl& decl = *parsed.unit().decls.front();
  TextTrace trace;
  TextBuilder w(trace);
  w.open("{");
  w.traced(decl, [&] {
    w.write(" x  \t");
    w.line();
    w.line("y ");
  });
  w.traced(decl, [&] {
    w.write("  ");
    w.line();
  });
  w.traced(decl, [] {});
  w.close("}");
  const std::string text = w.take();
  CHECK(text == "{\n     x\n    y\n\n}\n");
  CHECK(pieces(trace, text, parsed.text()) ==
        Pieces{{0, "x\n    y", "class A;"}});
}

// Taking the text ends the open regions, and the trace gets nothing more.
// Neither a node no document holds nor a member never written adds one.
void a_trace_ends_with_its_text() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;");
  const ParsedUnit empty(language.services, "");
  const ParseResult loose =
      language.services.parser->parse("class B;", kNoCancel);
  const ttrans::Decl& alone = *loose.valueAs<ttrans::Unit>()->decls.front();
  TextTrace trace;
  TextBuilder w(trace);
  std::string text;
  w.traced(parsed.unit(), [&] {
    w.write("u", traced<&ttrans::Unit::decls>(empty.unit(), traced(alone, 7)));
    text = w.take();
    w.write(traced(parsed.unit(), "w"));
  });
  CHECK(text == "u7");
  CHECK(pieces(trace, text, parsed.text()) == Pieces{{0, "u7", "class A;"}});
  CHECK(w.take() == "w");
  CHECK(trace.regions.size() == 1);
  TextBuilder untraced;
  untraced.traced(parsed.unit(),
                  [&] { untraced.write(traced(parsed.unit(), "x")); });
  CHECK(untraced.take() == "x");
}

// Through a translator, the ranges are the document's.
void a_trace_names_the_document_text() {
  const TraceLanguage language(std::make_unique<ClassSigilTranslator>());
  const ParsedUnit parsed(language.services, "$A;");
  const ttrans::Decl& decl = *parsed.unit().decls.front();
  TextTrace trace;
  TextBuilder w(trace);
  w.write(traced(decl, traced<&ttrans::Decl::name>(decl, decl.name)));
  const std::string text = w.take();
  CHECK(pieces(trace, text, parsed.text()) ==
        Pieces{{0, "A", "$A;"}, {1, "A", "A"}});
  CHECK(places(trace) == Places{{{{0, 0}, {0, 3}}, {{0, 0}, {0, 1}}},
                                {{{0, 1}, {0, 2}}, {{0, 0}, {0, 1}}}});
}

// A traced part can not be written with a view of the builder's text.
void a_traced_part_is_not_written_with_the_text() {
  const TraceLanguage language;
  const ParsedUnit parsed(language.services, "class A;");
  TextBuilder w;
  w.write("ab");
  CHECK(support::throws<std::logic_error>([&] {
    w.write(std::string_view(w.text()), traced(parsed.unit(), "c"));
  }));
  CHECK(w.text() == "ab");
}

int main() {
  a_builder_lays_out_its_parts();
  a_builder_joins_a_list();
  a_builder_hands_over_its_text();
  a_builder_writes_its_own_text();
  a_builder_stays_within_its_indentation();
  a_builder_traces_text_to_its_nodes();
  a_trace_follows_a_list_member();
  a_traced_region_holds_what_shows();
  a_trace_ends_with_its_text();
  a_trace_names_the_document_text();
  a_traced_part_is_not_written_with_the_text();
  return test::report("TextBuilder_test");
}
