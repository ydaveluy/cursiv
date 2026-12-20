#include "cursiv/engine/parser/EmitDrive.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/engine/generator/EmitArray.hpp"
#include "cursiv/engine/generator/Generate.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"

namespace cursiv::engine::gen {

namespace {

// One test of a run over a register: the bytes of `[lo, hi]` under
// `mask`.
struct Lane {
  unsigned lo = 0;
  unsigned hi = 0;
  unsigned mask = 0x7f;
};

// The ASCII ranges of a set, folding the two cases of a letter into one range.
void lanes_of(const ByteSet& set, std::vector<Lane>& lanes) {
  for (unsigned b = 0; b < 0x80; ++b) {
    if (!set.has(b)) continue;
    unsigned hi = b;
    while (hi + 1 < 0x80 && set.has(hi + 1)) ++hi;
    lanes.push_back({b, hi, 0x7f});
    b = hi;
  }
  // An upper-case range and the same one in lower case read as one.
  for (std::size_t i = 0; i < lanes.size(); ++i) {
    if (lanes[i].lo < 0x40 || lanes[i].hi > 0x5f) continue;
    for (std::size_t j = i + 1; j < lanes.size(); ++j)
      if (lanes[j].lo == lanes[i].lo + 0x20 &&
          lanes[j].hi == lanes[i].hi + 0x20) {
        lanes[i].mask = 0x5f;
        lanes.erase(lanes.begin() + static_cast<std::ptrdiff_t>(j));
        break;
      }
  }
}

// A cell as the emitter makes it: an `ActionCell` with its two short
// operands, the language's `operands` at its place.
struct Cell {
  std::uint32_t value = 0;
  std::uint16_t terminal = kNoToken;
  std::uint16_t step = 0;
  std::uint16_t element = 0;
  std::uint16_t extra = 0;
  auto operator<=>(const Cell&) const = default;
  [[nodiscard]] std::uint32_t wide() const {
    return element | std::uint32_t{extra} << 16;
  }
};

class Emitter {
 public:
  Emitter(const Cfg& cfg, const Packed& packed)
      : _cfg(cfg), _p(packed), _prefixes(packed) {
    _hides = std::ranges::find(cfg.terminals, Trivia::hidden,
                               &Terminal::trivia) != cfg.terminals.end();
    for (std::uint32_t s = 0; s < packed.states.size(); ++s)
      _tails.push_back(tail_of(s));
    // An end names its branch by `literal` and `keyword`. A branch is read by
    // one program, which reads every text the branch ends.
    std::vector<unsigned> branches(packed.matcher.matched.size());
    _matchedBy.assign(branches.size(), kNone);
    for (const auto& set : packed.acceptSets)
      for (const LexAccept& a : set) {
        branches[a.term] |= 1u << (a.literal + a.keyword);
        if (a.guard == LexTest::match) _matchedBy[a.term] = a.waits;
      }
    for (std::size_t t = 0; t < branches.size(); ++t)
      if (!std::has_single_bit(branches[t])) _matchedBy[t] = kNone;
    // Per nonterminal, the turns its sites end: one for all of them where they
    // lead to one state, none of the lists' states reading a held token again.
    _ends.resize(packed.gotos.size());
    for (std::uint32_t nt = 0; nt < packed.gotos.size(); ++nt) {
      Ends& ends = _ends[nt];
      bool all = !packed.gotos[nt].empty() && _prefixes.singleGoto[nt];
      bool rereads = false;
      for (const PackedGoto& site : packed.gotos[nt]) {
        const Turn turn = turn_at(site.from, site.target);
        if (turn.list == kNone) {
          all = false;
          continue;
        }
        ends.some = true;
        rereads = rereads || packed.states[turn.list].rereads();
        if (ends.all.list == kNone)
          ends.all = turn;
        else if (ends.all.list != turn.list)
          ends.all.list = kSomeList;
      }
      if (!all || (ends.all.list == kSomeList && rereads)) ends.all = {};
    }
  }

  void run(const LanguageNames& names, WriteSource write) {
    const auto ns = names.ns;
    std::set<std::uint32_t> marks;
    for (const auto& opening : _cfg.openings)
      for (const auto& slot : opening) marks.insert(slot.mark);
    for (const auto mark : marks) {
      std::set<std::uint32_t> states;
      for (const auto& site : _p.gotos[mark]) states.insert(site.target);
      line("inline bool guard", mark, "(std::uint32_t s) {");
      line("  switch (s) {");
      for (const auto state : states)
        line("    case ", state, ": return true;");
      line("    default: return false;");
      line("  }");
      line("}");
    }
    const std::string guards = take();
    _read.resize(_p.modeCount);
    // The steps of every language, those that ask of the token first; then
    // the cell that refuses.
    for (const std::string_view fixed :
         {"newline", "dedent_at_end", "tie", "refuse", "accepted", "split",
          "pass", "reread", "retry_tie", "tied_arm", "rival_arm",
          "accepted_whole"})
      step_of("&Drive<L>::template " + std::string(fixed) + "<M>");
    loose({.step = kRefuse});
    // The rows of the states, then the reductions they reach: each asks for
    // more steps.
    _rows.resize(_p.states.size());
    _enters.resize(_p.states.size());
    _reduced.resize(_cfg.productions.size());
    // The machine's reads and shifts are written per state where the cells
    // of all states fit in a budget.
    constexpr std::size_t kStateCells = std::size_t{1} << 15;
    std::size_t cells = 0;
    for (const PackedState& state : _p.states)
      if (state.reduce == kNone) cells += state.actions.size() + 1;
    _perState = cells <= kStateCells;
    // A state that only reduces a production conditions alone test serves all
    // the contexts of its rule. Where the state reached reads no token, they
    // may read the next one otherwise: the token goes back to the text.
    _givesBack.resize(_cfg.productions.size());
    for (const PackedState& state : _p.states) {
      std::uint32_t only = kNone;
      const bool alone =
          std::ranges::all_of(state.actions, [&](const PackedAction& a) {
            if (a.kind == PackedAction::Kind::reread) return true;
            if (a.kind != PackedAction::Kind::reduce ||
                (only != kNone && a.value != only))
              return false;
            only = a.value;
            return true;
          });
      if (alone && only != kNone && !_givesBack[only] &&
          _cfg.productions[only].conditionedOnly() &&
          std::ranges::any_of(_p.gotos[_cfg.productions[only].lhs],
                              [&](const PackedGoto& site) {
                                return _p.states[site.target].reduce != kNone;
                              }))
        _givesBack[only] = true;
    }
    for (std::uint32_t s = 0; s < _p.states.size(); ++s) rows_of(s);
    _prefixes.cache = {};
    lone_states();
    pack();
    // The step that enters each state that reads a token, or that accepts
    // without one: a token in hand is still read in its mode.
    for (std::uint32_t s = 0; s < _p.states.size(); ++s) {
      const PackedState& state = _p.states[s];
      if (state.reduce != kNone) continue;
      if (!state.whole) {
        _enters[s] = entered(s);
      } else {
        _read[state.mode] = true;
        _enters[s] = kAcceptedWhole;
      }
    }
    // The modes some text is read again in: the gaps and fallbacks of cells,
    // the alphabets of tests.
    for (const PackedState& state : _p.states) {
      if (state.mutedMode != kNoMode) _read[state.mutedMode] = true;
      for (const PackedAction& action : state.actions) {
        if (action.gap < kNoGap) _read[action.gap] = true;
        if (action.kind == PackedAction::Kind::reduce) {
          for (const Test& test : _cfg.productions[action.value].tests)
            if (!test.shadows.empty()) _read[test.alphabet] = true;
        } else if (action.kind == PackedAction::Kind::reread) {
          _read[action.value] = true;
          for (const auto rival : _p.retryTerminals[action.rivals])
            _read[_p.solo[rival]] = true;
        }
      }
      if (state.again != kNoMode) _read[state.again] = true;
    }
    const auto [noToken, inlineLexer] = lexer();
    const std::string lexers = take();
    const auto gotoColumns = transitions();
    matcher();
    prefixes();
    tables();
    const std::string bound = take();

    line("// GENERATED by the parser generator -- do not edit.");
    line("#pragma once");
    line("#include <cstdint>");
    line("#include \"cursiv/engine/parser/Language.hpp\"");
    line("");
    line("namespace ", ns, " {");
    line("extern const ::cursiv::engine::Tables kTables;");
    line("extern const ::cursiv::engine::AstTables kAst;");
    line("extern const ::cursiv::engine::GrammarFacts kGrammar;");
    line("}  // namespace ", ns);
    write("Table.hpp", {take()});

    line("// GENERATED by the parser generator -- do not edit.");
    line("#pragma once");
    line("#include <bit>");
    line("#include <cstdint>");
    line("#include <cstring>");
    line("");
    line("#include \"Table.hpp\"");
    line("#include \"cursiv/engine/parser/Drive.hpp\"");
    line("");
    line(
        "// The steps hand the token on by value: no address of theirs "
        "outlives a");
    line("// tail call, which GCC cannot tell unoptimised.");
    line("#if defined(__GNUC__) && !defined(__clang__)");
    line("#pragma GCC diagnostic ignored \"-Wmaybe-musttail-local-addr\"");
    line("#endif");
    line("");
    line("namespace ", ns, " {");
    visibility("push(hidden)");
    _out += _declared;
    visibility("pop");
    line("namespace {");
    line("");
    line("using namespace ::cursiv::engine;");
    line("using ::cursiv::NodeCount;");
    line("using ::cursiv::TextOffset;");
    line("");
    std::array<std::uint8_t, 256> skip;
    for (unsigned b = 0; b < skip.size(); ++b) skip[b] = _p.skipped.has(b);
    array("::std::uint8_t", "kSkip", skip);
    for (std::size_t r = 0; r < _p.runBytes.size(); ++r) scanner(r);
    openings();
    _out += lexers;
    _out += guards;
    if (!_p.conditions.empty()) line("struct L;");
    // The tests of the productions that have some.
    for (const auto& [production, holds] : _holds) {
      if (holds.empty()) continue;
      line("template <class M>");
      line("CURSIV_ALWAYS_INLINE inline bool holds", production,
           "([[maybe_unused]] M& m, ",
           "[[maybe_unused]] const char* p, [[maybe_unused]] Token tok) {");
      line("  return ", holds, ";");
      line("}");
    }
    // A reduction that differs from an earlier one by its production alone,
    // which the machine never reads, is that one.
    std::map<std::string_view, std::size_t> firstOf;
    for (std::size_t reduction = 0; reduction < _reductions.size();
         ++reduction) {
      const std::string_view value = _reductions[reduction];
      const auto [at, fresh] =
          firstOf.try_emplace(value.substr(value.find(',')), reduction);
      if (fresh)
        line("constexpr Reduction kR", reduction, " = ", value, ";");
      else
        line("constexpr const Reduction& kR", reduction, " = kR", at->second,
             ";");
    }
    line("// The language as its steps read it.");
    line("struct L {");
    line("  static constexpr ::std::uint32_t states = ", _p.states.size(), ";");
    line("  static constexpr ::std::uint32_t arms = ", _armsAt, ";");
    line("  static constexpr bool splits = ", _arms.empty() ? "false" : "true",
         ";");
    line("  static constexpr ::std::uint16_t dedent = ", _cfg.dedent, ";");
    line("  static constexpr bool mutedModes = ", _muted ? "true" : "false",
         ";");
    line("  static constexpr bool mutedLines = ",
         _cfg.newline && !_cfg.opens.empty() ? "true" : "false", ";");
    line("  static constexpr bool linesIn = ",
         _cfg.newlineIn.empty() ? "false" : "true", ";");
    line("  static constexpr bool hides = ", _hides ? "true" : "false", ";");
    line("  static constexpr bool matching = ",
         _p.matcher.entries.empty() ? "false" : "true", ";");
    line("  static constexpr ActionCells cells{kLrCells};");
    line("  static constexpr const ::std::uint32_t* operands = kLrOperands;");
    line("  static constexpr const ::std::uint32_t* rows = kLrRows;");
    line("  static constexpr const ::std::uint16_t* enters = kLrEnters;");
    line("  static constexpr ::std::uint32_t terminals = ",
         _p.terminalElement.size(), ";");
    line(
        "  static constexpr const ::std::uint64_t* terminalSets = "
        "kTerminalSets;");
    line("  static constexpr const ::std::uint16_t* followOf = kFollowOf;");
    line("  static constexpr ::std::uint32_t followWords = ",
         (_p.terminalElement.size() + 63) / 64, ";");
    line("  static constexpr const ::std::uint32_t* gotoBase = kLrGotoBase;");
    line("  static constexpr GotoCells gotos{kLrGotos};");
    for (const auto column : gotoColumns) {
      line("  template <::std::uint32_t Column> requires (Column == ", column,
           ")");
      line(
          "  [[maybe_unused]] static CURSIV_ALWAYS_INLINE ::std::uint32_t "
          "gotoWord(::std::uint32_t state) {");
      line("    return kLrGoto", column, "[state];");
      line("  }");
    }
    line("  static constexpr const TieCheck* ties = kLrTieChecks;");
    line("  static constexpr const ReadAgain* agains = kLrAgains;");
    line("  static constexpr ::std::uint32_t againCount = ", _agains.size(),
         ";");
    line("  static constexpr const Reduction* reductions = kLrReductions;");
    line(
        "  static constexpr const ::std::uint16_t* reductionOf = "
        "kLrReductionOf;");
    line("  static constexpr const ::std::uint64_t* records = kLrRecords;");
    line("  static constexpr const ::std::uint32_t* fuseMap = kFuseMap;");
    line(
        "  static constexpr ::std::size_t fuseSlots = sizeof kFuseMap / sizeof "
        "*kFuseMap;");
    line("  static constexpr Reader keep = full<true>;");
    if (!_p.conditions.empty()) {
      if (noToken == kNoToken)
        line("  static bool starts(unsigned, unsigned) { return true; }");
      else
        line(
            "  static bool starts(unsigned mode, unsigned byte) { return "
            "kLexArms[kLexRow[mode] + byte] != ",
            noToken, "; }");
    }
    if (inlineLexer) {
      line("  template <::std::uint32_t Mode = kNoStack>");
      line(
          "  static constexpr Reader lexMode = lex<Mode == kNoStack ? kNoStack "
          ": kLexRow[Mode]>;");
      line("  template <::std::uint32_t Mode>");
      line("  static constexpr Reader keepMode = full<true, kLexRow[Mode]>;");
    }
    line("  template <class M>");
    line("  static constexpr State<M>* const steps[] = {");
    for (const auto& expression : _steps)
      line("      ", entering(expression), ",");
    line("  };");
    line("};");
    line("");
    line("}  // namespace");
    line("");
    line("}  // namespace ", ns);
    write("ParserStates.hpp", {take()});

    // The machine's unit, then one for the two machines that explore and
    // repair.
    for (const bool machine : {true, false}) {
      line("// GENERATED by the parser generator -- do not edit.");
      line("#include \"ParserStates.hpp\"");
      if (machine && predicts())
        line("#include \"cursiv/engine/parser/Split.hpp\"");
      line("");
      const bool scans =
          machine &&
          std::ranges::any_of(_p.matcher.exits, [](const MatchExit& exit) {
            return exit.action == MatchAction::scan;
          });
      if (scans) {
        line("#include <", names.header, ">");
        line("#include \"cursiv/engine/grammar/Facts.hpp\"");
      }
      line("namespace ", ns, " {");
      if (scans)
        line(
            "using ScanDependencies = "
            "::cursiv::engine::reached_all_t<::cursiv::engine::Facts<::",
            names.grammar, ">::stage>;");
      for (const char* type : {"Machine", "Explorer", "Repairer"})
        if (machine == (std::string_view(type) == "Machine"))
          line("::cursiv::engine::Exit drive(::cursiv::engine::", type,
               "& m) { return Drive<L>::run(m); }");
      if (machine) {
        line("::cursiv::engine::Exit drive(::cursiv::engine::Explorer&);");
        line("::cursiv::engine::Exit drive(::cursiv::engine::Repairer&);");
        line("namespace {");
        _out += bound;
        line("}  // namespace");
        line(
            "constinit const ::cursiv::engine::Tables kTables = "
            "make_tables();");
      }
      line("}  // namespace ", ns);
      write(machine ? "Parser.cpp" : "Explorer.cpp", {take()});
    }

    line("// GENERATED by the parser generator -- do not edit.");
    line("#include \"cursiv/engine/parser/Tables.hpp\"");
    line("");
    line("namespace ", ns, " {");
    visibility("push(hidden)");
    const std::string head = take();
    visibility("pop");
    line("}  // namespace ", ns);
    std::vector<std::string_view> parts{head};
    parts.insert(parts.end(), _tables.begin(), _tables.end());
    parts.push_back(_out);
    write("Transitions.cpp", parts);
  }

 private:
  template <class... Parts>
  void line(const Parts&... parts) {
    (append(parts), ...);
    _out += '\n';
  }
  void append(std::string_view text) { _out += text; }
  template <class Number>
    requires std::is_arithmetic_v<Number>
  void append(Number value) {
    _out += std::to_string(value);
  }

  std::string take() { return std::exchange(_out, {}); }

  // `case` labels for `values`, a few a line.
  template <class Values>
  static std::string cases(const Values& values, std::string_view indent) {
    std::string out;
    std::size_t count = 0;
    for (const auto value : values) {
      if (count % 10 == 0) {
        if (count != 0) out += '\n';
        out += indent;
      } else {
        out += ' ';
      }
      out += "case " + std::to_string(value) + ":";
      ++count;
    }
    return out;
  }

