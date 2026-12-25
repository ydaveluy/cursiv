#include <cstddef>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "characterslr/generated/Lr/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/ClassRanges.hpp"
#include "engine/CharactersGrammar.hpp"
#include "support/Checks.hpp"

namespace characters_cases {

// A class spelling names the scalars it spells: a range, an escaped dash, a
// numeric escape and a bare dash after a range.
namespace {

bool spells(std::string_view spec, char32_t scalar) {
  const auto ranges = cursiv::detail::ClassRanges::of(spec);
  return cursiv::unicode::within(ranges.r.data(), ranges.r.size(), scalar);
}

std::size_t spelled(std::string_view spec) {
  std::size_t count = 0;
  for (const auto& range : cursiv::detail::ClassRanges::of(spec).r)
    count += range.hi - range.lo + 1;
  return count;
}

void class_spellings() {
  CHECK(spells("a-z", 'm') && !spells("a-z", 'M'));
  CHECK(spells("a-zA-Z_", '_'));
  CHECK(spells(R"(a-z\-x)", 'a') && spells(R"(a-z\-x)", 'z') &&
        spells(R"(a-z\-x)", '-') && spells(R"(a-z\-x)", 'x'));
  CHECK(!spells(R"(a-z\-x)", '0') && !spells(R"(a-z\-x)", 'A') &&
        !spells(R"(a-z\-x)", '.'));
  CHECK(spelled(R"(a-z\-x)") == 27);
  // A bare `-` between two atoms is a range operator, even right after a
  // range: `a-z--x` is a..z joined with -..x.
  CHECK(spelled("a-z--x") == 78);
  CHECK(spells("a-z--x", '.') && spells("a-z--x", 'A'));
  // `\xNN` spells one scalar, so NUL is expressible.
  CHECK(spells(R"(\x00)", 0x00) && spelled(R"(\x00)") == 1);
  CHECK(spells(R"(\x00-\x1f)", 0x00) && spells(R"(\x00-\x1f)", 0x1f) &&
        !spells(R"(\x00-\x1f)", 0x20) && spelled(R"(\x00-\x1f)") == 32);
  CHECK(spells(R"(\\)", '\\') && spelled(R"(\\)") == 1);
}

// A class reads one character -- a well-formed scalar whole, or the byte where
// none starts.

std::string read(const cursiv::Parser& parser, std::string_view text) {
  const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<tchars::ast::Doc>();
  if (!clean(r) || doc == nullptr) return "<refused>";
  std::string out;
  for (const tchars::ast::Item* const item : doc->items) {
    if (!out.empty()) out += '|';
    out += item->text;
  }
  return out;
}

void check(const cursiv::Parser& parser, std::string_view text,
           std::string_view expected) {
  same_text(text, read(parser, text), expected);
}

void whole_scalars(const cursiv::Parser& p) {
  for (const std::string scalar : {"a", "é", "€", "𝒳"})
    check(p, "one:" + scalar, scalar);
  check(p, "two:é", "<refused>");
  check(p, "two:ab", "ab");
  check(p, "two:éa", "éa");
}

void quotes(const cursiv::Parser& p) {
  for (const std::string tag : {"qa:", "qn:"}) {
    check(p, tag + "'é'", "'é'");
    check(p, tag + "'e\xCC\x81'", "<refused>");
    check(p, tag + "'a'", "'a'");
  }
  check(p, "qn:'''", "<refused>");
}

void an_invalid_byte_stands_alone(const cursiv::Parser& p) {
  for (const std::string tag : {"sn:", "sa:"}) {
    for (const std::string invalid :
         {"\xFF", "\xC3", "\xE2\x82", "\xE2", "\xF0\x9F\x98", "\x80",
          "\xED\xA0\x80", "\xC0\x80"}) {
      const std::string text = "\"a" + invalid + "\"";
      check(p, tag + text, text);
    }
    check(p, tag + "\"é\"", "\"é\"");
  }
  check(p, "paren:\xC3(", "\xC3(");
  check(p, "paren:é(", "é(");
  check(p, "chars:\xC3(", "\xC3|(");
  check(p, "chars:\xE2\x82\"", "\xE2|\x82|\"");
  check(p, "chars:€\"", "€|\"");
  check(p, "chars:😀", "😀");
  check(p, "chars:\xF0\x9F\x98", "\xF0|\x9F|\x98");
  check(p, "chars:\xED\xA0\x80", "\xED|\xA0|\x80");
  check(p, "chars:\xC0\x80", "\xC0|\x80");
  check(p, "chars:\xF4\x90\x80\x80", "\xF4|\x90|\x80|\x80");
}

void a_byte_is_one_byte(const cursiv::Parser& p) {
  check(p, "bytes:é", "\xC3|\xA9");
  check(p, "bytes:a\xFF", "a|\xFF");
  check(p, std::string("rb:a\xC3") + "b", "");
  check(p, std::string("rb:a\xFF") + "b", "");
  check(p, "rb:ab", "<refused>");
  check(p, "rc1:x", "");
  check(p, "rc2:é", "<refused>");
  check(p, "rc3:é", "");
  check(p, "rc4:}", "");
  check(p, "rc5:\xE9", "");
  check(p, "rc6:\xE9", "");
  check(p, "rt1:x", "x");
  check(p, "rt1:é", "<refused>");
  check(p, "rt1:\xE9", "\xE9");
  check(p, "rt3:é", "é");
  check(p, "rt3:\xE9", "\xE9");
}

void classes(const cursiv::Parser& p) {
  check(p, "twice:aaa", "aaa");
  check(p, "twice:é", "<refused>");
  check(p, "twice:\xE9", "<refused>");
  check(p, "whole:aé\xFF 9", "aé\xFF 9");
  check(p, "acc:aé", "aé");
  check(p, "acc:É", "<refused>");
  check(p, "nw:é", "é");
  check(p, "strict:é", "é");
  check(p, "strict:\xE9", "<refused>");
  check(p, "strict:\xFF", "<refused>");
  for (const std::string digits : {"42", "٣٤", "๑"})
    check(p, "digits:" + digits, digits);
  check(p, "digits:a", "<refused>");
}

// A caret behind a token writes in it when the token's last unit is a whole
// word scalar: a stray continuation byte or a cut sequence ends no word.
void a_caret_word_ends_in_a_whole_scalar(const cursiv::Parser& p) {
  for (const auto& [body, word] : {std::pair<std::string_view, bool>{"a", true},
                                   {"é", true},
                                   {"9", true},
                                   {"_", true},
                                   {"a;", false},
                                   {"a\x80", false},
                                   {"é\x80", false},
                                   {"a\x80\x80\x80\x80", false},
                                   {"a\xC3", false},
                                   {"a\xE2\x82", false}}) {
    const std::string text = "whole:" + std::string(body);
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    check(p, text, body);
    const bool ends_word{cursiv::detail::word_at(
        r.cst(), static_cast<cursiv::TextOffset>(text.size()))};
    if (ends_word != word) show_text("other word at the end", text);
    CHECK(ends_word == word);
  }
}

void the_scalar_and_the_byte(const cursiv::Parser& p) {
  const auto row = [&](const std::string& tag, bool onAcute, bool onLone) {
    check(p, tag + "é", onAcute ? "é" : "<refused>");
    check(p, tag + "\xE9", onLone ? "\xE9" : "<refused>");
  };
  row("cre:", true, false);
  row("crx:", true, false);
  row("ne:", false, true);
  row("one:", true, true);
  row("l:", true, false);
  row("nl:", false, true);
  row("a:", false, false);
  row("na:", true, true);
  row("nna:", false, false);
  row("either:", true, true);
  check(p, "either:a", "a");
  row("nd:", true, true);
  row("nnd:", false, false);
  check(p, "nl:1", "1");
  check(p, "l:a", "a");
  check(p, "nl:a", "<refused>");
}

// A keyword's boundary refuses a word scalar the terminal goes on to read.
void keyword_boundary_before_a_scalar(const cursiv::Parser& p) {
  for (const auto& [text, want] : {
           std::pair<std::string_view, std::string_view>{"kwe:if€", "if€"},
           {"kwe:ifé", "<refused>"},
           {"kwr:rem", "rem"},
           {"kwr:rem x", "rem x"},
           {"kwr:rem€x", "rem€x"},
           {"kwr:rem\xC3", "rem\xC3"},
           {"kwr:remé", "<refused>"},
           {"kwr:remx", "<refused>"},
           {"kwl:b", "b"},
           {"kwl:éb", "éb"},
           {"kwl:bé", "<refused>"},
           {"kwl:éé", "éé"},
           {"kwg:if€", "if€"},
           {"kwg:ifé", "<refused>"},
       })
    check(p, text, want);
}

void a_word_boundary_reads_a_character(const cursiv::Parser& p) {
  check(p, "kw:if", "if");
  check(p, "kw:ifé", "<refused>");
  check(p, "kw:if_", "<refused>");
  check(p, "kw:if(", "<refused>");
  check(p, "kwt:if(", "if|(");
  check(p, "kwt:if\xFF", "if|\xFF");
  check(p, "kwt:if\xC3", "if|\xC3");
  check(p, "kwt:if\xC3(", "if|\xC3|(");
  check(p, "kwt:if\xE2\x82", "if|\xE2|\x82");
  check(p, "kwt:ifé", "<refused>");
  check(p, "kwt:if日", "<refused>");
  check(p, "kwt:if€", "if|€");
  check(p, "kwt:if$", "<refused>");
  check(p, "where:où", "où");
  check(p, "where:où€", "où|€");
  check(p, "where:oùx", "<refused>");
  check(p, "where:oùé", "<refused>");
  keyword_boundary_before_a_scalar(p);
}

// The characters of a text, by the rule: a well-formed scalar, else a byte.
std::size_t scalar_width(std::string_view s) {
  const auto b = [&](std::size_t k) {
    return k < s.size() ? static_cast<unsigned char>(s[k]) : 0u;
  };
  const auto cont = [&](std::size_t k, unsigned lo, unsigned hi) {
    return b(k) >= lo && b(k) <= hi;
  };
  const unsigned lead = b(0);
  if (lead < 0x80) return 1;
  if (lead >= 0xC2 && lead <= 0xDF) return cont(1, 0x80, 0xBF) ? 2 : 0;
  if (lead >= 0xE0 && lead <= 0xEF) {
    const unsigned lo = lead == 0xE0 ? 0xA0 : 0x80;
    const unsigned hi = lead == 0xED ? 0x9F : 0xBF;
    return cont(1, lo, hi) && cont(2, 0x80, 0xBF) ? 3 : 0;
  }
  if (lead >= 0xF0 && lead <= 0xF4) {
    const unsigned lo = lead == 0xF0 ? 0x90 : 0x80;
    const unsigned hi = lead == 0xF4 ? 0x8F : 0xBF;
    return cont(1, lo, hi) && cont(2, 0x80, 0xBF) && cont(3, 0x80, 0xBF) ? 4
                                                                         : 0;
  }
  return 0;
}

std::vector<std::string> characters(std::string_view s) {
  std::vector<std::string> out;
  for (std::size_t i = 0; i < s.size();) {
    const std::size_t n = scalar_width(s.substr(i));
    out.emplace_back(s.substr(i, n == 0 ? 1 : n));
    i += n == 0 ? 1 : n;
  }
  return out;
}

std::string joined(const std::vector<std::string>& parts) {
  std::string out;
  for (const std::string& part : parts) {
    if (!out.empty()) out += '|';
    out += part;
  }
  return out;
}

// A loop over every character but one ends before that character, whole: a
// run never stops between the bytes of a scalar.
void a_run_ends_at_a_character(const cursiv::Parser& p, std::string_view text) {
  const std::vector<std::string> chars = characters(text);
  for (const auto& [tag, stop] :
       {std::pair<std::string, std::string_view>{"rna:", "a"}, {"rne:", "é"}}) {
    std::size_t k = 0;
    while (k < chars.size() && chars[k] != stop) ++k;
    std::string want;
    for (std::size_t i = 0; i < chars.size(); ++i)
      want += (i < k ? "" : "|") + chars[i];
    check(p, tag + std::string(text), k == 0 ? "<refused>" : want);
  }
}

// Every text over the bytes that make and break scalars reads as the rule
// reads it, one character at a time, whatever surrounds it.
void any_text(const cursiv::Parser& p) {
  const unsigned char alphabet[] = {'a',  'b',  '"',  ' ',  0x80, 0x8F, 0x90,
                                    0x9F, 0xA0, 0xBF, 0xC0, 0xC1, 0xA9, 0xC2,
                                    0xC3, 0xDF, 0xE0, 0xE1, 0xED, 0xEF, 0xF0,
                                    0xF1, 0xF4, 0xF5, 0xFF};
  std::mt19937 gen(20261021);
  for (unsigned round = 0; round < 1500; ++round) {
    std::string text;
    const unsigned size = 1 + gen() % 7;
    for (unsigned i = 0; i < size; ++i)
      text += static_cast<char>(alphabet[gen() % std::size(alphabet)]);
    const std::vector<std::string> chars = characters(text);
    a_run_ends_at_a_character(p, text);
    check(p, "chars:" + text, joined(chars));
    check(p, "two:" + text, chars.size() == 2 ? text : "<refused>");
    bool hasA = false, invalid = false;
    for (const std::string& c : chars) {
      hasA = hasA || c == "a";
      invalid = invalid ||
                (c.size() == 1 && static_cast<unsigned char>(c[0]) >= 0x80);
    }
    check(p, "ncs:" + text, hasA ? "<refused>" : joined(chars));
    check(p, "strict:" + text, invalid ? "<refused>" : text);
    std::string quoted = "\"";
    for (const char c : text)
      if (c != '"') quoted += c;
    quoted += '"';
    check(p, "sn:" + quoted, quoted);
    check(p, "sa:" + quoted, quoted);
  }
}

// The gap between `a` and `b`, by the condition that asks it.
void gaps(const cursiv::Parser& p) {
  const struct {
    std::string condition;
    std::vector<std::string> met, refused;
  } cases[] = {
      {"lines", {"\r\n\n", "\r\r\n"}, {"\r\n"}},
      {"unless", {"02", "0"}, {"01"}},
      {"ahead", {"01"}, {"02"}},
      {"hasword", {"0", " 0!"}, {"0$", "0é"}},
      {"isword", {"0"}, {"0!"}},
      {"hn", {" ", "é\xE9", "\xA9", "é ", "\xE2\x82"}, {"", "é"}},
      // An invalid byte is a character of its own, told by the byte after it: a
      // gap holds it, and is it only where nothing follows it.
      {"isn", {"\xE9", " ", "\xC2"}, {"é", "  ", "\xC2 ", "\xE2\x82"}},
      {"hlead", {"\xC2 "}, {}},
      // A pattern that holds a character is read from that character, whatever
      // a shorter one spells inside it.
      {"hinner", {"é", "\xA9"}, {" "}},
      {"hbyte", {" "}, {""}},
      {"isbb", {"é", "  "}, {" "}},
      {"isaa", {"  ", "é ", "\xE9 ", "é\xA9", "\xE2\x82"}, {"é", "€"}},
  };
  for (const auto& [condition, met, refused] : cases) {
    const std::string before = "gaps:" + condition + " a";
    for (const std::string& gap : met) read_clean(p, before + gap + "b");
    for (const std::string& gap : refused) rejects(p, before + gap + "b");
  }
}

// A choice made inside a bracket that mutes line ends reads the gap after it as
// it is, though the same choice was made before a gap of blanks.
void a_muted_line_end_is_told_from_a_blank(const cursiv::Parser& p) {
  check(p, "muted:(xa) y (xa) y (xa)\ny (xa) y", "x|x||x");
}

// The complement of a class past ASCII, looked at: the next character is one
// the class leaves in, or the text ends.
void a_lookahead_on_a_complement(const cursiv::Parser& p) {
  check(p, "xa:x", "x");
  check(p, "xa:xé", "x|é");
  check(p, "xa:xe", "<refused>");
  check(p, "xa:x\xE9", "<refused>");
  check(p, "xa:x\xC3", "<refused>");
  check(p, "xo:xe", "x|e");
  check(p, "xo:x\xE9", "x|\xE9");
  check(p, "xo:x\xC3", "x|\xC3");
  check(p, "xo:xé", "<refused>");
  check(p, "xo:x", "<refused>");
  check(p, "xu:x", "x");
  check(p, "xu:xé", "x|é");
  check(p, "xu:xA", "x|A");
  check(p, "xu:xΛ", "x|Λ");
  check(p, "xu:xa", "<refused>");
  check(p, "xu:xλ", "<refused>");
  check(p, "xu:x\xE9", "<refused>");
  check(p, "xg:x", "x");
  check(p, "xg:xé", "x|é");
  check(p, "xg:xe", "<refused>");
  check(p, "xg:x\xE9", "<refused>");
  check(p, "rn1:é", "é");
  check(p, "rn1:e", "<refused>");
  check(p, "rn1:\xE9", "<refused>");
  check(p, "rn2:e", "e");
  check(p, "rn2:\xE9", "\xE9");
  check(p, "rn2:é", "<refused>");
  check(p, "rn2:", "<refused>");
  check(p, "first:é", "é");
  check(p, "first:e", "<refused>");
  check(p, "first:\xE9", "<refused>");
  check(p, "first:", "<refused>");
}

// A run closes at a character boundary, and a mark names whole characters.
void a_run_and_a_mark_read_characters(const cursiv::Parser& p) {
  check(p, "thr:<a\xA9", "<a\xA9");
  check(p, "thr:<é\xA9", "<é\xA9");
  check(p, "thr:<é", "<refused>");
  check(p, "thr:<\xE2\x82\xA9", "<refused>");
  check(p, "here:<<ab\nx\nab", "<<ab\nx\nab");
  check(p, "here:<<ab\nx\nax", "<refused>");
  check(p, "here:<<é\nbody\né", "<<é\nbody\né");
  check(p, "here:<<\xFF\nb\n\xFF", "<<\xFF\nb\n\xFF");
  check(p, "here:<<\xC3\nb\né", "<refused>");
  check(p, "run:<éé>x<éé>", "<éé>x<éé>");
  check(p, "run:<éé>x<é>", "<refused>");
}

}  // namespace

void run(const cursiv::Parser& p) {
  class_spellings();
  whole_scalars(p);
  quotes(p);
  an_invalid_byte_stands_alone(p);
  a_byte_is_one_byte(p);
  classes(p);
  a_caret_word_ends_in_a_whole_scalar(p);
  the_scalar_and_the_byte(p);
  a_word_boundary_reads_a_character(p);
  a_run_and_a_mark_read_characters(p);
  a_lookahead_on_a_complement(p);
  any_text(p);
  gaps(p);
  a_muted_line_end_is_told_from_a_blank(p);
}

}  // namespace characters_cases

