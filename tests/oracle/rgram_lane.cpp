#include "oracle/rgram_lane.hpp"

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#ifdef SIGALRM
#include <unistd.h>
#endif

#include "cursiv/CstInvariants.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "oracle/RgramCfg.hpp"
#include "oracle/RgramGrammar.hpp"
#include "support/AstText.hpp"

namespace cursiv {
namespace {

// A parse gets this long before the test calls it a hang.
constexpr unsigned kWatchSeconds = 10;

// The alarm spans both parser calls and their comparison.
char gHang[512];
[[maybe_unused]] std::size_t gHangLen = 0;
enum Phase { Reading, FullElection, Comparing };
volatile std::sig_atomic_t gPhase = Reading;

// Without alarms, as on Windows, the test's timeout is what stops a hang.
#ifdef SIGALRM
extern "C" void rgram_hang(int) {
  constexpr std::string_view phases[] = {
      "default parser: ", "full election: ", "comparison: "};
  const auto phase = phases[gPhase];
  (void)!::write(2, phase.data(), phase.size());
  (void)!::write(2, gHang, gHangLen);
  ::_exit(3);
}

void watch(unsigned seconds) { ::alarm(seconds); }
#else
void watch(unsigned) {}
#endif

std::string shown(std::string_view text) {
  std::string out;
  for (const char c : text) {
    if (c == '\n')
      out += "\\n";
    else
      out += c;
  }
  return out;
}

constexpr const char* kKinds[] = {"inserted",   "deleted",    "replaced",
                                  "incomplete", "conversion", "bounded"};

std::string told(const ParseResult& r) {
  std::string out;
  for (const ParseDiagnostic& d : r.diagnostics) {
    const auto k = static_cast<unsigned>(d.kind);
    out += std::string(k < std::size(kKinds) ? kKinds[k] : "?") + " " +
           std::to_string(d.begin) + ".." + std::to_string(d.end) + "; ";
  }
  return out;
}

std::string bare(std::string_view tree) {
  std::string out;
  for (const char c : tree)
    if (c != ' ') out += c;
  return out;
}

// The nodes of a reading's tree, then their spans; nothing without a tree.
std::string tree_of(const AstReflection& reflection, const ParseResult& r) {
  std::string out;
  if (r.value == nullptr) return out;
  support::ast_of(reflection, *r.value, out);
  support::spans_of(reflection, r.cst(), *r.value, out);
  return out;
}

bool same_parse(const AstReflection& reflection, const ParseResult& a,
                const ParseResult& b) {
  const Cst& x = a.cst();
  const Cst& y = b.cst();
  if (a.accepted != b.accepted || x.entryRoot() != y.entryRoot() ||
      x.size() != y.size())
    return false;
  for (NodeId i = 0; i < x.size(); ++i)
    if (x[i].begin != y[i].begin || x[i].end != y[i].end ||
        x[i].subtreeSize != y[i].subtreeSize || x[i].engine() != y[i].engine())
      return false;
  const auto fields = [](const ParseDiagnostic& d) {
    return std::tie(d.kind, d.mixedIndent, d.element, d.also, d.begin, d.end,
                    d.message);
  };
  return std::ranges::equal(a.diagnostics, b.diagnostics, {}, fields, fields) &&
         tree_of(reflection, a) == tree_of(reflection, b);
}

}  // namespace

int rgram_lane(const RgramGrammar& g, const Parser& parser,
               const AstReflection& reflection, unsigned documents,
               std::span<const std::string_view> texts,
               const Parser* election) {
  unsigned bad = 0, inLanguage = 0, unjudged = 0, trees = 0;
  // The oracle's own contract.
  const auto answers = [&](const RgramGrammar& rules, const char* spelled,
                           const std::string& text, bool wanted) {
    if (RgramCfg(rules).read(text, false).accepted == wanted) return;
    std::printf("rgram oracle: %s on \"%s\" answers wrongly\n", spelled,
                shown(text).c_str());
    ++bad;
  };
  const auto tok = [](char t) {
    return RgramExpr{.kind = RgramKind::tok, .tok = t};
  };
  // Inside a region, a blank before the end is no end.
  RgramGrammar end;
  end.rules.push_back(
      {.kind = RgramKind::skip,
       .children = {{.children = {tok('a'), {.kind = RgramKind::cond}}}}});
  RgramExpr conditions;
  conditions.children = {
      tok('a'),
      {.kind = RgramKind::cond, .cond = RgramCond::notNone},
      {.kind = RgramKind::cond, .tok = 'b', .cond = RgramCond::andTok}};
  RgramGrammar boundary;
  boundary.rules.push_back(
      {.children = {{.kind = RgramKind::skip, .children = {conditions}},
                    tok('b')}});
  for (const std::string gap : {"", " ", "\n"}) {
    answers(end, "tight(a + eof)", "a" + gap, gap.empty());
    answers(boundary, "tight(a + !gap::none + &b) + b", "a" + gap + "b",
            !gap.empty());
  }
  // The longest word is read, a keyword before a pattern; a condition asks the
  // whole word, and a commit ends on the word read.
  RgramGrammar words;
  words.words['a'] = {.kind = RgramWord::Kind::keyword, .chars = "ab"};
  words.words['b'] = {.kind = RgramWord::Kind::run, .chars = "ab"};
  words.words['d'] = {.chars = "abc"};
  words.rules.push_back(
      {.kind = RgramKind::alt,
       .children = {
           {.children = {tok('a'), tok('c')}},
           {.children = {tok('b'), tok('d')}},
           {.children = {tok('c'),
                         {.kind = RgramKind::cond,
                          .tok = 'a',
                          .cond = RgramCond::notTok},
                         tok('b')}},
           {.children = {tok('d'),
                         {.kind = RgramKind::many,
                          .committed = true,
                          .children = {{.children = {tok('b'), tok('c')}}}},
                         tok('a')}}}});
  for (const auto& [text, wanted] : {std::pair{"ab c", true},
                                     {"ba abc", true},
                                     {"ab abc", false},
                                     {"abc abc", false},
                                     {"c ba", true},
                                     {"c aba", true},
                                     {"c ab", false},
                                     {"abc ab", true},
                                     {"abc ba c ab", true},
                                     {"abc ba", false}})
    answers(words, "a + c | b + d | c + !a + b | d + many(commit(b, c)) + a",
            text, wanted);
  const std::string name = g.name();
  const RgramCfg cfg(g);
  auto docs = cfg.documents(std::uint64_t{g.seed} * 7919u + 1u, documents);
  docs.insert(docs.end(), texts.begin(), texts.end());
#ifdef SIGALRM
  std::signal(SIGALRM, rgram_hang);
#endif
  for (std::size_t i = 0; i < docs.size(); ++i) {
    const std::string& text = docs[i];
    const RgramVerdict o = cfg.read(text, g.features.ast);
    inLanguage += o.accepted ? 1 : 0;
    unjudged += o.derived && !o.accepted ? 1 : 0;
    trees += o.tree.empty() ? 0 : 1;
    const int len =
        std::snprintf(gHang, sizeof gHang,
                      "rgram %s: document %zu did not finish in %u s: \"%s\"\n",
                      name.c_str(), i, kWatchSeconds, shown(text).c_str());
    gHangLen = len < 0 ? 0 : std::min<std::size_t>(len, sizeof gHang - 1);
    gPhase = Reading;
    watch(kWatchSeconds);
    const ParseResult r = parser.parse(text, cursiv::kNoCancel);
    if (election) {
      gPhase = FullElection;
      const ParseResult full = election->parse(text, cursiv::kNoCancel);
      gPhase = Comparing;
      if (!same_parse(reflection, r, full)) {
        ++bad;
        std::printf(
            "rgram %s: document %zu \"%s\": prediction and full election "
            "disagree\n",
            name.c_str(), i, shown(text).c_str());
      }
    }
    watch(0);
    const auto cst = fuzzer::detail::CstInvariants{}.run(r.cst(), text);
    if (!cst.ok) {
      ++bad;
      std::printf("rgram %s: document %zu: CST record %u: %s\n", name.c_str(),
                  i, cst.at, cst.why.c_str());
    }
    const bool clean = r.accepted && r.diagnostics.empty();
    if (clean ? !o.derived || r.value == nullptr : o.accepted) {
      ++bad;
      std::printf(
          "rgram %s: document %zu \"%s\": the parser %s it (%s), "
          "the grammar %s it\n",
          name.c_str(), i, shown(text).c_str(), clean ? "reads" : "repairs",
          told(r).c_str(), o.derived ? "derives" : "does not derive");
      continue;
    }
    if (!clean || o.tree.empty()) continue;
    std::string got;
    support::ast_of(reflection, *r.value, got);
    if (bare(got) == bare(o.tree)) continue;
    ++bad;
    std::printf(
        "rgram %s: document %zu \"%s\": the parser builds\n  %s\n"
        "the grammar's one tree is\n  %s\n",
        name.c_str(), i, shown(text).c_str(), got.c_str(), o.tree.c_str());
  }
  std::printf(
      "rgram %s (%.*s): %zu documents, %u in the language, %u with one "
      "tree, %u not judged, %u disagreements\n",
      name.c_str(), static_cast<int>(g.family.size()), g.family.data(),
      docs.size(), inLanguage, trees, unjudged, bad);
  if (bad != 0) return 1;
  // Agreement on nothing proves nothing: with no disagreement, every tree the
  // oracle found was compared.
  if (inLanguage == 0 || (g.features.ast && trees == 0)) {
    std::printf("rgram %s: nothing judged, %s\n", name.c_str(),
                inLanguage == 0 ? "no document is in the language"
                                : "no document has one tree");
    return kRgramUnjudged;
  }
  return 0;
}

}  // namespace cursiv