  static std::string all_of(const std::vector<std::string>& tests) {
    std::string out;
    for (const std::string& test : tests) {
      if (!out.empty()) out += " && ";
      out += test;
    }
    return out;
  }

  // Lexical ties this state distinguishes in the active mode.
  struct Ties {
    std::vector<std::pair<std::uint32_t, bool>> dfa;
    std::map<std::uint8_t, std::vector<std::uint16_t>> matched;
    bool operator==(const Ties&) const = default;
  };
  Ties ties_of(const PackedState& state, std::uint16_t mode) const {
    Ties out;
    // Accept finishes the run without consuming its lookahead.
    const auto accepts = [&](std::uint16_t terminal) {
      const auto cell = on(state, terminal);
      return cell.size() == 1 &&
             cell.front().kind == PackedAction::Kind::accept;
    };
    // A tie counts where the state acts on one of its terminals and reads
    // an alternative, unless a later state can tell the token and this one
    // acts alike on all.
    for (const auto id : _p.modeTies[mode]) {
      const auto& terminals = _p.ties[id].terminals;
      const bool later = tells_later(state, _p.ties[id]);
      if (std::ranges::any_of(terminals,
                              [&](auto t) { return !on(state, t).empty(); }) &&
          std::ranges::any_of(std::span(terminals).subspan(1),
                              [&](auto t) {
                                return reads(state, t) &&
                                       !(later &&
                                         alike(state, terminals.front(), t));
                              }) &&
          !std::ranges::all_of(terminals, accepts))
        out.dfa.emplace_back(id, later);
    }
    if (_p.matcher.entries.empty()) return out;
    // The terminals it reads as its own, ascending. The end of the text has
    // none to read alike.
    std::vector<std::uint16_t> own = state.follow;
    for (const PackedAction& a : state.actions) own.push_back(a.terminal);
    sort_unique(own);
    for (const std::uint16_t terminal : own) {
      if (terminal == kEndOfInput || !_p.modeTerminals[mode].test(terminal))
        continue;
      const auto rank = _p.terminalRank[terminal];
      for (unsigned r = rank - _p.mixed[terminal]; r <= rank; ++r)
        out.matched[static_cast<std::uint8_t>(r)].push_back(terminal);
    }
    std::erase_if(out.matched, [&](const auto& group) {
      const auto& alike = group.second;
      return alike.size() < 2 || std::ranges::all_of(alike, accepts) ||
             std::ranges::none_of(
                 alike,
                 [&](auto t) {
                   return std::ranges::binary_search(state.actions, t, {},
                                                     &PackedAction::terminal);
                 }) ||
             std::ranges::none_of(
                 alike, [&](auto t) { return _p.matcher.matched[t]; });
    });
    return out;
  }

  // The actions a state takes on `terminal`, its actions being ascending; a
  // reread, which stands last, is none.
  static std::span<const PackedAction> on(const PackedState& state,
                                          std::uint16_t terminal) {
    auto [begin, end] = std::ranges::equal_range(state.actions, terminal, {},
                                                 &PackedAction::terminal);
    if (begin != end && end[-1].kind == PackedAction::Kind::reread) --end;
    return {begin, end};
  }

  // Whether a state reads `terminal` as its own: it acts on it, or refuses it.
  static bool reads(const PackedState& state, std::uint16_t terminal) {
    return !on(state, terminal).empty() ||
           std::ranges::binary_search(state.follow, terminal);
  }

  // Whether a later state can tell a token of tie `tie` the state keeps: its
  // terminals are copies of one, which only the parse tells apart, and no
  // cell reads the text again.
  bool tells_later(const PackedState& state, const Packed::Tie& tie) const {
    const auto lexed = [&](std::uint16_t t) {
      const Terminal& term = _cfg.terminals[t];
      return std::tuple(std::string_view(term.name), term.entry, term.body,
                        term.twin, term.trivia, term.word);
    };
    return tie.row != kNone && std::ranges::all_of(tie.terminals, [&](auto t) {
             const auto cell = std::ranges::equal_range(
                 state.actions, t, {}, &PackedAction::terminal);
             return lexed(t) == lexed(tie.terminals.front()) &&
                    (cell.empty() ||
                     cell.back().kind != PackedAction::Kind::reread);
           });
  }
  // Whether a state that can defer the tie takes the same nonempty sequence on
  // both terminals.
  bool alike(const PackedState& state, std::uint16_t a, std::uint16_t b) const {
    const auto key = [&](const PackedAction& action) {
      return action.key(_cfg);
    };
    const auto x = on(state, a);
    return !x.empty() && std::ranges::equal(x, on(state, b), {}, key, key);
  }

  enum class ReduceAs { noToken, held, followed };
  struct Reduction {
    std::uint32_t number = kNone;
    bool reached[2]{};
    std::uint16_t steps[3]{kNoToken, kNoToken, kNoToken};
  };

  // Number a production on first use and visit each of its two token contexts
  // once.
  Reduction& reached(std::uint32_t production, bool held) {
    auto& reduction = _reduced[production];
    if (!std::exchange(reduction.reached[held], true))
      _reduces.emplace_back(production, held);
    if (reduction.number == kNone) {
      reduction.number =
          static_cast<std::uint32_t>(_reductionProductions.size());
      _reductionProductions.push_back(production);
    }
    return reduction;
  }

  template <class Values>
  void array(std::string_view type, std::string_view name, const Values& values,
             std::size_t perLine = 24, std::string_view filler = "0") {
    emit_array(_out, type, name, values, perLine, filler);
  }
  // A name of the engine as the unit of the tables writes it.
  static std::string engine(std::string_view name) {
    return "::cursiv::engine::" + std::string(name);
  }
  // A lexer's test as the tables write it.
  static std::string lex_test(LexTest test) {
    static constexpr std::string_view kTests[] = {"none", "match", "word",
                                                  "eof", "waits"};
    return engine("LexTest::") +
           std::string(kTests[static_cast<unsigned>(test)]);
  }
  // A change of the visibility of what follows: hidden, it stays inside the
  // library.
  void visibility(std::string_view change) {
    line("#if defined(__ELF__) || defined(__APPLE__)");
    line("#pragma GCC visibility ", change);
    line("#endif");
  }
  // An array of plain values: the unit of the tables defines it, the code
  // reads its declaration.
  template <class Values>
  void table(std::string_view type, std::string_view name, const Values& values,
             std::size_t perLine = 24, std::string_view filler = "0") {
    constexpr std::size_t kChunkBytes = 64 * 1024;
    if (_tables.empty() || _tables.back().size() >= kChunkBytes)
      _tables.emplace_back();
    auto& chunk = _tables.back();
    chunk += "extern ";
    emit_array(chunk, type, name, values, perLine, filler);
    _declared +=
        "extern const " + std::string(type) + " " + std::string(name) + "[" +
        std::to_string(std::max<std::size_t>(std::ranges::size(values), 1)) +
        "];\n";
  }

  // The tables the runtime reads, and the language's code beside them.
  void tables() {
    // The scanners as the lexer's walk calls them: by their number.
    std::string scanners = "constexpr RunScanner kRunScanners[] = {";
    for (std::size_t r = 0; r < _p.runBytes.size(); ++r)
      scanners += "run" + std::to_string(r) + ", ";
    line(scanners, "nullptr};");
    line("");
    std::string bindings;
    const auto field = [&](const std::string& name, const auto& values) {
      using T = std::ranges::range_value_t<decltype(values)>;
      static_assert(std::is_unsigned_v<T>);
      std::string label = "k" + name;
      label[1] = static_cast<char>(name.front() - 'a' + 'A');
      table("::std::uint" + std::to_string(sizeof(T) * 8) + "_t", label,
            values);
      bindings += "  t." + name + " = " + label + ";\n";
    };
    field("byteClass", _p.byteClass);
    table("::std::uint16_t", "kLexNext", _p.lexNext);
    table("::std::uint32_t", "kNextBlocks", _p.nextBlocks);
    std::vector<std::string> values;
    for (std::size_t s = 0; s < _p.nextOf.size(); ++s)
      values.push_back("{" + std::to_string(_p.nextOf[s]) + "," +
                       std::to_string(_p.lexAccept[s]) + "," +
                       std::to_string(_p.lexReachOf[s]) + "}");
    table(engine("LexState"), "kLexStates", values, 8, "{}");
    field("lexRun", _p.lexRun);
    field("runSets", _p.runSets);
    table("::std::uint16_t", "kLexWin", _p.lexWin);
    table("::std::uint32_t", "kWinBlocks", _p.winBlocks);
    table("::std::uint8_t", "kLexOnward", _p.lexOnward);
    std::vector<std::uint32_t> endAt;
    values.clear();
    for (const auto& set : _p.acceptSets) {
      endAt.push_back(static_cast<std::uint32_t>(values.size()));
      for (const auto& a : set)
        values.push_back(
            "{" + std::to_string(a.term) + "," + std::to_string(a.back) + "," +
            lex_test(a.guard) + "," + std::to_string(a.waits) +
            (a.guard == LexTest::match && a.literal ? ",true}" : "}"));
    }
    endAt.push_back(static_cast<std::uint32_t>(values.size()));
    field("lexEndAt", endAt);
    table(engine("LexAccept"), "kLexEnds", values, 8, "{}");
    bindings += "  t.lexEnds = kLexEnds;\n";
    field("lexLeadAt", _p.paths.offsets);
    field("lexLeads", _p.paths.targets);
    field("lexBodies", _p.paths.bodies);
    field("lexOpeners", _p.paths.openers);
    if (!_cfg.opens.empty() || !_cfg.blocks.empty()) {
      std::vector<std::uint8_t> brackets;
      for (const auto* group : {&_cfg.opens, &_cfg.blocks})
        for (auto t : *group)
          _cfg.terminals[t].each_word([&](const GrammarWord& word) {
            if (word.text.size() == 1) brackets.push_back(word.text.front());
          });
      sort_unique(brackets);
      if (brackets.empty())
        bindings += "  t.brackets = {};\n";
      else if (!std::ranges::equal(brackets, Tables::kBrackets))
        field("brackets", brackets);
    }
    field("terminalSets", _p.terminalSets);
    field("followOf", _p.followOf);
    field("kernelOf", _p.kernelOf);
    field("kernelAt", _p.kernelAt);
    field("kernels", _p.kernels);
    field("cornerAt", _p.cornerAt);
    field("corners", _p.corners);
    field("yields", _p.yields);
    field("mayCloseOf", _p.mayCloseOf);
    field("wordBytes", _p.wordBytes);
    if (!_p.lineLeads.empty()) field("lineLeads", _p.lineLeads);
    field("terminalRank", _p.terminalRank);
    field("terminalEntry", _p.terminalElement);
    {
      std::vector<std::uint16_t> order(_cfg.terminals.size(), 0);
      std::uint16_t next = 0;
      for (const bool named : {true, false})
        for (std::size_t t = 0; t < order.size(); ++t)
          if (_cfg.terminals[t].named == named) order[t] = next++;
      field("terminalOrder", order);
    }
    // The keyword a state acts on alone, one a word can stand in place of.
    std::vector<std::uint16_t> forced;
    for (const PackedState& state : _p.states) {
      std::uint16_t keyword = kNoToken;
      const auto acts =
          std::ranges::count_if(state.actions, [](const PackedAction& a) {
            return a.kind != PackedAction::Kind::reread;
          });
      if (acts == 1 && state.actions[0].terminal != kEndOfInput) {
        const Terminal& terminal = _cfg.terminals[state.actions[0].terminal];
        if (terminal.literal() &&
            std::ranges::all_of(terminal.text, [&](char c) {
              return _p.wordBytes[static_cast<unsigned char>(c)] != 0;
            }))
          keyword = state.actions[0].terminal;
      }
      forced.push_back(keyword);
    }
    field("forced", forced);
    // A state selects a shared list by its one-based index, zero for an empty
    // list.
    const auto lists = [&](std::string name, const auto& source, auto&& get) {
      using Row = std::remove_cvref_t<decltype(get(source.front()))>;
      Row words;
      Interned<Row> known(words);
      std::vector<std::uint32_t> of;
      for (const auto& item : source) {
        const auto& row = get(item);
        of.push_back(row.empty() ? 0 : known.number(row));
      }
      field(name + "Of", of);
      field(name + "At", known.offsets());
      field(name + "Word", words);
    };
    lists("insert", _p.states, [](const PackedState& state) -> const auto& {
      return state.inserts;
    });
    std::vector<std::uint8_t> retries;
    for (const auto& state : _p.states)
      retries.push_back(std::ranges::any_of(state.actions, [](const auto& a) {
        return a.kind == PackedAction::Kind::reread;
      }));
    field("retries", retries);
    values.clear();
    for (const LexResolution& r : _p.resolutions)
      values.push_back(
          "{" + std::to_string(r.token) + "," + std::to_string(r.otherwise) +
          "," + std::to_string(r.back) + "," + lex_test(r.test) +
          (r.keyword ? ",true," : ",false,") + (r.named ? "true," : "false,") +
          (r.literal ? "true," : "false,") + std::to_string(r.waits) +
          (r.follow == kNoToken ? "" : "," + std::to_string(r.follow)) + "}");
    table(engine("LexResolution"), "kResolutions", values, 4, "{}");
    std::string text;
    for (const unicode::Range r : _p.wordRanges)
      text += "\n    {" + std::to_string(static_cast<std::uint32_t>(r.lo)) +
              ", " + std::to_string(static_cast<std::uint32_t>(r.hi)) + "},";
    line("constexpr ::cursiv::unicode::Range kWordRanges[] = {",
         text.empty() ? "{}" : text, "};");
    static constexpr std::string_view kTrivia[] = {"none", "hidden", "ignored"};
    text.clear();
    for (const Terminal& term : _cfg.terminals)
      text += " Trivia::" +
              std::string(kTrivia[static_cast<unsigned>(term.trivia)]) + ",";
    line("constexpr Trivia kTerminalTrivia[] = {", text, " Trivia::none,};");
    line("");
    std::vector<std::uint16_t> stateMode;
    for (std::uint32_t s = 0; s < _p.states.size(); ++s)
      stateMode.push_back(_p.states[s].reduce == kNone ? _p.states[s].mode
                                                       : kNoToken);
    field("stateMode", stateMode);
    if (_muted) {
      values.clear();
      for (std::size_t s = 0; s < _p.states.size(); ++s) {
        const auto& state = _p.states[s];
        values.push_back("{" + std::to_string(_rows[s].mutedRow) + "," +
                         std::to_string(state.mutedMode) + "}");
      }
      table(engine("LineLayout"), "kLineLayout", values, 6);
      bindings += "  t.lineLayout = kLineLayout;\n";
    }
    field("modeFault", _p.modeFault);
    if (!_p.sections.empty()) {
      values.clear();
      for (const auto& section : _p.sections)
        values.push_back("{" + std::to_string(section.close) + "," +
                         std::to_string(section.mode) + "}");
      table(engine("LexSection"), "kSections", values, 6);
      bindings += "  t.sections = kSections;\n";
    }
    if (!_p.monitors.empty()) {
      std::string monitors = "constexpr TextMonitor kMonitors[] = {";
      for (std::size_t k = 0; k < _p.monitors.size(); ++k) {
        const LexMonitor& m = _p.monitors[k];
        const std::string name = "kMonitor" + std::to_string(k);
        table("::std::uint8_t", name + "Class", m.classOf);
        table("::std::uint16_t", name + "Next", m.next);
        table("::std::uint8_t", name + "Flags", m.flags);
        monitors += "\n    {" + name + "Class, " + name + "Next, " + name +
                    "Flags, " + std::to_string(m.nclasses) + "},";
      }
      line(monitors, "\n};");
      std::vector<std::uint32_t> waitAt{0}, waitWord;
      for (const auto& list : _p.waits) {
        for (const auto& wait : list)
          waitWord.insert(waitWord.end(), wait.begin(), wait.end());
        waitAt.push_back(static_cast<std::uint32_t>(waitWord.size()));
      }
      field("waitAt", waitAt);
      field("waitWord", waitWord);
    }
    if (!_p.tieSets.empty()) {
      std::vector<std::uint64_t> ties;
      for (const Bits& set : _p.tieSets)
        ties.insert(ties.end(), set.words().begin(), set.words().end());
      field("lexTies", ties);
    }
    // What an election reads, for a grammar some state of which has several
    // actions on a token.
    if (!_arms.empty()) {
      std::vector<std::uint32_t> size;
      for (const Production& p : _cfg.productions)
        size.push_back(static_cast<std::uint32_t>(p.rhs.size()));
      field("productionSize", size);
      field("productionOrder", _p.order);
      if (_p.hops.size() > 1) {
        std::vector<std::uint32_t> number;
        field("unitWord", _p.unitWords(number));
        std::vector<std::vector<std::uint64_t>> rows(_p.states.size());
        for (std::uint32_t s = 0; s < rows.size(); ++s)
          for (const PackedAction& a : _p.states[s].actions)
            if (a.hops)
              rows[s].push_back(std::uint64_t{a.terminal} << 32 |
                                number[a.hops]);
        std::vector<std::uint32_t> symbols;
        for (const Production& p : _cfg.productions)
          symbols.push_back(static_cast<std::uint32_t>(_cfg.terminals.size()) +
                            p.lhs);
        for (std::size_t nt = 0; nt < _p.gotos.size(); ++nt)
          for (const PackedGoto& site : _p.gotos[nt])
            if (site.hops)
              rows[site.from].push_back(
                  (std::uint64_t{_cfg.terminals.size()} + nt) << 32 |
                  number[site.hops]);
        field("productionSymbol", symbols);
        lists("derivation", rows,
              [](const auto& row) -> const auto& { return row; });
      }
      std::vector<std::uint32_t> turnOf, turnVia;
      for (const PackedState& state : _p.states) {
        turnOf.push_back(state.turn);
        turnVia.push_back(state.via);
      }
      field("turnOf", turnOf);
      field("turnVia", turnVia);
      std::vector<std::uint32_t> soleOf(_p.states.size(), kNoProduction);
      std::vector<bool> several(_p.states.size(), false);
      for (std::size_t nt = 0; nt < _p.gotos.size(); ++nt) {
        const auto& ways = _cfg.productionsOf[nt];
        for (const PackedGoto& site : _p.gotos[nt]) {
          std::uint32_t& sole = soleOf[site.target];
          if (ways.size() != 1 ||
              (sole != kNoProduction && sole != ways.front()))
            several[site.target] = true;
          else
            sole = ways.front();
        }
      }
      for (std::size_t s = 0; s < soleOf.size(); ++s)
        if (several[s]) soleOf[s] = kNoProduction;
      field("soleOf", soleOf);
    }
    std::vector<std::array<std::uint32_t, 3>> readers(_prefixes.readers.size());
    for (const auto& [reader, id] : _prefixes.readers) readers[id] = reader;
    line("constexpr LexMode kModes[] = {");
    for (std::uint16_t mode = 0; mode < _p.modeCount; ++mode)
      line("  {",
           _read[mode] ? (_hides ? "full<false>" : "full<true>") : "nullptr",
           ", {kLexWin, kWinBlocks + ", _p.winOf[mode], "}, kLexOnward + ",
           _p.onwardOf[mode], "},");
    for (const auto& [mode, row, exit] : readers)
      line(
          "  {[](Machine& m, const char* at, ::std::uint32_t) { return "
          "read_prefix(m, at, ",
          mode, ", kPrefixShifts + ", row, ", ", exit, "); }, {}, nullptr},");
    line("};");
    line("");
    line("constexpr Tables make_tables() {");
    line("  Tables t;");
    _out += bindings;
    line("  t.drive = &drive;");
    if (predicts()) line("  t.predict = &predict;");
    line("  t.explore = &drive;");
    line("  t.repair = &drive;");
    line("  t.followWords = ", (_p.terminalElement.size() + 63) / 64, ";");
    line("  t.modes = kModes;");
    line("  t.skipBytes = kSkip;");
    line("  t.tied = kLrTied;");
    line("  t.tiedWords = kLrWords;");
    if (!_p.matcher.entries.empty()) line("  t.match = &kMatch;");
    if (!_p.monitors.empty()) line("  t.monitors = kMonitors;");
    if (!_p.tieSets.empty())
      line("  t.tieWords = ", _p.tieSets.front().words().size(), ";");
    line("  t.runScanners = kRunScanners;");
    line("  t.lexNext = {kLexNext, kNextBlocks};");
    line("  t.lexStates = kLexStates;");
    line("  t.resolutions = kResolutions;");
    line("  t.wordRanges = kWordRanges;");
    line("  t.wordRangeCount = ", _p.wordRanges.size(), ";");
    line("  t.wordInvalid = ", _p.wordInvalid ? "true" : "false", ";");
    line("  t.lexClassCount = ", _p.lexClassCount, ";");
    line("  t.terminalTrivia = kTerminalTrivia;");
    if (_cfg.indent != 0) line("  t.indentTerminal = ", _cfg.indent, ";");
    if (_cfg.dedent != 0) line("  t.dedentTerminal = ", _cfg.dedent, ";");
    if (_cfg.newline != 0) line("  t.lines = ", _p.lines, ";");
    if (!_cfg.newlineIn.empty()) line("  t.newlineIn = ", _p.newlineIn, ";");
    line("  t.terminalCount = ", _p.terminalElement.size(), ";");
    line("  t.hides = ", _hides ? "true" : "false", ";");
    line("  return t;");
    line("}");
    line("");
  }

