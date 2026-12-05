// The lane: one grammar, N documents written by the declarative walk, each
// read clean by the parser into the AST its directives state. Engine-free.
#pragma once

#include <bit>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>

#include "cursiv/AstCompare.hpp"
#include "cursiv/AstUnwritten.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/CstInvariants.hpp"
#include "cursiv/CursivActions.hpp"
#include "cursiv/CursivLexicon.hpp"
#include "cursiv/DeclaredModel.hpp"
#include "cursiv/GrammarCost.hpp"
#include "cursiv/GrammarDerivation.hpp"
#include "cursiv/GrammarGenerator.hpp"
#include "cursiv/SeededSource.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"

namespace cursiv::fuzzer::detail {

// One instance per compiled grammar, for the whole program.
template <class G>
inline const CursivLexicon<G> kLexicon{kDeclaredModel<G>};
template <class G>
inline const CursivActions<G> kActions{};

// A document may hold any byte a character range admits, so a report shows it
// escaped rather than letting a control byte cut the line.
inline std::string shown(std::string_view text) {
  constexpr char hex[] = "0123456789abcdef";
  std::string out;
  for (const unsigned char c : text) {
    if (c == '\\') out += "\\\\";
    else if (c >= 0x20 && c < 0x7f) out += static_cast<char>(c);
    else {
      out += "\\x";
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

struct Lane {
  std::uint64_t docs = 0, complete = 0, refused = 0, repaired = 0;
  std::uint64_t bytes = 0;
  std::uint64_t capHits = 0, unrendered = 0;
  // The oracle: the tree the grammar builds against the tree the engine built.
  // `reread` counts those built from a reading preferred over the one written.
  std::uint64_t judged = 0, reread = 0, treeGaps = 0;
  // A tree the walk did not model is this harness's limit; a tree the engine
  // did not build is a broken contract. Never the same skip.
  std::uint64_t unmodelled = 0, nullTrees = 0;
  // The tape, checked against what any postorder tree must hold.
  std::uint64_t tapes = 0, tapeGaps = 0;
  unsigned styles = 0;
  // What no check reaches, by name: a member the walk could not write and
  // a member no reader reads. Neither is ever counted as an agreement.
  std::map<std::string, unsigned> unwritten;
  std::map<std::string, unsigned> blind;
};

// Writes document `index` from the decisions of `src` and weighs what the
// parser makes of it. False where the parser broke a contract; `lane` counts,
// and prints the first of each kind.
inline bool judge(const char* lang, unsigned index, const GrammarGenerator& gen,
                  DecisionSource& src, const cursiv::Parser& parser,
                  const cursiv::AstReflection& reflection, Lane& lane) {
  // Owns the walk's own tree and the bytes its values view; it dies with the
  // document that was judged on it.
  WalkTree arena;
  const GrammarDerivation d = gen.generate(src, arena);

  ++lane.docs;
  lane.capHits += d.capHits;
  lane.unrendered += d.unrendered;
  if (!d.complete) return true;
  ++lane.complete;
  lane.bytes += d.text.size();
  lane.styles |= d.styles;

  const cursiv::ParseResult r = parser.parse(d.text);
  if (!r.cst().accepted()) {
    if (++lane.refused == 1)
      std::printf("FAIL %s: a generated document is refused: <<%s>>\n", lang,
                  shown(d.text).c_str());
    return false;
  }
  if (r.cst().recovered()) {
    if (++lane.repaired == 1)
      std::printf("FAIL %s: a generated document is repaired: <<%s>>\n", lang,
                  shown(d.text).c_str());
    return false;
  }

  ++lane.tapes;
  const CstInvariants::Result inv = CstInvariants{}.run(r.cst(), d.text);
  if (!inv.ok && ++lane.tapeGaps == 1)
    std::printf(
        "FAIL %s: the tape the parser wrote is not a tree: %s at record %u "
        "for <<%s>>\n",
        lang, inv.why.c_str(), inv.at, shown(d.text).c_str());

  // The oracle checks the AST, not the CST. An accepted, unrepaired document
  // without a tree breaks the contract.
  if (r.value == nullptr) {
    if (++lane.nullTrees == 1)
      std::printf("FAIL %s: a document is accepted with no tree built: <<%s>>\n",
                  lang, shown(d.text).c_str());
    return false;
  }
  if (d.tree == nullptr) {
    ++lane.unmodelled;
    return inv.ok;
  }
  ++lane.judged;
  for (const AstUnwritten& x : d.unwritten) ++lane.unwritten[x.member];
  const AstCompare compare{reflection, gen.act};
  AstCompare::Result diff = compare.run(*d.tree, *r.value, d.unwritten);
  if (!diff.equal) {
    // The grammar may prefer another reading of this text over the one written.
    WalkTree other;
    const GrammarDerivation preferred = gen.reread(d, other);
    if (preferred.tree != nullptr) {
      diff = compare.run(*preferred.tree, *r.value, preferred.unwritten);
      if (diff.equal) ++lane.reread;
    }
  }
  for (const std::string& n : diff.blind) ++lane.blind[n];
  if (!diff.equal && ++lane.treeGaps == 1)
    std::printf(
        "FAIL %s/#%u at %s: the grammar builds <%s>, the engine built <%s> "
        "for <<%s>>\n",
        lang, index, diff.where.c_str(), shown(diff.want).c_str(),
        shown(diff.got).c_str(), shown(d.text).c_str());
  return inv.ok && diff.equal;
}

template <class G>
std::uint64_t run(const char* lang, const cursiv::Parser& parser,
                  const cursiv::AstReflection& reflection, unsigned docs,
                  std::uint64_t seed) {
  const GrammarCost cost(kDeclaredModel<G>, kActions<G>);
  Lane lane;

  for (unsigned i = 0; i < docs; ++i) {
    SeededSource src(seed + std::uint64_t{i} * 0x9e3779b97f4a7c15ull);
    const GrammarGenerator gen{kDeclaredModel<G>,
                               kLexicon<G>,
                               kActions<G>,
                               cost,
                               3 + (i % 12) * 3};
    judge(lang, i, gen, src, parser, reflection, lane);
  }

  std::printf(
      "fuzz %-14s %5llu docs (%llu complete, %llu bytes) | render styles %d/4  "
      "caps=%llu unrendered=%llu\n",
      lang, (unsigned long long)lane.docs, (unsigned long long)lane.complete,
      (unsigned long long)lane.bytes, std::popcount(lane.styles),
      (unsigned long long)lane.capHits, (unsigned long long)lane.unrendered);
  std::printf(
      "     ORACLE: %llu trees judged against the grammar's directives (%llu "
      "on a preferred reading), %llu gaps | refused=%llu repaired=%llu "
      "unmodelled=%llu\n",
      (unsigned long long)lane.judged, (unsigned long long)lane.reread,
      (unsigned long long)lane.treeGaps,
      (unsigned long long)lane.refused, (unsigned long long)lane.repaired,
      (unsigned long long)lane.unmodelled);
  std::printf("     TAPE: %llu weighed as postorder trees, %llu gaps\n",
              (unsigned long long)lane.tapes,
              (unsigned long long)lane.tapeGaps);
  for (const auto& [name, n] : lane.blind)
    std::printf(
        "    blind spot: `%s` (%u values) -- no reader reaches it, so it is "
        "named rather than weighed\n",
        name.c_str(), n);
  for (const auto& [name, n] : lane.unwritten)
    std::printf(
        "    not modelled: `%s` (%u writes) -- the walk holds no reading of "
        "this member, and never claims one\n",
        name.c_str(), n);

  // The gates. A lane that generated nothing, or judged nothing, proves
  // nothing -- that is a failure of its own.
  if (lane.complete == 0 || lane.judged == 0) {
    std::printf("FAIL %s: the lane decides nothing\n", lang);
    ++failures;
  }
  if (lane.refused != 0 || lane.repaired != 0) ++failures;
  if (lane.treeGaps != 0 || lane.tapeGaps != 0) ++failures;
  if (lane.nullTrees != 0) ++failures;
  // Every tape checked is judged, unmodelled or without a tree: a document
  // counted nowhere fails the run.
  if (lane.judged + lane.unmodelled + lane.nullTrees != lane.tapes) {
    std::printf("FAIL %s: %llu tapes, %llu judged, %llu unmodelled\n", lang,
                (unsigned long long)lane.tapes, (unsigned long long)lane.judged,
                (unsigned long long)lane.unmodelled);
    ++failures;
  }
  std::uint64_t notModelled = lane.unmodelled;
  for (const auto& [name, n] : lane.unwritten) notModelled += n;
  return notModelled;
}

}  // namespace cursiv::fuzzer::detail