namespace repeated_unicode_cases {

namespace {

// The text behind the prefix is the token.
void reads(const cursiv::Parser& parser, std::string_view source) {
  const std::string input = "unicode:" + std::string(source);
  const auto result = read_clean(parser, input);
  const auto* node = result.valueAs<trepeatedunicode::Node>();
  same_text(source, node != nullptr ? node->text : "<no node>",
            source.substr(source.find(':') + 1));
}

void refuses(const cursiv::Parser& parser, std::string_view source) {
  rejects(parser, "unicode:" + std::string(source));
}

}  // namespace

void run(const cursiv::Parser& parser) {
  for (const std::string letter : {"a", "é", "日", "𝒳"}) {
    reads(parser, "scalar:" + letter);
    reads(parser, "word:" + letter + "_42");
    reads(parser, "alias:@" + letter + "_42");
    reads(parser, "guard:" + letter);
    reads(parser, "capture:==" + letter + ":==");
    refuses(parser, "guard:" + letter + "x");
    refuses(parser, "capture:==" + letter + ":=");
  }
  // A combining mark continues an identifier but cannot start one.
  reads(parser, "word:e\xCC\x81té");
  refuses(parser, "scalar:\xCC\x81");
  refuses(parser, std::string("word:\xCC\x81") + "e");
  reads(parser, "complement:!");
  reads(parser, "complement:🦀");
  refuses(parser, "complement:日");
  refuses(parser, "complement:7");
  refuses(parser, "scalar:7");
  refuses(parser, "scalar:🦀");
  for (const std::string blank :
       {"\t", "\f", "\xc2\x85", "\xc2\xa0", "\xe1\x9a\x80",
        "\xe2\x80\x80\xe2\x80\x8a", "\xe2\x80\xa8\xe2\x80\xa9", "\xe3\x80\x80",
        "\xe2\x81\x9f\xe2\x80\xaf"})
    reads(parser, "space:" + blank);
  for (const std::string other : {"\x1c", "\xe2\x80\x8b", "\xe1\xa0\x8e",
                                  "\xef\xbb\xbf", "\xe2\x81\xa0", "x", "\xc2"})
    refuses(parser, "space:" + other);
  // A byte that starts no scalar is no letter, and a character of the
  // complement: one at a time.
  for (const std::string broken :
       {"\xc3", "\xe6\x97", "\xf0\x9f\xa6", "\x80"}) {
    refuses(parser, "scalar:" + broken);
    refuses(parser, "word:" + broken);
  }
  reads(parser, "complement:\xc3");
  reads(parser, "complement:\x80");
  refuses(parser, "complement:\xe6\x97");
  refuses(parser, "complement:\xf0\x9f\xa6");
}

}  // namespace repeated_unicode_cases