  // The scanner of run `r`: the lanes of a register that lead in the run,
  // for the engine's loop.
  void scanner(std::size_t r) {
    const ByteSet& set = _p.runBytes[r];
    // Use whichever of the set and its ASCII complement needs fewer ranges.
    std::vector<Lane> included, excluded;
    lanes_of(set, included);
    lanes_of(~set, excluded);
    const bool held = !included.empty() && included.size() < excluded.size();
    const auto& lanes = held ? included : excluded;
    const bool swar = lanes.size() <= 4;
    // Whether the set holds none of the bytes the lanes do not see, its flags
    // then only ending the text, or all of them.
    bool whole = true, upper = true;
    for (unsigned b = 0x80; b < 256; ++b) {
      whole = whole && !set.has(b);
      upper = upper && set.has(b);
    }
    // A run of every byte reads to the end.
    if (upper && excluded.empty()) {
      line("CURSIV_ALWAYS_INLINE inline const char* run", r,
           "(const ::std::uint8_t*, const char*, const char* end) { return "
           "end; }");
      line("");
      return;
    }
    // Lanes matching the chosen ranges, as an expression.
    std::string in;
    if (swar) {
      in = "(";
      for (std::size_t i = 0; i < lanes.size(); ++i)
        in += (i == 0 ? "lanes_in(w, " : " | lanes_in(w, ") +
              std::to_string(lanes[i].lo) + ", " + std::to_string(lanes[i].hi) +
              (lanes[i].mask != 0x7f ? ", " + std::to_string(lanes[i].mask)
                                     : "") +
              ")";
      in += lanes.empty() ? "LaneWord{})" : ")";
    }
    line("CURSIV_ALWAYS_INLINE inline const char* run", r,
         "(const ::std::uint8_t* in, const char* p, const char* end) {");
    if (swar) {
      line("  return scan_run<", whole ? "true" : "false",
           ">(in, p, end, [](LaneWord w) CURSIV_ALWAYS_INLINE {");
      const bool shuffle = held && whole && lanes.size() >= 3;
      if (shuffle) {
        line("#if defined(__SSSE3__)");
        append("    return leading_ascii(w, LaneWord{");
        for (unsigned lo = 0; lo < 16; ++lo) {
          unsigned mask = 0;
          for (unsigned hi = 0; hi < 8; ++hi)
            if (set.has(hi * 16 + lo)) mask |= 1u << hi;
          if (lo != 0) append(", ");
          append(mask);
        }
        line("});");
        line("#else");
      }
      if (held)
        line("    return leading_members(", in, ", w);");
      else
        line("    return first_lane(", in, upper ? ");" : " | w);");
      if (shuffle) line("#endif");
      line("  });");
    } else {
      line("  return scan_run(in, p, end);");
    }
    line("}");
    line("");
  }

  // The matcher's automaton as the runtime reads it.
  void matcher() {
    const LexMatcher& m = _p.matcher;
    if (m.entries.empty()) return;
    const LexBlocks next{_p.matchNext.data(), _p.matchBlocks.data()};
    const auto dead = [&](std::size_t state) {
      return _p.matchOf[state] == _p.matchOf[0];
    };
    // Whether a thread at `state` ends, and whether it does nothing else.
    const auto returns = [&](std::size_t state) {
      const auto& ends = m.endings(state);
      return ends.size() == 1 && ends.front().back == 0 &&
             ends.front().guard == LexTest::none &&
             m.exits[ends.front().term].action == MatchAction::end;
    };
    const auto just_returns = [&](std::size_t state) {
      return returns(state) && dead(state);
    };
    std::vector<std::uint64_t> sets;
    Interned<std::vector<std::uint64_t>> known(sets);
    const auto set_of = [&](const ByteSet& bytes) {
      return static_cast<std::uint16_t>(
          known.number({bytes.words.begin(), bytes.words.end()}));
    };
    // The bytes that lead out of `state`.
    const auto leaving = [&](std::size_t state) {
      ByteSet bytes;
      for (unsigned b = 0; b < 256; ++b)
        if (next.at(_p.matchOf[state], m.classOf[b]) != 0) bytes.add(b);
      return bytes;
    };
    // The bytes the thread an exit makes can begin with, where it reads a
    // byte first and a few ranges hold them.
    const auto first = [&](const MatchExit& e) -> std::uint16_t {
      std::uint16_t from = 0;
      switch (e.action) {
        case MatchAction::open:
        case MatchAction::close:
        case MatchAction::ahead:
        case MatchAction::unless:
          from = m.entries[e.to];
          break;
        case MatchAction::jump:
          from = m.entries[e.arg];
          break;
        default:
          return 0;
      }
      if (from == 0 || m.acceptSet[from] != 0) return 0;
      const ByteSet bytes = leaving(from);
      unsigned ranges = 0;
      for (unsigned b = 0; b < 256; ++b)
        ranges += bytes.has(b) && (b == 0 || !bytes.has(b - 1));
      return ranges == 0 || ranges > 3 || bytes == ~ByteSet{} ? 0
                                                              : set_of(bytes);
    };
    // The byte a call may read past its return: its continuation ends, or
    // reads one byte and ends.
    const auto suffix = [&](const MatchExit& e) -> std::uint16_t {
      if (e.action != MatchAction::call) return 0;
      const auto state = m.entries[e.to];
      if (!returns(state)) return 0;
      for (unsigned c = 0; c < m.nclasses; ++c) {
        const auto to = next.at(_p.matchOf[state], c);
        if (to != 0 && !just_returns(to)) return 0;
      }
      const ByteSet bytes = leaving(state);
      return bytes.any() ? set_of(bytes) : 0;
    };
    static constexpr std::string_view kActions[] = {"end",   "call",   "jump",
                                                    "open",  "close",  "echo",
                                                    "ahead", "unless", "scan"};
    // The scanners in use, numbered in their order.
    std::map<std::uint32_t, std::uint32_t> scans;
    for (const MatchExit& e : m.exits)
      if (e.action == MatchAction::scan) scans.try_emplace(e.arg, 0);
    std::vector<std::string> values;
    for (auto& [type, number] : scans) {
      number = static_cast<std::uint32_t>(values.size());
      values.push_back("scan" + std::to_string(type));
      line("::std::size_t ", values.back(), "(::std::string_view in) {");
      line("  return ::cursiv::detail::tl_at_t<", type,
           ", ScanDependencies>::read(in);");
      line("}");
    }
    array("MatchScan", "kMatchScans", values, 8, "nullptr");
    values.clear();
    for (const MatchExit& e : m.exits) {
      const bool scan = e.action == MatchAction::scan;
      values.push_back(
          "{" + engine("MatchAction::") +
          std::string(kActions[static_cast<unsigned>(e.action)]) + ", " +
          std::to_string(e.to) + ", " +
          std::to_string(scan ? scans.at(e.arg) : e.arg) + ", " +
          std::to_string(first(e)) + ", " + std::to_string(suffix(e)) + ", " +
          (scan && just_returns(m.entries[e.to]) ? "true}" : "false}"));
    }
    table(engine("MatchExit"), "kMatchExits", values, 4, "{}");
    values.clear();
    std::vector<std::uint32_t> endAt;
    for (const auto& set : m.acceptSets) {
      endAt.push_back(static_cast<std::uint32_t>(values.size()));
      for (const LexAccept& a : set)
        values.push_back(
            "{" + std::to_string(a.term) + ", " + std::to_string(a.waits) +
            ", " + std::to_string(a.back) + ", " + lex_test(a.guard) + "}");
    }
    endAt.push_back(static_cast<std::uint32_t>(values.size()));
    table(engine("MatchEnd"), "kMatchEnds", values, 4, "{}");
    values.clear();
    for (std::size_t state = 0; state < m.nstates(); ++state) {
      const auto set = m.acceptSet[state];
      values.push_back(
          "{" +
          (dead(state) ? engine("kNoRow") : std::to_string(_p.matchOf[state])) +
          ", " + std::to_string(_p.matchRun[state]) + ", " +
          std::to_string(endAt[set]) + ", " + std::to_string(endAt[set + 1]) +
          "}");
    }
    table(engine("MatchState"), "kMatchStates", values, 6, "{}");
    table("::std::uint8_t", "kMatchClass", m.classOf);
    table("::std::uint16_t", "kMatchNext", _p.matchNext);
    table("::std::uint32_t", "kMatchBlocks", _p.matchBlocks);
    table("::std::uint16_t", "kMatchEntries", m.entries);
    table("::std::uint64_t", "kMatchSets", sets);
    line(
        "constexpr MatchTables kMatch{kMatchClass, {kMatchNext, kMatchBlocks}, "
        "kMatchStates, kMatchEnds,");
    line(
        "                             kMatchExits, kMatchEntries, kMatchSets, "
        "kMatchScans};");
    line("");
  }

  // The number of the fuse of a lone child under a record of `entry`.
  std::uint16_t fuse_of(std::uint32_t entry) {
    return _fuses
        .try_emplace(entry, static_cast<std::uint16_t>(_fuses.size() + 1))
        .first->second;
  }

  Trivia trivia_of(std::uint16_t terminal) const {
    return terminal < _cfg.terminals.size() ? _cfg.terminals[terminal].trivia
                                            : Trivia::none;
  }

  // A dropped token: the lexer reads on, in its loop or from a word of its
  // own by a tail call. A hidden one, or one an opening reads, goes back to it.
  void give(std::uint16_t terminal, std::string_view end,
            std::string_view indent) {
    const Trivia trivia = trivia_of(terminal);
    if (_p.matcher.matched[terminal])
      line(indent, "return Token{p, kLexWalk};");
    else if (trivia == Trivia::none)
      line(indent, "return token(begin, ", end, ", ", terminal, ");");
    else if (trivia == Trivia::hidden || _within == Within::opening)
      line(indent, "return trivia_token(begin, ", end, ", ", terminal, ");");
    else if (_within == Within::word)
      line(indent, "CURSIV_READ_ON(", end, ");");
    else
      line(indent, "p = ", end, ";\n", indent, "continue;");
  }

  // Adds the tests that the text at `p` spells `text` past its first byte (the
  // case read it): one per byte, or per piece of a power of two bytes for a
  // longer text. A folded letter is read with its case bit set.
  static void spells(std::string_view text, bool folded,
                     std::vector<std::string>& tests) {
    if (text.size() > 2) {
      const auto piece =
          std::min<std::size_t>(std::bit_floor(text.size() - 1), 8);
      for (std::size_t at = 1; at < text.size(); at += piece) {
        at = std::min(at, text.size() - piece);
        std::string lower(text.substr(at, piece));
        std::string bits(piece, '\0');
        for (std::size_t i = 0; i < piece; ++i) {
          const unsigned c = static_cast<unsigned char>(lower[i]);
          if (!folded || (c | 0x20u) - 'a' >= 26u) continue;
          lower[i] = static_cast<char>(c | 0x20u);
          bits[i] = 0x20;
        }
        tests.push_back(bits.find('\x20') == std::string::npos
                            ? "::std::memcmp(p + " + std::to_string(at) + ", " +
                                  cpp_literal(lower) + ", " +
                                  std::to_string(piece) + ") == 0"
                            : "folded_equal<" + std::to_string(piece) +
                                  ">(p + " + std::to_string(at) + ", " +
                                  cpp_literal(lower) + ", " +
                                  cpp_literal(bits) + ")");
      }
      return;
    }
    for (std::size_t i = 1; i < text.size(); ++i) {
      const unsigned c = static_cast<unsigned char>(text[i]);
      const bool letter = (c | 0x20u) >= 'a' && (c | 0x20u) <= 'z';
      const std::string at = "byte_at(p + " + std::to_string(i) + ")";
      tests.push_back(folded && letter ? "(" + at + " | 0x20u) == " +
                                             std::to_string(c | 0x20u)
                                       : at + " == " + std::to_string(c));
    }
  }

  // The test that no word goes on at `where`, by the byte there.
  static std::string no_word_at(const std::string& where) {
    return "(" + where + " == end || t.wordBytes[byte_at(" + where + ")] == 0)";
  }
  // The test that `byte` is one of `set`, by its ranges.
  static std::string byte_in(const ByteSet& set, const std::string& byte) {
    std::vector<std::string> ranges;
    for (unsigned lo = 0; lo < 256; ++lo) {
      if (!set.has(lo)) continue;
      unsigned hi = lo;
      while (hi < 255 && set.has(hi + 1)) ++hi;
      std::vector<std::string> bounds;
      if (lo > 0) bounds.push_back(byte + " >= " + std::to_string(lo));
      if (hi < 255) bounds.push_back(byte + " <= " + std::to_string(hi));
      ranges.push_back(lo == hi             ? byte + " == " + std::to_string(lo)
                       : bounds.empty()     ? "true"
                       : bounds.size() == 1 ? bounds.front()
                                            : "(" + all_of(bounds) + ")");
      lo = hi;
    }
    std::string test;
    for (const std::string& range : ranges)
      test += (test.empty() ? "" : " || ") + range;
    return ranges.size() > 1 ? "(" + test + ")" : test;
  }
  // Where the word class reaches past ASCII, a byte past it at `where` is a
  // scalar's: the walk reads the token `tests` have read so far.
  void walk_before_wide(std::vector<std::string> tests,
                        const std::string& where) {
    if (_p.wordRanges.empty() && !_p.wordInvalid) return;
    tests.push_back(where + " != end");
    tests.push_back("byte_at(" + where + ") >= 0x80");
    line("        if (", all_of(tests), ") return Token{p, kLexWalk};");
  }

  // Whether the literal's bytes lead from the first state to this spelling.
  bool spells_literal(const WordPath& path, const Spelling& spelling) const {
    const auto [length, end, id] = spelling;
    if (id == kNoToken) return false;
    const auto& term = _cfg.terminals[id];
    if (term.text.size() != length) return false;
    auto state = path.first;
    for (const unsigned char c : term.text.substr(1)) {
      const auto to = _p.transition(state, c);
      if (term.folded && (c >= 0x80 || ((c | 0x20u) - 'a' < 26u &&
                                        _p.transition(state, c ^ 0x20) != to)))
        return false;
      state = to;
    }
    return state == end;
  }

  // Scan past the first byte, continuing from the watched boundary when
  // reached.
  void opening_run(std::size_t run, std::string_view indent) {
    line(indent, "const char* e = run", run, "(m.t.runSets + ", run * 256,
         ", p + 1, m.mark);");
    line(indent, "if (e == m.mark) [[unlikely]] e = m.run_on(", run, ", e);");
  }

  // A first byte then a run: what a text of `spelled` reads where the run
  // spells it, the pattern otherwise.
  void word(const WordPath& path) {
    // A run that holds every byte of a word it can stop before ends where no
    // word goes on; before a byte it leaves to the walk, it stops at none.
    bool guarded = false;
    for (unsigned b = 0; b < 256; ++b)
      guarded =
          guarded || (_p.wordBytes[b] != 0 && !_p.runBytes[path.run].has(b) &&
                      !path.walked.has(b));
    opening_run(path.run, "        ");
    if (path.walked.any())
      line("        if (e != end && ", byte_in(path.walked, "byte_at(e)"),
           ") return Token{p, kLexWalk};");
    if (std::ranges::all_of(path.spelled, [&](const Spelling& s) {
          return spells_literal(path, s);
        })) {
      // Each literal by its length and bytes.
      for (const Spelling& spelling : path.spelled) {
        const Terminal& term = _cfg.terminals[spelling.terminal];
        std::vector<std::string> tests{"e - p == " +
                                       std::to_string(term.text.size())};
        spells(term.text, term.folded, tests);
        if (guarded) {
          walk_before_wide(tests, "e");
          tests.push_back(no_word_at("e"));
        }
        line("        if (", all_of(tests), ") {");
        give(spelling.terminal, "e", "          ");
        line("        }");
      }
    } else {
      std::map<std::uint16_t, std::vector<std::uint16_t>> ends;
      std::set<std::uint16_t> lengths;
      for (const auto& s : path.spelled) {
        lengths.insert(s.length);
        ends[s.terminal].push_back(s.state);
      }
      line("        switch (e - p) {");
      line(cases(lengths, "          "), " {");
      line("          ::std::uint16_t state = ", path.first, ";");
      line(
          "          for (const char* at = p + 1; at != e; ++at) state = "
          "t.transition(state, t.byteClass[byte_at(at)]);");
      line("          switch (state) {");
      for (const auto& [terminal, states] : ends) {
        line(cases(states, "            "));
        if (terminal == kNoToken)
          line("              return Token{p, kLexWalk};");
        else {
          if (guarded) {
            walk_before_wide({}, "e");
            line("              if (!", no_word_at("e"), ") break;");
          }
          give(terminal, "e", "              ");
        }
      }
      line("            default: break;");
      line("          }");
      line("          break;\n        }");
      line("          default: break;");
      line("        }");
    }
    give(path.terminal, "e", "        ");
  }

  // The longest of `list` the text spells, else no token. Where the text
  // ends before the longest, the walk reads it and notes the end.
  void literals(const std::vector<std::uint16_t>& list) {
    for (const std::uint16_t literal : list) {
      const Terminal& term = _cfg.terminals[literal];
      const std::string length = std::to_string(term.text.size());
      std::vector<std::string> tests;
      if (term.text.size() > 1) tests.push_back("end - p >= " + length);
      spells(term.text, term.folded, tests);
      if (term.word) {
        walk_before_wide(tests, "p + " + length);
        tests.push_back(no_word_at("p + " + length));
      }
      if (tests.empty()) {
        give(literal, "p + " + length, "        ");
        return;
      }
      line("        if (", all_of(tests), ") {");
      give(literal, "p + " + length, "          ");
      line("        }");
    }
    if (const std::size_t longest = _cfg.terminals[list.front()].text.size();
        longest > 1)
      line("        if (end - p < ", longest, ") break;");
    line("        return token(begin, p, ", _p.terminalElement.size(), ");");
  }

  // How `state` reads in `mode`: what ends there, and whether a terminal of
  // the mode can end in it or past it.
  [[nodiscard]] std::uint16_t win(std::uint16_t mode,
                                  std::uint32_t state) const {
    return _p.win(mode, _p.lexAccept[state]);
  }
  [[nodiscard]] bool onward(std::uint16_t mode, std::uint32_t state) const {
    return lex_continues(_p.lexOnward.data() + _p.onwardOf[mode], state);
  }
  // Whether the byte that leads to `state` is a token alone.
  [[nodiscard]] bool alone(std::uint16_t mode, std::uint32_t state) const {
    return win(mode, state) < kWinNone && !onward(mode, state);
  }
  [[nodiscard]] bool lives(std::uint16_t mode, std::uint32_t state) const {
    return state != 0 && (win(mode, state) != kWinNone || onward(mode, state));
  }

  // The terminal the matcher reads from `state` in `mode` by the entry that
  // reads all its ends, where no other one can end there or past it; none
  // otherwise.
  [[nodiscard]] std::uint16_t matched_alone(std::uint16_t mode,
                                            std::uint32_t state) const {
    const std::uint16_t ends = win(mode, state);
    if (ends <= kWinNone) return kNoToken;
    const LexResolution& r = _p.resolutions[ends & ~kWinResolved];
    const std::uint16_t terminal = r.token;
    if (r.test != LexTest::match || _matchedBy[terminal] != r.waits)
      return kNoToken;
    const std::size_t words = (_p.terminalElement.size() + 63) / 64;
    const std::uint64_t* const reach =
        _p.terminalSets.data() + std::size_t{_p.lexReachOf[state]} * words;
    const auto& allowed = _p.modeTerminals[mode].words();
    for (std::size_t w = 0; w < words; ++w)
      if ((reach[w] & allowed[w]) !=
          (w == terminal / 64u ? std::uint64_t{1} << (terminal % 64u) : 0))
        return kNoToken;
    return terminal;
  }

  // Scan the opening run and recognize a final successor before entering the
  // DFA walk. From a state a trivia may be read from, what goes on and the
  // watched stop are left to the reader that drops trivia.
  void step(std::uint16_t mode, std::uint32_t state) {
    const auto ends = win(mode, state);
    const bool trivia = _p.lexTrivia[state];
    const std::string walk =
        trivia ? "return Token{p, kLexWalk};"
               : "return m.walk(p, mode, " + std::to_string(state) + ", e);";
    const auto run = onward(mode, state) ? _p.lexRun[state] : 0;
    if (run)
      opening_run(run - 1, "  ");
    else
      line("  const char* const e = p + 1;");
    std::map<std::uint16_t, std::vector<unsigned>> next;
    if (ends <= kWinNone && onward(mode, state))
      for (unsigned b = 0; b < 256; ++b) {
        const auto to = _p.transition(state, b);
        auto action = kWinNone;
        if (!run || to != state) {
          if (alone(mode, to) &&
              (!trivia || trivia_of(win(mode, to)) == Trivia::none))
            action = win(mode, to);
          else if (ends < kWinNone && lives(mode, to))
            action = kNoToken;
        }
        next[action].push_back(b);
      }
    if (trivia) line("  if (e >= m.mark) ", walk);
    if (!next.empty() && (next.size() > 1 || !next.contains(kWinNone))) {
      auto largest = next.find(kWinNone);
      for (auto it = next.begin(); it != next.end(); ++it)
        if (largest == next.end() || it->second.size() > largest->second.size())
          largest = it;
      line(trivia ? "  switch (byte_at(e)) {"
                  : "  if (e != m.end) switch (byte_at(e)) {");
      for (const auto& [term, bytes] : next) {
        const auto label =
            term == largest->first ? "    default:" : cases(bytes, "    ");
        if (term == kWinNone)
          line(label, " break;");
        else if (term == kNoToken)
          line(label, " ", walk);
        else
          line(label, " return token(begin, e + 1, ", term, ");");
      }
      line("  }");
    }
    if (ends < kWinNone)
      line("  return token(begin, e, ", ends, ");");
    else {
      const bool match =
          ends != kWinNone &&
          _p.resolutions[ends & ~kWinResolved].test == LexTest::match;
      if (const auto terminal = matched_alone(mode, state);
          terminal != kNoToken) {
        line("  if (const char* r = m.match(",
             _p.resolutions[ends & ~kWinResolved].waits,
             ", p); r && r != p) return token(begin, r, ", terminal, ");");
      }
      line("  return m.walk", match ? "<true>" : "", "(p, mode, ", state,
           ", e);");
    }
  }

  // What `state` ends in `mode` short of the end of the text, where no end
  // test holds: a terminal, kWinNone for none, kNoToken where the walk tells.
  [[nodiscard]] std::uint16_t ends_short(std::uint16_t mode,
                                         std::uint32_t state,
                                         bool* lookahead = nullptr) const {
    std::uint16_t w = win(mode, state);
    while (w > kWinNone) {
      const LexResolution& r = _p.resolutions[w & ~kWinResolved];
      if (r.test != LexTest::eof) {
        if (r.test != LexTest::none || r.keyword || r.named || r.literal)
          return kNoToken;
        if (r.back != 0) {
          if (!lookahead || r.back != 1) return kNoToken;
          *lookahead = true;
        }
        return r.token == kNoToken ? kWinNone : r.token;
      }
      w = r.otherwise;
    }
    return w;
  }

  // The states the automaton reads as code from `first` in `mode` on, the
  // first `kOpeningStates` it reaches by ASCII bytes; none where `first`
  // itself ends a terminal by a test. From the others that do, the walk reads.
  [[nodiscard]] std::vector<std::uint32_t> automaton_states(
      std::uint16_t mode, std::uint32_t first) const {
    constexpr std::size_t kOpeningStates = 32;
    if (!onward(mode, first) || ends_short(mode, first) == kNoToken) return {};
    std::vector<std::uint32_t> states{first};
    std::set<std::uint32_t> seen{first};
    for (std::size_t i = 0; i < states.size(); ++i) {
      if (ends_short(mode, states[i]) == kNoToken) continue;
      for (unsigned b = 0; b < 0x80 && states.size() < kOpeningStates; ++b)
        if (const auto to = _p.transition(states[i], b);
            to != 0 && onward(mode, to) && seen.insert(to).second)
          states.push_back(to);
    }
    return states;
  }

  // The automaton through `states` as code: each state reads its run, then
  // the class of its next byte. At the watched stop, past the states written
  // and on a state that tests, the walk goes on from where it stands.
  void automaton(std::uint16_t mode, const std::vector<std::uint32_t>& states) {
    // The walk reads the token again where a trivia may come out, as `step`
    // leaves it, where a walk noted a stretch it read in vain, and past a
    // quiet span.
    static constexpr std::string_view kAgain = " return Token{p, kLexWalk};";
    const bool trivia = _p.lexTrivia[states.front()];
    const auto walk = [&](std::size_t i) {
      return trivia
                 ? std::string(kAgain)
                 : " { state = " + std::to_string(states[i]) + "; goto walk; }";
    };
    std::map<std::uint32_t, std::size_t> label;
    for (std::size_t i = 0; i < states.size(); ++i) label.emplace(states[i], i);
    const std::size_t nothing = _p.terminalElement.size();
    // A byte of each class.
    std::vector<unsigned> byteOf(*std::ranges::max_element(_p.byteClass) + 1u,
                                 256);
    for (unsigned b = 256; b-- > 0;) byteOf[_p.byteClass[b]] = b;
    // Per state, its next classes by what they do; the labels a step goes to,
    // `states.size()` for where it is done; the terminals it can end.
    std::vector<std::map<std::string, std::vector<unsigned>>> next(
        states.size());
    std::set<std::size_t> entered;
    std::set<std::uint16_t> ends;
    bool loops = false;
    for (std::size_t i = 0; i < states.size(); ++i) {
      const auto own = ends_short(mode, states[i]);
      if (own == kNoToken) continue;
      loops = loops || _p.lexRun[states[i]] != 0;
      if (own < kWinNone) ends.insert(own);
      for (unsigned c = 0; c < byteOf.size(); ++c) {
        const auto to = _p.transition(states[i], byteOf[c]);
        // A state past those written goes on in the walk, and so does one that
        // ends a terminal by a test at the end of the text.
        std::size_t goes = states.size();
        std::string action = " goto done;";
        if (const auto it = label.find(to); it != label.end()) {
          goes = it->second;
          loops = loops || goes <= i;
          action = " ++q; goto s" + std::to_string(goes) + ";";
        } else if (to != 0 && onward(mode, to)) {
          action = walk(i);
        } else if (to != 0) {
          // A final lookahead can end at q without a tie if nothing else ends
          // there.
          bool lookahead = false;
          const auto leaf =
              ends_short(mode, to, own == kWinNone ? &lookahead : nullptr);
          if (leaf == kNoToken) {
            action = walk(i);
          } else {
            action.clear();
            if (win(mode, to) > kWinNone)
              action = " if (q + 1 == m.end)" + walk(i);
            if (leaf < kWinNone) {
              action += lookahead ? " last = q;" : " last = q + 1;";
              action += " got = " + std::to_string(leaf) + ";";
              ends.insert(leaf);
            }
            action += " goto done;";
          }
        }
        if (action != walk(i)) entered.insert(goes);
        next[i][action].push_back(c);
      }
    }
    line("  const char* q = p + 1;");
    line("  [[maybe_unused]] const char* last = p;");
    line("  [[maybe_unused]] ::std::uint16_t got = ", nothing, ";");
    if (!trivia) line("  ::std::uint32_t state = ", states.front(), ";");
    if (loops) line("  if (m.noted()) [[unlikely]]", kAgain);
    for (std::size_t i = 0; i < states.size(); ++i) {
      if (entered.contains(i)) line("s", i, ":");
      if (next[i].empty()) {
        line(" ", walk(i));
        continue;
      }
      if (const auto run = _p.lexRun[states[i]]; run != 0)
        line("  q = run", run - 1, "(m.t.runSets + ", (run - 1) * 256,
             ", q, m.mark);");
      line("  if (q >= m.mark)", walk(i));
      if (const auto w = ends_short(mode, states[i]); w < kWinNone) {
        line("  last = q;");
        line("  got = ", w, ";");
      }
      auto largest = next[i].begin();
      for (auto it = next[i].begin(); it != next[i].end(); ++it)
        if (it->second.size() > largest->second.size()) largest = it;
      line("  switch (m.t.byteClass[byte_at(q)]) {");
      for (const auto& [action, classes] : next[i])
        if (action != largest->first) line(cases(classes, "    "), action);
      line("    default:", largest->first);
      line("  }");
    }
    if (entered.contains(states.size())) line("done:");
    if (loops) line("  if (q - last >= kQuietSpan)", kAgain);
    line("  switch (got) {");
    for (const std::uint16_t terminal : ends) {
      line("    case ", terminal, ":");
      give(terminal, "last", "      ");
    }
    line("    default: return token(begin, p, ", nothing, ");");
    line("  }");
    if (trivia) return;
    line("walk:");
    line("  if (m.noted() || q - last >= kQuietSpan)", kAgain);
    line("  return m.walk(p, mode, state, q, last, got);");
  }

  // The function reading a token from its first byte, which leads to `state` in
  // `mode`: by the automaton where `automaton_states` has it, else by its first
  // steps if `steps`, else none. Modes that read alike share it.
  std::optional<std::size_t> opening(std::uint16_t mode, std::uint32_t state,
                                     bool steps) {
    // The states written as code, over all openings.
    constexpr std::size_t kAutomatonStates = 2048;
    std::vector<std::uint32_t> states = automaton_states(mode, state);
    if (_automatonStates + states.size() > kAutomatonStates) states.clear();
    if (states.empty() && !steps) return std::nullopt;
    std::string lexer = std::exchange(_out, {});
    _within = Within::opening;
    if (states.empty())
      step(mode, state);
    else
      automaton(mode, states);
    _within = Within::loop;
    std::string body = std::exchange(_out, std::move(lexer));
    const auto [it, fresh] =
        _openings.try_emplace(std::move(body), _openings.size());
    if (fresh) {
      _openingBodies.push_back(&it->first);
      _automatonStates += states.size();
    }
    return it->second;
  }

  void openings() {
    for (std::size_t id = 0; id < _openingBodies.size(); ++id) {
      // Out of the lexer, which stays small enough to stand in the steps.
      line("CURSIV_NOINLINE inline Token open", id,
           "(Machine& m, const char* p, [[maybe_unused]] ::std::uint32_t mode) "
           "{");
      line(
          "  [[maybe_unused]] const auto begin = static_cast<TextOffset>(p - "
          "m.src);");
      _out += *_openingBodies[id];
      line("}");
      line("");
    }
  }

  // What a reader names of its machine: the tables, the end of the text and
  // the start of its token.
  void locals(std::string_view indent) {
    line(indent, "[[maybe_unused]] const Tables& t = m.t;");
    line(indent, "[[maybe_unused]] const char* const end = m.end;");
    line(indent,
         "[[maybe_unused]] const auto begin = static_cast<TextOffset>(p - "
         "m.src);");
  }