namespace unicode_lexical_cases {
// A class lexes exactly the scalars it names, in well-formed UTF-8, and a
// complement also the bytes that start no scalar.

namespace {

// Reads a document as its items, `<if>` and `<où>` for the two keywords.
void check(const cursiv::Parser& parser, std::string_view text,
           std::string_view expected) {
  const std::string source = "lex:" + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<tunicode::ast::Doc>();
  std::string got;
  if (!clean(r) || doc == nullptr) {
    got = "<refused>";
  } else {
    for (const auto* const item : doc->items) {
      if (item != doc->items.front()) got += '|';
      got += item->cond    ? "<if>"
             : item->where ? "<où>"
                           : std::string(item->name);
    }
  }
  same_text(source, got, expected);
}

// A guard of code points reads the scalar behind the match, at every encoding
// length.
void a_guard_reads_the_scalar_behind_the_match(const cursiv::Parser& p) {
  check(p, "dot 1.", "1.");
  check(p, "dot 1.2", "1.2");
  check(p, "dot 1. x", "1.|x");
  check(p, "dot 1.x", "1|.|x");
  check(p, "dot 1.é", "1|.|é");
  check(p, "dot 1.日", "1|.|日");
  check(p, "dot 1.𝒳", "1|.|𝒳");
  check(p, "dot 1..2", "1|..|2");
  // `_` starts a name in the grammar but is no XID_Start: the guard says so.
  check(p, "dot 1._", "1.|_");
  check(p, "dot #1", "#|1");
  check(p, "dot #_", "#_");
  check(p, "dot # é", "#|é");
  check(p, "dot #x", "<refused>");
  check(p, "dot #é", "<refused>");
  check(p, "dot #日", "<refused>");
  check(p, "dot #𝒳", "<refused>");
  check(p, "dot # 𝒳", "#|𝒳");
}

// Refused by its class, the first terminal leaves the spelling to the second
// where that one's class allows it, at every encoding length.
void a_refused_keyword_leaves_the_spelling_to_the_next(
    const cursiv::Parser& p) {
  check(p, "cased a", "<if>");
  check(p, "cased a B", "<if>|B");
  check(p, "cased aB", "<où>|B");
  check(p, "cased aÀ", "<où>|À");
  check(p, "cased aΣ", "<où>|Σ");
  check(p, "cased a𝐀", "<où>|𝐀");
  check(p, "cased aé", "<if>|é");
}

void a_boundary_stands_inside_a_token_or_ends_it(const cursiv::Parser& p) {
  // The token goes on past `¬`, never past a scalar the class holds.
  check(p, "inside if¬ if¬", "if¬|if¬");
  check(p, "inside ifé", "<refused>");
  check(p, "inside if", "<refused>");
  // Joined by a byte class, it is still the class past ASCII.
  check(p, "trailing if¬ if", "if|¬|if");
  check(p, "trailing if €", "if|€");
  check(p, "trailing if!", "<refused>");
  check(p, "trailing ifé", "<refused>");
}

void two_guards_of_one_word_each_say_where_it_stands(const cursiv::Parser& p) {
  // Two reservations: the name comes back where both refuse the keyword.
  check(p, "intersect ifé", "if");
  check(p, "intersect ifé abé", "if|ab");
  check(p, "intersect if é", "<refused>");
  // The keyword stands before `€`, the name before `·`; where both stand, the
  // first arm wins.
  check(p, "rawlead if€", "<if>|€");
  check(p, "rawlead if·", "if|·");
  check(p, "rawlead if!", "if|!");
}

// `\xNN` spells one scalar, in a class of ASCII or beside a letter past it.
void an_escape_spells_one_scalar(const cursiv::Parser& p) {
  check(p, "escape b:ABC u:CAB", "b:ABC|u:CAB");
  check(p, "escape u:AéB", "u:AéB");
  for (const char* text : {"escape u:x41", "escape u:5", "escape u:w",
                           "escape u:x", "escape b:x41"})
    check(p, text, "<refused>");
}

}  // namespace

void run(const cursiv::Parser& p) {
  a_guard_reads_the_scalar_behind_the_match(p);
  a_refused_keyword_leaves_the_spelling_to_the_next(p);
  a_boundary_stands_inside_a_token_or_ends_it(p);
  two_guards_of_one_word_each_say_where_it_stands(p);
  an_escape_spells_one_scalar(p);
}

}  // namespace unicode_lexical_cases

int main() {
  const auto parser = tchars::generated::Lr::createParser();
  characters_cases::run(*parser);
  repeated_unicode_cases::run(*parser);
  unicode_lexical_cases::run(*parser);
  return cursiv::test::report("Characters_integration_test");
}