  // Emit the first-byte dispatch and return its empty arm and whether the
  // reader is inline.
  std::pair<std::uint16_t, bool> lexer() {
    static constexpr std::string_view kWalk =
        "        return Token{p, kLexWalk};\n";
    // What an arm reads: its code, or the function it goes on in.
    struct Arm {
      std::string callee, code;
      std::uint32_t word = kNone;
    };
    // Each arm once, by what it reads: a first-byte code, a token of one
    // byte, an opening, or nothing. One that walks is arm 0.
    std::map<std::uint64_t, std::uint16_t> armOf;
    std::vector<Arm> bodies;
    const auto arm = [&](std::uint64_t key, auto write) -> std::uint16_t {
      const auto [it, fresh] = armOf.try_emplace(key, 0);
      if (!fresh) return it->second;
      std::string outer = std::exchange(_out, {});
      Arm made{.callee = write(),
               .code = std::exchange(_out, std::move(outer))};
      if (made.code != kWalk) {
        if (bodies.size() + 2 == 0xFFFF)
          throw Refused("the terminals start in too many ways for one lexer");
        it->second = static_cast<std::uint16_t>(bodies.size() + 2);
        bodies.push_back(std::move(made));
      }
      return it->second;
    };
    // The arm that reads nothing is numbered once the others are: the last.
    std::vector<std::uint16_t> arms;
    Interned<std::vector<std::uint16_t>> rowOf(arms);
    std::vector<std::uint32_t> rowAt(_p.modeCount);
    bool skips = false;
    for (std::uint16_t mode = 0; mode < _p.modeCount; ++mode) {
      if (!_read[mode]) continue;
      std::vector<std::uint16_t> row(256);
      if (!_p.sections.empty() && _p.sections[mode].mode != kNoToken) {
        rowAt[mode] = rowOf.at(row);
        continue;
      }
      std::map<std::uint32_t, std::vector<unsigned>> byCode, byState;
      const auto* first = _p.lexFirst.data() + std::size_t{mode} * 256;
      for (unsigned b = 0; b < 256; ++b) {
        if (_p.modeSkips[mode] && _p.skipped.has(b)) {
          row[b] = 1;
          skips = true;
        } else if (first[b]) {
          byCode[first[b]].push_back(b);
        } else if (b < 0x80) {
          // A byte no terminal of the mode begins with reads as none of them.
          const auto to = _p.transition(1, b);
          if (lives(mode, to))
            byState[to].push_back(b);
          else if (win(mode, 1) == kWinNone)
            row[b] = kNoToken;
        }
      }
      for (const auto& [code, bytes] : byCode) {
        const auto at = code & kFirstIndex;
        const auto id = arm(code, [&] {
          if (code < kFirstWord) literals(_p.literalPaths[at]);
          return std::string();
        });
        if (code >= kFirstWord) bodies[id - 2].word = at;
        for (const unsigned b : bytes) row[b] = id;
      }
      // A byte that is a token alone gives it and one that begins a token
      // opens it; `full` reads a byte that may begin a trivia and is no token.
      for (const auto& [to, bytes] : byState) {
        std::uint16_t id = 0;
        if (alone(mode, to)) {
          const auto terminal = win(mode, to);
          id = arm(std::uint64_t{1} << 32 | terminal, [&] {
            give(terminal, "p + 1", "        ");
            return std::string();
          });
        } else if (const auto at =
                       opening(mode, to,
                               !_p.lexTrivia[to] ||
                                   (win(mode, to) < kWinNone &&
                                    trivia_of(win(mode, to)) == Trivia::none));
                   at.has_value()) {
          id = arm(std::uint64_t{2} << 32 | *at,
                   [&] { return "open" + std::to_string(*at); });
        }
        for (const unsigned b : bytes) row[b] = id;
      }
      rowAt[mode] = rowOf.at(row);
    }
    auto nothing = kNoToken;
    if (std::ranges::find(arms, kNoToken) != arms.end()) {
      nothing = arm(std::uint64_t{3} << 32, [&] {
        line("        return token(begin, p, ", _p.terminalElement.size(),
             ");");
        return std::string();
      });
      std::ranges::replace(arms, kNoToken, nothing);
    }
    if (skips && _p.resumed.any()) {
      std::array<std::uint8_t, 256> resumed;
      for (unsigned b = 0; b < resumed.size(); ++b)
        resumed[b] = _p.resumed.has(b);
      array("::std::uint8_t", "kResumed", resumed);
    }
    if (bodies.size() + 2 > 0x100)
      table("::std::uint16_t", "kLexArms", arms);
    else
      table("::std::uint8_t", "kLexArms",
            std::vector<std::uint8_t>(arms.begin(), arms.end()));
    array("::std::uint32_t", "kLexRow", rowAt);
    // The lexer stands in each step that reads a token while its copies hold
    // at most `kInlineArms` arms; it is called otherwise.
    constexpr std::size_t kInlineArms = 1024;
    std::set<std::uint16_t> reading;
    for (std::uint32_t s = 0; s < _p.states.size(); ++s)
      if (_p.states[s].reduce == kNone) reading.insert(_enters[s]);
    const std::size_t readers = reading.size();
    const bool inlined =
        readers != 0 && (bodies.size() + 2) * readers <= kInlineArms;
    // A word is read out of the switch; where the switch stands in the
    // steps, one that spells nothing or drops its token stays in it.
    const auto ignored = [&](auto t) {
      return trivia_of(t) == Trivia::ignored;
    };
    if (!inlined)
      line("Token lex(Machine& m, const char* p, ::std::uint32_t mode);");
    _within = inlined ? Within::loop : Within::word;
    for (Arm& body : bodies) {
      if (body.word == kNone) continue;
      const WordPath& path = _p.wordPaths[body.word];
      if (inlined && (path.spelled.empty() || ignored(path.terminal) ||
                      std::ranges::any_of(path.spelled, [&](const auto& x) {
                        return ignored(x.terminal);
                      }))) {
        std::string outer = std::exchange(_out, {});
        word(path);
        body.code = std::exchange(_out, std::move(outer));
        continue;
      }
      body.callee = "word" + std::to_string(body.word);
      line("CURSIV_NOINLINE inline Token ", body.callee,
           "(Machine& m, const char* p, [[maybe_unused]] ::std::uint32_t mode) "
           "{");
      locals("  ");
      word(path);
      line("}");
    }
    _within = Within::loop;
    // A fixed row can enter only the arms named by one of its first bytes.
    std::vector<std::vector<std::uint32_t>> rows;
    if (inlined) {
      rows.resize(bodies.size() + 2);
      for (std::size_t row = 0; row < arms.size(); row += 256) {
        for (const auto id : std::span(arms).subspan(row, 256))
          if (rows[id].empty() || rows[id].back() != row)
            rows[id].push_back(static_cast<std::uint32_t>(row));
      }
      line("template <::std::uint32_t Row = kNoStack>");
    }
    line(
        inlined ? "CURSIV_ALWAYS_INLINE" : "CURSIV_NOINLINE",
        " inline Token lex(Machine& m, const char* p, ::std::uint32_t mode) {");
    line("  const auto* const arms = kLexArms + ",
         inlined ? "(Row == kNoStack ? kLexRow[mode] : Row);"
                 : "kLexRow[mode];");
    line("  for (;;) {");
    line("    [[maybe_unused]] const char* const first = p;");
    line("    const char* const stop = m.mark;");
    if (skips) line("    while (p < stop && arms[byte_at(p)] == 1) ++p;");
    // The walk reads the bytes dropped where a byte may go on what they
    // began: one that is flagged, or the one behind the watched stop.
    const bool resumes = skips && _p.resumed.any();
    const char* const dropped =
        "return Token{first, kLexWalk | static_cast<::std::uint64_t>(p - "
        "first) << 32};";
    line("    if (p >= stop) {");
    if (resumes) line("      if (p != first && p != m.end) ", dropped);
    line("      return Token{p, kLexStop};");
    line("    }");
    if (resumes) line("    if (p != first && kResumed[byte_at(p)]) ", dropped);
    line("    switch (arms[byte_at(p)]) {");
    for (std::size_t id = 0; id < bodies.size(); ++id) {
      line("      case ", id + 2, ": {");
      if (inlined && rows[id + 2].size() != rowOf.size()) {
        append("        if constexpr (Row != kNoStack");
        for (const auto row : rows[id + 2])
          _out += " && Row != " + std::to_string(row);
        line(") __builtin_unreachable();");
      }
      // An arm that reads here loads what it names of the machine itself. A
      // called lexer goes on by a tail call: it keeps nothing across it.
      if (bodies[id].callee.empty()) {
        locals("        ");
        _out += bodies[id].code;
      } else if (inlined)
        line("        return ", bodies[id].callee, "(m, p, mode);");
      else
        line("        CURSIV_READ_WORD(", bodies[id].callee, ");");
      line("      }");
    }
    line("      case 0: break;");
    line("      default: __builtin_unreachable();");
    line("    }");
    line("    return Token{p, kLexWalk};");
    line("  }");
    line("}");
    line("");
    line(inlined ? "template <bool Keep, ::std::uint32_t Row = kNoStack>"
                 : "template <bool Keep>");
    line(
        "CURSIV_ALWAYS_INLINE inline Token full(Machine& m, const char* p, "
        "::std::uint32_t mode) {");
    line("  const Token x = ", inlined ? "lex<Row>" : "lex", "(m, p, mode);");
    line(
        "  if (x.terminal() >= kLexTrivia) [[unlikely]] return m.read_slow(x, "
        "mode, Keep, ",
        inlined ? "lex<>);" : "lex);");
    line("  return x;");
    line("}");
    line("");
    return {nothing, inlined};
  }

  // The step an expression names, a function over machine `M`.
  std::uint16_t step_of(const std::string& expression) {
    const auto [at, fresh] = _stepOf.try_emplace(
        expression, static_cast<std::uint16_t>(_steps.size()));
    if (fresh) {
      if (_steps.size() == 0xFFFF)
        throw Refused("the grammar takes too many kinds of steps");
      _steps.push_back(expression);
    }
    return at->second;
  }
  // The steps numbered alike in every language, in the order `run` names
  // them; one no cell names is written as `refuse`.
  static constexpr std::uint16_t kNewline = 0, kDedentAtEnd = 1, kTie = 2,
                                 kSplit = 5, kPass = 6, kReread = 7,
                                 kRetryTie = 8, kTiedArm = 9, kRivalArm = 10,
                                 kAcceptedWhole = 11;

  // The step that reduces a production with its record form and tests.
  std::string reduction_step(std::uint32_t production, bool held,
                             std::uint32_t reduction) {
    const Production& prod = _cfg.productions[production];
    const std::vector<PackedGoto>& gotos = _p.gotos[prod.lhs];
    unsigned form = 0;
    if (prod.rhs.empty()) form |= kReadsNothing;
    if (!gotos.empty() && _prefixes.singleGoto[prod.lhs]) {
      form |= kOneSite;
      if (held && _p.states[gotos.front().target].reduce != kNone)
        form |= kThenReduces;
    }
    if (held && gives_back(production)) form |= kGivesBack;
    if (held && _cfg.regions.size() > 1 && !prod.tests.empty() &&
        std::ranges::all_of(prod.tests, [](const Test& t) {
          return !t.unless && t.ahead.size() == 1 &&
                 t.ahead.front() == kEndOfInput;
        }))
      form |= kSettlesEnd;
    if (!prod.takes.empty()) form |= kTakes;
    // Sites that end a turn of a list: all, or some.
    if (_ends[prod.lhs].all.list != kNone)
      form |= kStays;
    else if ((form & kOneSite) == 0 && _ends[prod.lhs].some)
      form |= kMayStay;
    std::string step =
        "Drive<L>::template reduce_step<M, " +
        std::string(held ? "true, " : "false, ") + std::to_string(form) + ", " +
        std::to_string(recorded(prod) ? _p.shapes[production] : 0) +
        (held && tested(production)
             ? ", &holds" + std::to_string(production) + "<M>"
             : ", nullptr") +
        ", &kR" + std::to_string(reduction);
    if (prod.capture) step += ", -1";
    if (prod.opening)
      for (const auto& slot :
           std::views::reverse(_cfg.openings[prod.opening - 1]))
        if (slot.writes) step += ", " + std::to_string(slot.depth);
    return step + ">()";
  }
  // The turn of a list that a transition from `from` to `tail` ends: the
  // list's state and the `drops` frames over it, where that state is one.
  struct Turn {
    std::uint32_t list = kNone;
    std::uint32_t drops = 0;
  };
  // As the list of a turn: the stack tells it.
  static constexpr std::uint32_t kSomeList = kNone - 1;
  Turn turn_at(std::uint32_t from, std::uint32_t tail) {
    if (_tails[tail] == 0) return {};
    const auto [known, fresh] = _turns.try_emplace({from, tail});
    if (!fresh) return known->second;
    constexpr std::size_t kFewStates = 16;
    const std::uint32_t drops = _tails[tail] - 1;
    const auto under = _prefixes.ancestors(from, drops, kFewStates);
    if (under.size() == 1 && _p.states[under.front()].reduce == kNone)
      known->second = {under.front(), drops};
    return known->second;
  }
  // Whether a production closes a record at some call site.
  bool recorded(const Production& prod) const {
    const auto& entries = _p.siteEntries[prod.lhs];
    return !entries.empty() &&
           (prod.entry != kNone || entries.front() != kNone);
  }
  // Where state `s` only reduces a turn of a list, `L -> L ..`, with no
  // record, no test and no entry given: the frames it drops plus one.
  std::uint32_t tail_of(std::uint32_t s) const {
    const PackedState& state = _p.states[s];
    if (state.reduce == kNone || state.rereads() || s >= 1u << 24) return 0;
    const Production& prod = _cfg.productions[state.reduce];
    if (prod.rhs.size() < 2 || prod.rhs.size() > 0x100 ||
        prod.rhs[0] != nonterminal(prod.lhs) || prod.tested() || prod.implied ||
        prod.start || !prod.takes.empty() || recorded(prod))
      return 0;
    return static_cast<std::uint32_t>(prod.rhs.size() - 1);
  }
  // The cell of a step that reduces `production`: its value numbers the
  // reduction.
  Cell reduce_cell(std::uint32_t production, ReduceAs as) {
    const bool held = as != ReduceAs::noToken;
    auto& reduction = reached(production, held);
    auto& step = reduction.steps[static_cast<unsigned>(as)];
    if (step == kNoToken) {
      auto expression = reduction_step(production, held, reduction.number);
      if (as == ReduceAs::followed)
        expression = "&Drive<L>::template followed<M, " + expression + ">";
      step = step_of(expression);
    }
    return {.value = reduction.number, .step = step, .extra = kAnyGap};
  }

  // A step's expression, each step it names by the state it enters, `$state;`,
  // given its number.
  std::string entering(std::string expression) const {
    for (auto at = expression.find('$'); at != std::string::npos;
         at = expression.find('$', at)) {
      const auto end = expression.find(';', at);
      const auto state = std::stoul(expression.substr(at + 1, end - at - 1));
      expression.replace(at, end - at + 1, std::to_string(_enters[state]));
    }
    return expression;
  }

  // The step that enters state `s` with no token: a read written for its
  // mode, per state for its row, and for the cells of a row of few.
  std::uint16_t entered(std::uint32_t s) {
    constexpr std::size_t kFewCells = 3;
    _read[_p.states[s].mode] = true;
    std::string read =
        "Drive<L>::template read_step<M, " +
        std::string(_p.states[s].indents ? "true, " : "false, ") +
        std::to_string(_p.states[s].mode);
    if (_perState) {
      const Row& row = _rows[s];
      read += ", " + std::to_string(_bases[s]);
      if (row.cells.size() <= kFewCells) {
        read += ", " + std::to_string(_cells[row.otherwise].step);
        for (const Cell& cell : row.cells)
          read += ", " + std::to_string(cell.terminal) + ", " +
                  std::to_string(cell.step);
      }
    }
    return step_of(read + ">()");
  }

  // A cell no row holds, written once: its place among the cells.
  std::uint32_t loose(Cell cell) {
    cell.terminal = kNoToken;
    const auto [at, fresh] =
        _looseOf.try_emplace(cell, static_cast<std::uint32_t>(_cells.size()));
    if (fresh) _cells.push_back(cell);
    return at->second;
  }

  // The cell that shifts the token in hand: its shift goes on to the step
  // that enters the state reached, `$state;`, and per state knows that state
  // and its element. A turn of a list ended, its state stays.
  Cell shift_cell(std::uint32_t s, const PackedAction& action) {
    std::string shift =
        "Drive<L>::template shift_step<M" + shift_how(action) + ", ";
    if (const Turn turn = turn_at(s, action.value); turn.list != kNone) {
      shift += (_perState ? "$" + std::to_string(turn.list) + ";"
                          : std::to_string(entered(turn.list))) +
               ", " + engine("kInPlace") + ", " +
               (_perState ? std::to_string(_p.element(action.entry))
                          : engine("kNoStack")) +
               ", " + std::to_string(turn.drops);
    } else if (_perState) {
      shift += "$" + std::to_string(action.value) + ";, " +
               std::to_string(action.value) + ", " +
               std::to_string(_p.element(action.entry));
    } else {
      const std::uint32_t lone = _p.states[action.value].reduce;
      shift += std::to_string(lone == kNone
                                  ? entered(action.value)
                                  : reduce_cell(lone, ReduceAs::noToken).step);
    }
    return {.value = action.value,
            .terminal = action.terminal,
            .step = step_of(shift + ">()"),
            .element = static_cast<std::uint16_t>(_p.element(action.entry)),
            .extra = action.gap};
  }
  std::string shift_how(const PackedAction& action) const {
    static constexpr std::string_view kNestings[] = {"none", "indent", "dedent",
                                                     "open", "block",  "close"};
    return std::string(action.gap != kAnyGap ? ", true" : ", false") +
           ", Nesting::" +
           std::string(
               kNestings[static_cast<unsigned>(_cfg.nesting(action.terminal))]);
  }
  // The cell of one action of state `s`; `rows` names its row per mode.
  Cell action_cell(std::uint32_t s, const PackedAction& action,
                   const std::map<std::uint16_t, std::uint32_t>& rows) {
    switch (action.kind) {
      case PackedAction::Kind::shift:
        return shift_cell(s, action);
      case PackedAction::Kind::reduce: {
        Cell cell = reduce_cell(action.value, ReduceAs::held);
        cell.terminal = action.terminal;
        cell.extra = action.gap;
        return cell;
      }
      case PackedAction::Kind::accept:
        return {.terminal = action.terminal,
                .step = kAccepted,
                .extra = action.gap};
      case PackedAction::Kind::reread:
        break;
    }
    return {.value = rows.at(static_cast<std::uint16_t>(action.value)),
            .terminal = action.terminal,
            .step = kReread,
            .element = static_cast<std::uint16_t>(action.value)};
  }

  // An arm a run goes on from: `action` on the token in hand, read first as
  // the action's terminal where the arm is of tied or left-out terminals.
  enum class ArmToken { held, tied, rival };
  void arm(ArmToken source, const Cell& action) {
    if (source == ArmToken::held)
      _arms.push_back(action);
    else
      _arms.push_back(
          {.value = loose(action),
           .terminal = action.terminal,
           .step = source == ArmToken::tied ? kTiedArm : kRivalArm});
  }
  // The cell that stops a run on the arms from `first` on.
  Cell split_cell(std::uint16_t terminal, std::size_t first,
                  std::size_t rereads) const {
    const std::size_t count = _arms.size() - first;
    if (count > 0xFFFF)
      throw Refused("a state has too many actions on one token");
    return {.value = static_cast<std::uint32_t>(2 * _p.states.size() + first),
            .terminal = terminal,
            .step = kSplit,
            .element = static_cast<std::uint16_t>(count),
            .extra = static_cast<std::uint16_t>(rereads)};
  }

  // The rows of state `s`: what it does with the token in hand, by the ties
  // of the mode that read it.
  void rows_of(std::uint32_t s) {
    const PackedState& state = _p.states[s];
    if (state.reduce != kNone) return;
    const std::vector<PackedAction>& actions = state.actions;
    // A row per set of ties its modes tell apart, its own mode's first.
    std::vector<std::pair<Ties, std::uint32_t>> variants;
    std::map<std::uint16_t, std::uint32_t> rowOf;
    state.eachMode([&](std::uint16_t mode) {
      if (rowOf.contains(mode)) return;
      Ties ties = ties_of(state, mode);
      auto known = std::ranges::find(
          variants, ties, [](const auto& v) -> const Ties& { return v.first; });
      if (known == variants.end()) {
        std::uint32_t row = s;
        if (!variants.empty()) {
          row = static_cast<std::uint32_t>(_rows.size());
          _rows.emplace_back();
        }
        variants.emplace_back(std::move(ties), row);
        known = variants.end() - 1;
      }
      rowOf.emplace(mode, known->second);
    });
    if (state.mutedMode != kNoMode) {
      _muted = true;
      _rows[s].mutedRow = rowOf.at(state.mutedMode);
    }
    // The cells of the tokens it acts on. A cell of several actions stops the
    // run on arms: its actions, then its fallbacks: its implied tokens, the
    // actions of the terminals its fallback lexer left out, and that lexer.
    std::map<std::uint16_t, Cell> plain;
    std::map<std::uint32_t, std::vector<std::uint16_t>> reduces;
    const auto implies = [&](const PackedAction& a) {
      return a.kind == PackedAction::Kind::reduce &&
             _cfg.productions[a.value].implied;
    };
    const auto split_of = [&](std::span<const PackedAction> cell) {
      const std::size_t first = _arms.size();
      for (const PackedAction& a : cell.first(cell.size() - 1))
        arm(ArmToken::held, action_cell(s, a, rowOf));
      const std::size_t before = _arms.size();
      for (const auto rival : _p.retryTerminals[cell.back().rivals])
        for (const PackedAction& a : on(state, rival))
          arm(ArmToken::rival, action_cell(s, a, rowOf));
      const std::size_t rivals = _arms.size() - before;
      arm(ArmToken::held, action_cell(s, cell.back(), rowOf));
      const bool rereads = cell.back().kind == PackedAction::Kind::reread;
      const Cell split = split_cell(
          cell.front().terminal, first,
          std::ranges::count_if(cell, implies) + (rereads ? rivals + 1 : 0));
      if (rivals == 0) {
        prefix_predictions(_prefixes, _cfg, _p, s, split.value, cell, false);
        guard(split.value, cell);
      }
      return split;
    };
    for (std::size_t i = 0; i < actions.size();) {
      std::size_t end = i + 1;
      while (end != actions.size() &&
             actions[end].terminal == actions[i].terminal)
        ++end;
      const std::uint16_t terminal = actions[i].terminal;
      const auto cell = std::span(actions).subspan(i, end - i);
      const auto taken = cell.subspan(1);
      PackedAction lone = cell.front();
      // An action that only its gap may refuse, beside implied tokens, reads
      // that gap first: where the gap refuses the text, the implied tokens act.
      if (!taken.empty() && std::ranges::all_of(taken, implies) &&
          !implies(lone) && lone.gap != kAnyGap &&
          lone.kind != PackedAction::Kind::accept &&
          (lone.kind != PackedAction::Kind::reduce || !tested(lone.value))) {
        const std::uint32_t otherwise =
            loose(taken.size() == 1 ? action_cell(s, taken.front(), rowOf)
                                    : split_of(taken));
        const std::uint16_t gap = std::exchange(lone.gap, kAnyGap);
        Cell made = action_cell(s, lone, rowOf);
        made.extra = gap;
        made.step =
            step_of("&Drive<L>::template implied<M, " + _steps[made.step] +
                    ", " + std::to_string(otherwise) + ">");
        plain[terminal] = made;
      } else if (cell.size() > 1) {
        plain[terminal] = split_of(cell);
      } else if (actions[i].kind == PackedAction::Kind::reduce &&
                 actions[i].gap == kAnyGap) {
        reduces[actions[i].value].push_back(terminal);
      } else {
        plain[terminal] = action_cell(s, actions[i], rowOf);
      }
      i = end;
    }
    // The reduction most tokens take with no gap to read is the row's own:
    // it has no cell, and is taken where the state acts on the token.
    auto common = reduces.end();
    for (auto it = reduces.begin(); it != reduces.end(); ++it)
      if (it->second.size() >= 8 && (common == reduces.end() ||
                                     it->second.size() > common->second.size()))
        common = it;
    std::uint32_t otherwise = 0;
    for (auto it = reduces.begin(); it != reduces.end(); ++it) {
      if (it == common)
        otherwise = loose(reduce_cell(it->first, ReduceAs::followed));
      for (const std::uint16_t terminal : it->second)
        if (it != common || (_cfg.unread != 0 && terminal == _cfg.unread)) {
          auto cell = reduce_cell(it->first, ReduceAs::held);
          cell.terminal = terminal;
          plain[terminal] = cell;
        }
    }
    for (const std::uint16_t terminal : state.passes)
      plain[terminal] = {
          .value = otherwise, .terminal = terminal, .step = kPass};
    // Tied terminals try their ordinary actions before a matching terminal's
    // lexical fallback. A shared action can leave the terminal for a later
    // state.
    std::map<std::pair<std::vector<std::uint16_t>, bool>, TieCheck> branches;
    const auto retries_token = [&](std::uint16_t t) {
      const auto c = plain.find(t);
      return c != plain.end() && c->second.step == kSplit &&
             std::ranges::equal_range(actions, t, {}, &PackedAction::terminal)
                     .back()
                     .kind == PackedAction::Kind::reread;
    };
    const auto branch = [&](const std::vector<std::uint16_t>& terminals,
                            bool later) {
      const auto [it, fresh] = branches.try_emplace({terminals, later});
      if (fresh) {
        const std::size_t first = _arms.size();
        // Per action of the first terminal, how many consecutive terminals have
        // it.
        std::map<PackedAction::Key, std::size_t> shared;
        if (later) {
          for (const auto& a : on(state, terminals.front()))
            shared.try_emplace(a.key(_cfg), 1);
          for (std::size_t i = 1; i < terminals.size() && !shared.empty(); ++i)
            for (const auto& a : on(state, terminals[i])) {
              const auto hit = shared.find(a.key(_cfg));
              if (hit != shared.end() && hit->second == i) ++hit->second;
            }
        }
        const auto common = [&](const PackedAction& a) {
          if (shared.empty()) return false;
          const auto hit = shared.find(a.key(_cfg));
          return hit != shared.end() && hit->second == terminals.size();
        };
        // The ordinary arms, then the implied tokens as fallbacks.
        std::vector<PackedAction> taken;
        for (const bool fallback : {false, true}) {
          if (!shared.empty())
            for (const PackedAction& a : on(state, terminals.front()))
              if (common(a) && implies(a) == fallback) {
                arm(ArmToken::held, action_cell(s, a, rowOf));
                taken.push_back(a);
              }
          for (const auto t : terminals)
            for (const PackedAction& a : on(state, t))
              if (!common(a) && implies(a) == fallback) {
                arm(ArmToken::tied, action_cell(s, a, rowOf));
                taken.push_back(a);
              }
        }
        std::vector<std::uint16_t> retries;
        for (const auto t : terminals)
          if (retries_token(t)) retries.push_back(t);
        if (retries.size() == terminals.size()) {
          arm(ArmToken::held, {.value = s, .step = kRetryTie});
        } else if (!retries.empty()) {
          const auto list = _lists.at(retries);
          arm(ArmToken::held,
              {.value = s,
               .terminal = static_cast<std::uint16_t>(retries.size()),
               .step = step_of("&Drive<L>::template select_tied<M>"),
               .element = static_cast<std::uint16_t>(list),
               .extra = static_cast<std::uint16_t>(list >> 16)});
        }
        const Cell split = split_cell(
            0, first,
            std::ranges::count_if(taken, implies) + (retries.empty() ? 0 : 1));
        if (retries.empty())
          prefix_predictions(_prefixes, _cfg, _p, s, split.value, taken, true);
        it->second = {split.value, split.element, split.extra,
                      0,           TieCheck::row, 0};
      }
      return it->second;
    };
    const bool dedents =
        _cfg.dedent != 0 &&
        std::ranges::any_of(actions, [&](const PackedAction& a) {
          return a.terminal == _cfg.dedent;
        });
    for (const auto& [ties, row] : variants) {
      std::map<std::uint16_t, Cell> cells = plain;
      // A cell that asks of the token stands before what its terminal held.
      const auto ask = [&](std::uint16_t terminal, std::uint16_t asking,
                           std::size_t operand) {
        const auto held = cells.find(terminal);
        cells[terminal] = {
            .value = held == cells.end() ? otherwise : loose(held->second),
            .terminal = terminal,
            .step = asking,
            .element = static_cast<std::uint16_t>(operand),
            .extra = static_cast<std::uint16_t>(operand >> 16)};
      };
      const auto check = [&](TieCheck made) {
        _ties.push_back(made);
        return _ties.size() - 1;
      };
      // The last asked comes first here. Where the matcher read the token,
      // the terminals the state acts on that rank alike may read its text too.
      for (auto group = ties.matched.rbegin(); group != ties.matched.rend();
           ++group) {
        const auto& [rank, alike] = *group;
        const bool rereads = std::ranges::any_of(alike, retries_token);
        const bool ranked =
            std::ranges::any_of(alike, [&](auto t) { return _p.mixed[t]; });
        std::map<std::uint32_t, std::size_t> checks;
        for (const auto terminal : alike) {
          std::vector<std::uint16_t> peers;
          std::size_t refused = 0;
          if (!rereads) {
            for (const auto other : alike) {
              if (other != terminal && _p.solo[other] != kNoMode &&
                  !_p.firstClasses[terminal].intersects(
                      _p.firstClasses[other])) {
                // Recovery keeps the first refused arm and their common prefix.
                if (refused >= 2) continue;
                refused += on(state, other).size();
              }
              peers.push_back(other);
            }
          }
          TieCheck tied = branch(rereads ? alike : peers, false);
          tied.kind = ranked ? TieCheck::ranked : TieCheck::grouped;
          if (ranked) tied.test = rank;
          const auto [it, fresh] = checks.try_emplace(tied.first, _ties.size());
          if (fresh) check(tied);
          _matchTied.insert(terminal);
          ask(terminal, kTie, it->second);
        }
      }
      for (const auto& [id, later] : ties.dfa | std::views::reverse) {
        const Packed::Tie& tied = _p.ties[id];
        TieCheck made = branch(tied.terminals, later);
        made.test = tied.row;
        if (tied.row == kNone) {
          made.kind = TieCheck::alike;
          std::vector<std::uint16_t> read;
          for (const auto t : std::span(tied.terminals).subspan(1))
            if (reads(state, t)) read.push_back(t);
          made.test = _lists.at(read);
          made.n = static_cast<std::uint16_t>(read.size());
        }
        ask(tied.terminals.front(), kTie, check(made));
      }
      if (dedents) ask(kEndOfInput, kDedentAtEnd, row);
      if (_cfg.newline != 0) ask(_cfg.newline, kNewline, 0);
      Row& made = _rows[row];
      made.otherwise = otherwise;
      for (const auto& [terminal, cell] : cells) made.cells.push_back(cell);
    }
    if (state.again != kNoMode) {
      _agains.push_back({s, rowOf.at(state.again), _lists.at(state.tested),
                         static_cast<std::uint16_t>(state.tested.size()),
                         state.again});
    }
  }

  // A state that only reduces is entered by its reduction: with no token
  // where a shift or a reduction made with none leads to it, with one in
  // hand where a reduction made with one does. Entered otherwise, it refuses.
  void lone_states() {
    const auto enter = [&](std::uint32_t state, bool held) {
      if (const std::uint32_t lone = _p.states[state].reduce; lone != kNone)
        reached(lone, held);
    };
    enter(0, false);
    // A condition starts with the caller's lookahead already in hand.
    for (const std::uint32_t reads : _p.conditions) enter(reads, true);
    for (const PackedState& state : _p.states)
      for (const PackedAction& action : state.actions)
        if (action.kind == PackedAction::Kind::shift)
          enter(action.value, false);
    std::vector<std::array<std::array<bool, 2>, 2>> followed(_p.gotos.size());
    for (std::size_t r = 0; r < _reduces.size(); ++r) {
      const auto [production, held] = _reduces[r];
      const Production& prod = _cfg.productions[production];
      const bool gives = !held || gives_back(production);
      if (std::exchange(followed[prod.lhs][held][gives], true)) continue;
      for (const PackedGoto& site : _p.gotos[prod.lhs]) {
        if (gives || _p.states[site.target].rereads())
          enter(site.target, false);
        if (held) enter(site.target, true);
      }
    }
    for (std::uint32_t s = 0; s < _p.states.size(); ++s) {
      const std::uint32_t lone = _p.states[s].reduce;
      if (lone == kNone) continue;
      _enters[s] = kRefuse;
      if (_reduced[lone].reached[false])
        _enters[s] = reduce_cell(lone, ReduceAs::noToken).step;
      if (_reduced[lone].reached[true])
        _rows[s].otherwise = loose(reduce_cell(lone, ReduceAs::held));
    }
  }

  // Rows of ascending columns laid over one array, no two on one slot: per
  // row its offset, and in `width` the slots used. A row of no column stands
  // past the last slot.
  static std::vector<std::uint32_t> comb(
      const std::vector<std::vector<std::uint32_t>>& rows, std::size_t& width) {
    std::vector<std::uint32_t> order;
    for (std::uint32_t r = 0; r < rows.size(); ++r)
      if (!rows[r].empty()) order.push_back(r);
    std::ranges::stable_sort(order, std::greater{},
                             [&](std::uint32_t r) { return rows[r].size(); });
    // The slots used, a bit each.
    std::vector<std::uint64_t> used;
    const auto test = [](const std::vector<std::uint64_t>& bits,
                         std::size_t at) {
      return at / 64 < bits.size() && ((bits[at / 64] >> (at % 64)) & 1) != 0;
    };
    const auto set = [](std::vector<std::uint64_t>& bits, std::size_t at) {
      if (at / 64 >= bits.size()) bits.resize(at / 64 + 1);
      bits[at / 64] |= std::uint64_t{1} << (at % 64);
    };
    // The 64 slots from `at` on.
    const auto window = [&](std::size_t at) {
      const std::size_t word = at / 64, shift = at % 64;
      std::uint64_t bits = word < used.size() ? used[word] >> shift : 0;
      if (shift != 0 && word + 1 < used.size())
        bits |= used[word + 1] << (64 - shift);
      return bits;
    };
    // Rows of the same columns go where the last of them could not: slots
    // are only ever taken.
    std::map<std::vector<std::uint32_t>, std::size_t> next;
    std::vector<std::uint32_t> base(rows.size(), 0);
    std::size_t lowest = 0;
    width = 0;
    for (const std::uint32_t r : order) {
      const std::vector<std::uint32_t>& columns = rows[r];
      const std::uint32_t first = columns.front();
      std::size_t& from = next[columns];
      std::size_t at = std::max(from, lowest > first ? lowest - first : 0);
      // The places from `at` on, 64 at a time: one stays open while the slot
      // of each column there is free.
      for (;; at += 64) {
        std::uint64_t open = ~std::uint64_t{0};
        for (auto c = columns.begin(); open != 0 && c != columns.end(); ++c)
          open &= ~window(at + *c);
        if (open != 0) {
          at += static_cast<std::size_t>(std::countr_zero(open));
          break;
        }
      }
      for (const std::uint32_t c : columns) set(used, at + c);
      from = at + 1;
      base[r] = static_cast<std::uint32_t>(at);
      width = std::max(width, at + columns.back() + 1);
      while (test(used, lowest)) ++lowest;
    }
    for (std::uint32_t r = 0; r < rows.size(); ++r)
      if (rows[r].empty()) base[r] = static_cast<std::uint32_t>(width);
    return base;
  }

  // The cells: loose ones, the rows laid over a comb, then the arms. A row
  // holds its `otherwise` at its base and the cell of terminal `t` after `t`
  // more; rows that act alike share slots, and a slot no row takes refuses.
  void pack() {
    _looseOf.clear();
    const std::size_t nterms = _cfg.terminals.size();
    const auto key = [&](std::uint32_t row) {
      return std::tie(_rows[row].otherwise, _rows[row].cells);
    };
    const auto before = [&](std::uint32_t a, std::uint32_t b) {
      return key(a) < key(b);
    };
    std::set<std::uint32_t, decltype(before)> known(before);
    std::vector<std::uint32_t> same(_rows.size());
    std::vector<std::vector<std::uint32_t>> columns(_rows.size());
    for (std::uint32_t r = 0; r < _rows.size(); ++r) {
      same[r] = *known.insert(r).first;
      if (same[r] != r) continue;
      columns[r].push_back(0);
      for (const Cell& cell : _rows[r].cells)
        columns[r].push_back(cell.terminal + 1u);
    }
    std::size_t width = 0;
    const std::vector<std::uint32_t> bases = comb(columns, width);
    const std::size_t rowsAt = _cells.size();
    _armsAt = rowsAt + width + nterms + 2;
    _cells.reserve(_armsAt + _arms.size());
    _cells.resize(_armsAt, Cell{.step = kRefuse});
    for (std::uint32_t r = 0; r < _rows.size(); ++r) {
      _bases.push_back(static_cast<std::uint32_t>(rowsAt + bases[same[r]]));
      if (same[r] != r) continue;
      _cells[_bases[r]] = _cells[_rows[r].otherwise];
      for (const Cell& cell : _rows[r].cells)
        _cells[_bases[r] + 1 + cell.terminal] = cell;
    }
    _cells.insert(_cells.end(), _arms.begin(), _arms.end());
    std::array<bool, kRivalArm + 1> named{};
    for (const Cell& cell : _cells)
      if (cell.step < named.size()) named[cell.step] = true;
    for (std::uint16_t step = 0; step < named.size(); ++step)
      if (!named[step]) _steps[step] = _steps[kRefuse];
  }

  // A tie check as the code and the tables write it.
  static std::string tie_check(const TieCheck& check) {
    static constexpr std::string_view kKinds[] = {"row", "alike", "grouped",
                                                  "ranked"};
    return engine("TieCheck{") + std::to_string(check.first) + "," +
           std::to_string(check.count) + "," + std::to_string(check.rereads) +
           "," + std::to_string(check.test) + "," + engine("TieCheck::") +
           std::string(kKinds[check.kind]) + "," + std::to_string(check.n) +
           "}";
  }

  // A cell of three fields as the word a table holds.
  static std::uint64_t cell_word(std::uint32_t low, std::uint16_t mid,
                                 std::uint16_t high) {
    return low | std::uint64_t{mid} << 32 | std::uint64_t{high} << 48;
  }

  // The goto columns read directly, each a word per state: the most used, in
  // as much room as the packed gotos take or one column, up to 32 KiB.
  std::vector<std::uint32_t> goto_columns(std::span<const std::uint64_t> words,
                                          std::span<const std::uint32_t> bases,
                                          std::uint32_t columnCount) {
    constexpr std::size_t kMaxWords = 8192;
    const std::size_t budget = std::min(
        kMaxWords,
        std::max(bases.size(), words.size_bytes() / sizeof(std::uint32_t)));
    if (bases.empty() || bases.size() > budget) return {};
    const std::size_t limit = budget / bases.size();
    std::vector<std::uint32_t> candidates;
    for (std::uint32_t nt = 0; nt < _p.gotos.size(); ++nt)
      if (!_prefixes.singleGoto[nt]) candidates.push_back(nt);
    std::stable_sort(candidates.begin(), candidates.end(), [&](auto a, auto b) {
      return _p.gotos[a].size() > _p.gotos[b].size();
    });
    const GotoCells packed{words.data()};
    std::vector<bool> tried(columnCount);
    std::vector<std::uint32_t> selected;
    for (const auto nt : candidates) {
      const std::uint32_t column = _gotoColumn[nt];
      if (selected.size() == limit) break;
      if (tried[column]) continue;
      tried[column] = true;
      const auto cell = [&](const PackedGoto& site) {
        return packed[bases[site.from] + column];
      };
      const auto fits = [](const GotoCell& c) {
        return c.target <= 0xFF && c.enter <= 0xFF && c.row <= 0xFFFF &&
               c.site == 0 && c.tail == 0 && c.back == 0;
      };
      // A column used only with a held token keeps its packed gotos.
      const auto enters = [](const GotoCell& c) { return c.enter != kRefuse; };
      if (!std::ranges::all_of(_p.gotos[nt], fits, cell) ||
          !std::ranges::any_of(_p.gotos[nt], enters, cell))
        continue;
      std::vector<std::uint32_t> direct(bases.size());
      for (const PackedGoto& site : _p.gotos[nt]) {
        const GotoCell c = cell(site);
        direct[site.from] =
            c.target | std::uint32_t{c.enter} << 8 | c.row << 16;
      }
      table("::std::uint32_t", "kLrGoto" + std::to_string(column), direct);
      selected.push_back(column);
    }
    return selected;
  }

  // The tables of the steps, with the goto columns read directly.
  std::vector<std::uint32_t> transitions() {
    const std::size_t nterms = _cfg.terminals.size();
    const auto word = [](const Cell& cell) {
      return cell_word(cell.value, cell.terminal, cell.step);
    };
    table("::std::uint64_t", "kLrCells", std::views::transform(_cells, word),
          12);
    table("::std::uint32_t", "kLrOperands",
          std::views::transform(_cells, &Cell::wide));
    std::vector<std::string> values;
    table("::std::uint32_t", "kLrRows", _bases);
    table("::std::uint16_t", "kLrEnters", _enters);
    // Per state that only reduces, its reduction.
    const auto reductionOf = [&](const PackedState& state) {
      return state.reduce == kNone || _reduced[state.reduce].number == kNone
                 ? 0
                 : static_cast<std::uint16_t>(_reduced[state.reduce].number);
    };
    table("::std::uint16_t", "kLrReductionOf",
          std::views::transform(_p.states, reductionOf));

    // Per nonterminal, where it leads from each state it is reduced over.
    using Lead = std::pair<std::uint32_t, std::array<std::uint64_t, 2>>;
    std::vector<std::vector<Lead>> ledFrom(_p.gotos.size());
    for (std::uint32_t nt = 0; nt < _p.gotos.size(); ++nt) {
      if (_prefixes.singleGoto[nt]) continue;
      const std::vector<std::uint32_t>& sites = _p.siteEntries[nt];
      for (const PackedGoto& site : _p.gotos[nt]) {
        const auto id = static_cast<std::uint16_t>(
            std::ranges::lower_bound(sites, site.entry) - sites.begin());
        const Turn turn = turn_at(site.from, site.target);
        const std::uint32_t to = turn.list != kNone ? turn.list : site.target;
        const std::uint64_t tail =
            turn.list != kNone ? site.target << 8 | (turn.drops + 1) : 0;
        ledFrom[nt].emplace_back(
            site.from,
            std::array<std::uint64_t, 2>{
                cell_word(
                    to, _enters[to],
                    id | (_p.states[to].rereads() ? GotoCell::kRereads : 0)),
                _bases[to] | tail << 32});
      }
      std::ranges::sort(ledFrom[nt]);
    }
    // Nonterminals that lead alike share the column of the first of them.
    const auto before = [&](std::uint32_t a, std::uint32_t b) {
      return ledFrom[a] < ledFrom[b];
    };
    std::set<std::uint32_t, decltype(before)> alike(before);
    std::vector<std::uint32_t> first(ledFrom.size(), kNone);
    for (std::uint32_t nt = 0; nt < ledFrom.size(); ++nt) {
      if (ledFrom[nt].empty()) continue;
      first[nt] = *alike.insert(nt).first;
      if (first[nt] != nt) ledFrom[nt] = {};
    }
    // Per state, its columns and where they lead; columns are numbered in
    // the order the states first hold them.
    std::vector<std::vector<Lead>> leads(_p.states.size());
    for (std::uint32_t nt = 0; nt < ledFrom.size(); ++nt) {
      for (const auto& [from, cell] : ledFrom[nt])
        leads[from].emplace_back(nt, cell);
      ledFrom[nt] = {};
    }
    std::vector<std::uint32_t> columnOf(ledFrom.size(), kNone);
    std::uint32_t columnCount = 0;
    for (std::vector<Lead>& lead : leads) {
      for (auto& [nt, cell] : lead) {
        if (columnOf[nt] == kNone) columnOf[nt] = columnCount++;
        nt = columnOf[nt];
      }
      std::ranges::sort(lead);
    }
    _gotoColumn.assign(ledFrom.size(), 0);
    for (std::uint32_t nt = 0; nt < ledFrom.size(); ++nt)
      if (first[nt] != kNone) _gotoColumn[nt] = columnOf[first[nt]];
    std::map<std::vector<Lead>, std::uint32_t> led;
    std::vector<std::uint32_t> like(leads.size());
    std::vector<std::vector<std::uint32_t>> columns(leads.size());
    std::size_t width = 0;
    for (std::uint32_t s = 0; s < leads.size(); ++s) {
      like[s] = led.try_emplace(leads[s], s).first->second;
      if (like[s] == s)
        for (const auto& [column, cell] : leads[s])
          columns[s].push_back(column);
    }
    const std::vector<std::uint32_t> gotoBases = comb(columns, width);
    std::vector<std::uint64_t> words(2 * std::max<std::size_t>(width, 1));
    for (std::uint32_t s = 0; s < leads.size(); ++s)
      if (like[s] == s)
        for (const auto& [column, cell] : leads[s])
          std::ranges::copy(cell, words.begin() + 2 * (gotoBases[s] + column));
    table("::std::uint64_t", "kLrGotos", words, 12);
    std::vector<std::uint32_t> gotoBase;
    for (std::uint32_t s = 0; s < leads.size(); ++s)
      gotoBase.push_back(gotoBases[like[s]]);
    table("::std::uint32_t", "kLrGotoBase", gotoBase);
    const auto gotoColumns = goto_columns(words, gotoBase, columnCount);

    values.clear();
    for (const TieCheck& check : _ties) values.push_back(tie_check(check));
    table(engine("TieCheck"), "kLrTieChecks", values, 4, "{}");
    // Per terminal, how an arm reads a token as it.
    std::map<std::uint16_t, std::vector<std::uint32_t>> tiesOf;
    for (std::uint32_t tie = 0; tie < _p.ties.size(); ++tie)
      for (const std::uint16_t terminal : _p.ties[tie].terminals)
        if (_matchTied.contains(terminal)) tiesOf[terminal].push_back(tie);
    values.clear();
    for (std::size_t t = 0; t < nterms; ++t) {
      const auto terminal = static_cast<std::uint16_t>(t);
      const std::size_t at = _words.size();
      if (const auto of = tiesOf.find(terminal); of != tiesOf.end())
        for (const std::uint32_t tie : of->second) {
          const Packed::Tie& tied = _p.ties[tie];
          if (tied.row == kNone || tied.terminals.front() == terminal) continue;
          if (tied.row > 0xFFFF)
            throw Refused("the grammar has too many ties of terminals");
          _words.push_back(tied.terminals.front());
          _words.push_back(static_cast<std::uint16_t>(tied.row));
        }
      values.push_back("{" + std::to_string(_p.solo[terminal]) + "," +
                       (_matchTied.contains(terminal) ? "true," : "false,") +
                       (_p.mixed[terminal] ? "true," : "false,") +
                       std::to_string((_words.size() - at) / 2) + "," +
                       std::to_string(at) + "}");
    }
    table(engine("TiedTerminal"), "kLrTied", values, 6);
    table("::std::uint16_t", "kLrWords", _words);
    values.clear();
    for (const ReadAgain& again : _agains)
      values.push_back(
          "{" + std::to_string(again.state) + "," + std::to_string(again.row) +
          "," + std::to_string(again.tested) + "," + std::to_string(again.n) +
          "," + std::to_string(again.mode) + "}");
    table(engine("ReadAgain"), "kLrAgains", values, 6, "{}");

    // Per reduction, its record at each call site, with the number of the
    // fuse under it.
    std::vector<std::vector<std::array<std::uint32_t, 2>>> closes(
        _reductionProductions.size());
    for (std::size_t reduction = 0; reduction < closes.size(); ++reduction) {
      const std::uint32_t production = _reductionProductions[reduction];
      const Production& prod = _cfg.productions[production];
      for (const std::uint32_t site : _p.siteEntries[prod.lhs]) {
        const std::uint32_t entry = _p.closed(prod.entry, site);
        const bool lone =
            entry != kNone && (_p.shapes[production] & kRecordLone) != 0;
        closes[reduction].push_back(
            {_p.element(entry), lone ? std::uint32_t{fuse_of(entry)} : 0});
      }
      for (const std::uint32_t take : prod.takes)
        if (take != kNone) fuse_of(take);
    }
    // The fuses by number, laid over a comb: where the row of each begins,
    // and one column past an inner element the fused one, `kNoElement`
    // wrapping to the first.
    const auto column = [&](std::uint32_t inner) {
      return static_cast<std::uint16_t>(_p.element(inner) + 1);
    };
    std::vector<std::vector<std::uint32_t>> inners(_fuses.size() + 1);
    for (const auto& [outer, number] : _fuses) {
      const auto begin = _p.fused.lower_bound({outer, 0});
      const auto end = _p.fused.upper_bound({outer, kNone});
      for (auto it = begin; it != end; ++it)
        inners[number].push_back(column(it->first.second));
      std::ranges::sort(inners[number]);
    }
    std::size_t slots = 0;
    const std::vector<std::uint32_t> fuseAt = comb(inners, slots);
    std::vector<std::uint32_t> map(std::max<std::size_t>(slots, 1));
    for (const auto& [outer, number] : _fuses) {
      const auto begin = _p.fused.lower_bound({outer, 0});
      const auto end = _p.fused.upper_bound({outer, kNone});
      for (auto it = begin; it != end; ++it)
        map[fuseAt[number] + column(it->first.second)] = _p.element(it->second);
    }
    // The records, one per call site where they differ, each run written
    // once: each word a record and, above it, its fuse row.
    std::vector<std::uint64_t> records;
    Interned<std::vector<std::uint64_t>> runs(records);
    values.clear();
    for (std::size_t reduction = 0; reduction < closes.size(); ++reduction) {
      const std::uint32_t production = _reductionProductions[reduction];
      const Production& prod = _cfg.productions[production];
      std::vector<std::uint64_t> run;
      for (const auto& [element, fuse] : closes[reduction])
        run.push_back(element | std::uint64_t{fuse != 0 ? fuseAt[fuse] : 0}
                                    << 32);
      const bool bySite =
          std::ranges::adjacent_find(run, std::not_equal_to{}) != run.end();
      if (!bySite)
        run.assign(1, run.empty() ? std::uint64_t{kNoElement} : run.front());
      const std::uint64_t record = bySite ? runs.at(run) : run.front();
      // Where every site leads to one state, its goto, and the cell a token in
      // hand takes there where that state only reduces.
      const std::vector<PackedGoto>& gotos = _p.gotos[prod.lhs];
      const bool one = !gotos.empty() && _prefixes.singleGoto[prod.lhs];
      const std::uint32_t target = one ? gotos.front().target : 0;
      const Turn turn = _ends[prod.lhs].all;
      const bool told = turn.list == kSomeList;
      const std::uint32_t to = turn.list != kNone && !told ? turn.list : target;
      const std::uint32_t next = one && _p.states[target].reduce != kNone
                                     ? _rows[target].otherwise
                                     : 0;
      // The records its symbols give an entry to.
      std::string takes;
      std::size_t taken = 0;
      for (std::size_t at = 0; at < prod.takes.size(); ++at)
        if (prod.takes[at] != kNone) {
          takes += (taken++ == 0 ? "{" : ",{") + std::to_string(at) + "," +
                   std::to_string(fuseAt[fuse_of(prod.takes[at])]) + "}";
        }
      values.push_back(
          "{" + std::to_string(production) + "," +
          std::to_string(_gotoColumn[prod.lhs]) + "," +
          std::to_string(static_cast<std::uint32_t>(record)) + "," +
          std::to_string(record >> 32) + "," + std::to_string(next) + ",{" +
          (told ? engine("kNoStack") : std::to_string(to)) + "," +
          std::to_string(one && !told ? _enters[to] : 0) + "," +
          std::to_string(one && !told && _p.states[to].rereads()
                             ? GotoCell::kRereads
                             : 0) +
          "," + std::to_string(one && !told ? _bases[to] : 0) +
          (turn.list != kNone ? "," + std::to_string(target) + "," +
                                    std::to_string(turn.drops + 1)
                              : std::string()) +
          "}," + std::to_string(prod.rhs.size()) + "," +
          std::to_string(next != 0 ? _cells[next].step : 0) +
          (bySite ? ",true" : ",false") +
          (taken != 0 ? "," + std::to_string(taken) + ",{" + takes + "}"
                      : std::string()) +
          "}");
    }
    table(engine("Reduction"), "kLrReductions", values, 4, "{}");
    table("::std::uint64_t", "kLrRecords", records);
    _reductions = std::move(values);
    table("::std::uint32_t", "kFuseMap", map);
    return gotoColumns;
  }

  // Whether the token read for the tests of `production` is let go once they
  // hold, for the state reached to read again: they name it, or `_givesBack`.
  bool gives_back(std::uint32_t production) const {
    return _givesBack[production] ||
           std::ranges::any_of(
               _cfg.productions[production].tests, [](const Test& test) {
                 return !test.unless &&
                        std::ranges::any_of(test.ahead, [](std::uint16_t t) {
                          return t != kEndOfInput;
                        });
               });
  }

  // Whether one of the tests of `prod` holds for the token `tok` in hand, the
  // text read up to `p`; empty where they ask nothing the state's actions do
  // not. A test that only names tokens, alone, is in the actions already.
  std::string holds_of(const Production& prod) const {
    std::string holds;
    const bool ahead = std::ranges::any_of(prod.tests, [](const Test& t) {
      return t.condition != 0 || !t.shadows.empty();
    });
    const std::string m = ahead ? "m" : "m.lexing()";
    const char* gapFrom = _cfg.newline && !_cfg.opens.empty() ? "m.at" : "p";
    for (const Test& test : prod.tests) {
      std::vector<std::string> parts;
      const std::string from = m + ".src + tok.begin(m.lexing())";
      // A token a repair invents has no text: it holds a test of the gap
      // before it, of the tokens read from it, or of a word it may spell. An
      // implied token is left out only where the text says so.
      const std::string invented =
          "(tok.head & kReplaced) != 0 && tok.end == " + from;
      const auto heldBefore = [&](const std::string& held) {
        return prod.implied ? held : "((" + invented + ") || " + held + ")";
      };
      if (prod.readsText(test)) {
        // The token is one the test names, or reads as one over its whole
        // text: where a token that may comes, the text is read again with the
        // test's alphabet, which skips its trivia.
        std::string in, read, word;
        for (const std::uint16_t t : test.ahead) {
          const bool localEnd = t == kEndOfInput && !test.shadows.empty() &&
                                test.shadows.front() == t;
          if (!in.empty()) in += " || ";
          const auto matches = "tok.terminal() == " + std::to_string(t);
          in += localEnd ? "(" + matches +
                               " && ((tok.head & kTold) || p == " + from + "))"
                         : matches;
        }
        auto shadows = std::span(test.shadows);
        const Region& scope = _cfg.regions[prod.region];
        if (!shadows.empty() && shadows.front() == kEndOfInput &&
            scope.ignored.empty() && scope.hidden.empty())
          shadows = shadows.subspan(1);
        if (!shadows.empty()) {
          for (const std::uint16_t t : test.ahead)
            read +=
                (read.empty() ? "a.terminal() == " : " || a.terminal() == ") +
                std::to_string(t);
          const std::string alphabet = std::to_string(test.alphabet);
          // The shadows listed, or where they are most terminals, the others.
          const std::size_t nterms = _cfg.terminals.size();
          const bool most = shadows.size() * 2 > nterms;
          std::vector<std::uint16_t> others;
          for (std::size_t t = 0, at = 0; most && t < nterms; ++t) {
            if (at < shadows.size() && shadows[at] == t)
              ++at;
            else
              others.push_back(static_cast<std::uint16_t>(t));
          }
          const std::string listed =
              most ? (others.empty()
                          ? ""
                          : cases(others, "    ") + " return false;\n") +
                         "    default: return t < " + std::to_string(nterms)
                   : cases(shadows, "    ") +
                         " return true;\n    default: return false";
          const std::string may = "[](std::uint16_t t) { switch (t) {\n" +
                                  listed + "; } }(tok.terminal())";
          in += " || (" + may +
                " && [&] { "
                "const Token a = m.observed(" +
                m + ".t.modes[" + alphabet + "].read(" + m + ", p, " +
                alphabet + ")); return (" + read +
                ") && (a.begin(m.lexing()) != tok.begin(m.lexing()) || a.end "
                "== tok.end); }())";
          if (!prod.implied &&
              std::ranges::any_of(
                  test.ahead, [](std::uint16_t t) { return t != kEndOfInput; }))
            word = "(" + invented + " && " + may + ") || ";
        }
        const std::string written =
            std::string(test.unless ? "!(" : "(") + in + ")";
        parts.push_back(word.empty() ? written : "(" + word + written + ")");
      }
      if (test.condition != 0)
        parts.push_back(heldBefore(
            std::string(test.unless ? "!" : "") + "Drive<L>::condition(m, " +
            std::to_string(_p.conditions[test.condition - 1]) +
            ", p, tok, indent)"));
      if (test.gap != Test::Gap::any) {
        // The gap begins past the reading's last token: a predicate is handed
        // it.
        const std::string origin = ahead ? "gap" : gapFrom;
        const std::string gap =
            test.gap == Test::Gap::empty ? origin + " == " + from
            : test.gap == Test::Gap::line
                ? m + ".line_between(p, " + from + ", " +
                      (ahead ? "indent" : "m.indented") + ")"
                : m + ".gap_reads(" + std::to_string(test.gapMonitor) + ", " +
                      origin + ", " + from + ", " +
                      (test.gap == Test::Gap::is ? "true" : "false") + ")";
        parts.push_back(
            heldBefore(std::string(test.gapUnless ? "!(" : "(") + gap + ")"));
      }
      if (parts.empty()) {
        // It asks nothing more than the state's actions already do.
        if (prod.tests.size() == 1) break;
        parts.push_back("true");
      }
      holds += (holds.empty() ? "(" : " || (") + all_of(parts) + ")";
    }
    // The gap's beginning is looked up only for a production that tests it.
    const bool gaps = std::ranges::any_of(prod.tests, [](const Test& t) {
      return t.gap != Test::Gap::any && t.gap != Test::Gap::line;
    });
    if (ahead && !holds.empty())
      holds =
          "m.lexing().check([](Machine& m, const char* p, [[maybe_unused]] "
          "const char* gap, "
          "Token tok, [[maybe_unused]] Indented indent) { return " +
          holds + "; }, p, " + (gaps ? gapFrom : "p") + ", tok, m.indented)";
    if (!prod.opening) return holds;
    for (const auto& [mark, depth, writes] : _cfg.openings[prod.opening - 1]) {
      const auto test = "guard" + std::to_string(mark) + "(m.under(" +
                        std::to_string(depth + prod.rhs.size()) + "))";
      holds = holds.empty() ? test : "(" + holds + ") && " + test;
    }
    return holds;
  }

  // Whether `production` has tests a token in hand must hold: function
  // `holds` of its number, written once.
  bool tested(std::uint32_t production) {
    const auto [at, fresh] = _holds.try_emplace(production);
    if (fresh) at->second = holds_of(_cfg.productions[production]);
    return !at->second.empty();
  }

  // Emit the tests of a split only if they can leave a single arm.
  void guard(std::uint32_t cell, std::span<const PackedAction> arms) {
    if (arms.size() > 32) return;
    std::string tests;
    std::uint32_t implied = 0;
    unsigned unconditional = 0;
    for (std::size_t a = 0; a < arms.size(); ++a) {
      const bool reduce = arms[a].kind == PackedAction::Kind::reduce;
      const bool fallback = reduce && _cfg.productions[arms[a].value].implied;
      if (fallback) implied |= 1u << a;
      if (reduce && tested(arms[a].value))
        tests += "      if (!holds" + std::to_string(arms[a].value) +
                 "(m, p, tok)) alive &= ~(1u << " + std::to_string(a) + ");\n";
      else if (!fallback && ++unconditional == 2)
        return;
    }
    if (tests.empty()) return;
    // An implied token is taken only where no other arm holds.
    if (implied != 0)
      tests += "      if ((alive & ~" + std::to_string(implied) +
               "u) != 0) alive &= ~" + std::to_string(implied) + "u;\n";
    _guards
        ["      {\n"
         "      [[maybe_unused]] const Token tok = m.tok;\n"
         "      [[maybe_unused]] const char* const p = m.at;\n"
         "      ::std::uint32_t alive = " +
         std::to_string((std::uint64_t{1} << arms.size()) - 1) + "u;\n" +
         tests +
         "      if (::std::has_single_bit(alive)) "
         "return {m.arms + ::std::countr_zero(alive)};\n"
         "      }\n"]
            .push_back(cell);
  }

  // Whether the drive predicts any cell's arm.
  bool predicts() const { return !_prefixes.cells.empty() || !_guards.empty(); }

  void prefix_tables() {
    const auto plan_of = [](PrefixPlan plan) {
      return plan.code == kNoPlan
                 ? std::string("{}")
                 : std::format("{{{}, {}}}", plan.code, plan.readers);
    };
    table("::std::uint8_t", "kPrefixShifts", _prefixes.shifts);
    std::vector<std::string> values(_prefixes.armCount);
    std::vector<std::uint32_t> next;
    std::vector firstArm(_p.modeCount + _prefixes.readers.size(), kNone);
    for (const auto& [arms, offset] : _prefixes.plans) {
      next.resize(arms.size());
      for (auto i = static_cast<std::uint32_t>(arms.size()); i-- != 0;)
        next[i] = std::exchange(firstArm[arms[i].mode], i);
      auto at = offset;
      for (const auto& arm : arms) {
        const auto first = std::exchange(firstArm[arm.mode], kNone);
        for (auto i = first; i != kNone; i = next[i]) {
          const auto [mode, row, origin, terminal] = arms[i];
          values[at++] =
              std::format("{{{}, {}, {}, {}}}",
                          i == first ? std::to_string(mode) : engine("kNoPlan"),
                          row, origin, terminal);
        }
      }
    }
    table(engine("PrefixArm"), "kPrefixArms", values, 6, "{}");
    for (const auto& [stack, number] : _prefixes.stacks)
      array("::std::uint32_t", std::format("kStack{}", number), stack);
    std::vector<std::string> routes(_prefixes.paths.size());
    for (const auto& [path, number] : _prefixes.paths) {
      const auto name = std::format("kThrough{}", number);
      values.clear();
      for (const auto& [mode, terminal] : path.tokens)
        values.push_back(std::format("{{{}, {}}}", mode, terminal));
      if (!values.empty())
        array("::std::array<::std::uint16_t, 2>", name, values);
      routes[number] = std::format("{{{}, kStack{}, {}}}", plan_of(path.plan),
                                   path.stack, values.empty() ? "{}" : name);
    }
    if (!routes.empty()) array("PrefixRoute", "kPrefixRoutes", routes, 4);
    // Cells decided alike share their way.
    const auto& decided = _prefixes.cells;
    const std::uint32_t first = decided.begin()->first;
    std::vector<std::uint16_t> wayOf(decided.rbegin()->first - first + 1);
    using Decision = PrefixPredictions::Decision;
    std::map<std::reference_wrapper<const Decision>, std::uint32_t,
             std::less<Decision>>
        ways;
    std::vector<std::pair<std::uint32_t, PrefixPlan>> contexts;
    values.clear();
    for (const auto& [cell, decision] : decided) {
      const auto [at, fresh] = ways.try_emplace(
          std::cref(decision), static_cast<std::uint32_t>(ways.size() + 1));
      if (at->second > 0xFFFF)
        throw Refused("the grammar predicts its splits in too many ways");
      wayOf[cell - first] = static_cast<std::uint16_t>(at->second);
      if (!fresh) continue;
      values.push_back(std::format("{{{}, {}, {}, {}}}", decision.depth,
                                   plan_of(decision.fallback), contexts.size(),
                                   decision.contexts.size()));
      contexts.insert(contexts.end(), decision.contexts.begin(),
                      decision.contexts.end());
    }
    table("::std::uint16_t", "kPrefixWayOf", wayOf);
    table(engine("PrefixWay"), "kPrefixWays", values, 8, "{}");
    if (!contexts.empty()) {
      table("::std::uint32_t", "kPrefixStates", contexts | std::views::keys);
      table(engine("PrefixPlan"), "kPrefixPlans",
            contexts | std::views::values | std::views::transform(plan_of), 12,
            "{}");
    }
    line("constexpr PrefixTable kPrefixes{", first,
         ", kPrefixWayOf, kPrefixWays, ",
         contexts.empty() ? "nullptr, nullptr" : "kPrefixStates, kPrefixPlans",
         ", kPrefixShifts, kPrefixArms, ",
         routes.empty() ? "nullptr" : "kPrefixRoutes", "};");
  }

  // The proved prefixes as tables, and the guards of the cells as code.
  void prefixes() {
    if (!predicts()) return;
    if (!_prefixes.cells.empty()) prefix_tables();
    line("::cursiv::engine::Prediction predict(Machine& m) {");
    line("  if (m.ended != kEndOfInput || m.tok.end <= m.at ||");
    line("      m.tok.end <= m.src + m.tok.begin(m)) return {};");
    if (!_guards.empty()) {
      line("  if (!m.tok.hasGroup()) switch (m.arms) {");
      for (const auto& [guarded, cells] : _guards) {
        line(cases(cells, "    "));
        _out += guarded;
        line("      break;");
      }
      line("    default: break;");
      line("  }");
    }
    line(_prefixes.cells.empty() ? "  return {};"
                                 : "  return predict_cell<kPrefixes>(m);");
    line("}");
    line("");
  }

  const Cfg& _cfg;
  const Packed& _p;
  PrefixPredictions _prefixes;
  // The code that leaves out the arms whose tests fail, and the cells it
  // guards, ascending: cells guarded alike share it.
  std::map<std::string, std::vector<std::uint32_t>, std::less<>> _guards;
  // Per production asked, its tests as function `holds` writes them: empty
  // for none.
  std::map<std::uint32_t, std::string> _holds;
  std::string _out;
  // The plain tables, defined in a unit of their own, and their declarations.
  std::vector<std::string> _tables;
  std::string _declared;
  // The steps asked for, each an expression of a function over machine `M`;
  // and the reductions in the order they were first reached, with and
  // without a token in hand.
  std::vector<std::string> _steps;
  std::map<std::string, std::uint16_t, std::less<>> _stepOf;
  std::vector<std::pair<std::uint32_t, bool>> _reduces;
  // Per production, its reduction number and steps. Per number, its production
  // and table entry.
  std::vector<Reduction> _reduced;
  std::vector<std::uint32_t> _reductionProductions;
  std::vector<std::string> _reductions;
  // The rows of cells, the states' first; the cells no row holds; the arms
  // of the cells with several actions, in the order of their resume points.
  struct Row {
    std::vector<Cell> cells;
    std::uint32_t otherwise = 0;
    std::uint32_t mutedRow = 0;
  };
  std::vector<Row> _rows;
  std::map<Cell, std::uint32_t> _looseOf;
  std::vector<Cell> _arms;
  // The cells as packed: per row its base, and where the arms begin.
  std::vector<Cell> _cells;
  std::vector<std::uint32_t> _bases;
  std::size_t _armsAt = 0;
  // Per state, the step that enters it with no token; whether the machine's
  // reads and shifts are written per state.
  std::vector<std::uint16_t> _enters;
  bool _perState = false;
  bool _muted = false;
  std::vector<TieCheck> _ties;
  std::vector<std::uint16_t> _words;
  Interned<std::vector<std::uint16_t>> _lists{_words};
  std::vector<ReadAgain> _agains;
  // The terminals of the arms that read a token the matcher read alike.
  std::set<std::uint16_t> _matchTied;
  // The entries closed over a lone child, each with its number from 1.
  std::map<std::uint32_t, std::uint16_t> _fuses;
  // Per terminal, the matcher entry that reads every text it ends: that of
  // its one branch; none where it ends by several branches.
  std::vector<std::uint32_t> _matchedBy;
  // The goto table column for each nonterminal whose sites differ.
  std::vector<std::uint32_t> _gotoColumn;
  // Per state, the frames it drops plus one where it ends a list turn.
  std::vector<std::uint32_t> _tails;
  std::map<std::pair<std::uint32_t, std::uint32_t>, Turn> _turns;
  struct Ends {
    Turn all;
    bool some = false;
  };
  std::vector<Ends> _ends;
  // Whether the language hides trivia: a shift then writes what was read.
  bool _hides = false;
  // What the reader being written stands in: the lexer's loop, a word of its
  // own under a called lexer, or an opening.
  enum class Within : std::uint8_t { loop, word, opening };
  Within _within = Within::loop;
  // The modes a lexer is written for.
  std::vector<bool> _read;
  // Per production, whether the token read for its tests goes back to the text.
  std::vector<bool> _givesBack;
  // The functions that read a token by the automaton's first steps: each
  // body once, numbered in the order met.
  std::map<std::string, std::size_t, std::less<>> _openings;
  std::vector<const std::string*> _openingBodies;
  // The automaton states the openings write as code.
  std::size_t _automatonStates = 0;
};

}  // namespace

void emit_drive(const Cfg& cfg, const Packed& packed,
                const LanguageNames& names, WriteSource write) {
  Emitter(cfg, packed).run(names, write);
}

}  // namespace cursiv::engine::gen
