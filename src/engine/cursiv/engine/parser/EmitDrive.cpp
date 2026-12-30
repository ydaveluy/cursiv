#include "cursiv/engine/parser/EmitDrive.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/engine/generator/EmitArray.hpp"
#include "cursiv/engine/generator/Generate.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/parser/Prefixes.hpp"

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

// A cell as the emitter makes it: its step, and what an `ActionCell` holds.
struct Cell {
  std::uint32_t value = 0;
  std::uint16_t step = 0;
  std::uint16_t element = 0;
  std::uint16_t extra = 0;
  // Of a reduction, the cell that reads the token's text again where its tests
  // refuse it; 0 for none.
  std::uint32_t otherwise = 0;
  auto operator<=>(const Cell&) const = default;
};

class Emitter {
 public:
  Emitter(const Cfg& cfg, const Packed& packed)
      : _cfg(cfg),
        _p(packed),
        _predecessors(packed.states.size()),
        _givesBack(cfg.productions.size()),
        _ordered(!packed.ties.empty() ||
                 std::ranges::any_of(packed.states, &PackedState::splits)) {
    _hides = std::ranges::find(cfg.terminals, Trivia::hidden,
                               &Terminal::trivia) != cfg.terminals.end();
    // An end names its branch by `literal` and `keyword`. A branch is read by
    // one program, which reads every text the branch ends.
    _forms.resize(cfg.terminals.size());
    for (const LexTest guard : {LexTest::match, LexTest::none})
      for (const auto& set : packed.acceptSets)
        for (const LexAccept& a : set) {
          TerminalForm& form = _forms[a.term];
          std::uint16_t& entry = form.matched[a.literal + a.keyword];
          if (guard == LexTest::match) {
            if (a.guard == guard) entry = a.entry;
          } else if (entry == 0) {
            form.walked = true;
            form.late = std::max(form.late, a.back);
          }
        }
    using enum PackedAction::Kind;
    for (std::uint32_t s = 0; s < packed.states.size(); ++s) {
      // A state may reduce a single production apart from rereads.
      std::uint32_t only = kNone;
      bool alone = true;
      for (const PackedAction& action : packed.states[s].actions) {
        if (action.kind == shift) _predecessors[action.value].push_back(s);
        if (action.kind == reread) continue;
        alone &=
            action.kind == reduce && (only == kNone || action.value == only);
        only = action.value;
      }
      if (alone && only != kNone) _givesBack[only] = true;
    }
    for (const auto& gotos : packed.gotos)
      for (const PackedGoto& site : gotos)
        _predecessors[site.target].push_back(site.from);
    _prefixes.emplace(packed, _predecessors, _givesBack);
    // Per nonterminal, the turns its sites end: one for all of them where they
    // lead to one state, none of the lists' states reading a held token again.
    _ends.resize(packed.gotos.size());
    for (std::uint32_t nt = 0; nt < packed.gotos.size(); ++nt) {
      Ends& ends = _ends[nt];
      const auto& gotos = packed.gotos[nt];
      ends.single =
          std::ranges::all_of(gotos,
                              [&](const PackedGoto& site) {
                                return site.target == gotos.front().target &&
                                       site.entry == gotos.front().entry;
                              }) &&
          !gotos.empty();
      bool all = ends.single;
      for (const PackedGoto& site : gotos) {
        ends.reduces |= packed.states[site.target].reduce != kNone;
        const Turn turn = turn_at(site.from, site.target);
        const auto to = turn.list != kNone ? turn.list : site.target;
        ends.rereads |= packed.states[to].rereads();
        if (!turn.back) {
          all = false;
          continue;
        }
        ends.some = true;
        if (ends.all.list == kNone)
          ends.all = turn;
        else if (ends.all.list != turn.list)
          ends.all.list = kSomeList;
      }
      if (!all || (ends.all.list == kSomeList && ends.rereads)) ends.all = {};
    }
    // A positive test names a token to reread. A condition alone also gives it
    // back where an immediate reduction may change its context.
    for (std::size_t p = 0; p < _givesBack.size(); ++p) {
      const Production& rule = cfg.productions[p];
      _givesBack[p] =
          std::ranges::any_of(rule.tests, &Test::rereads) ||
          (_givesBack[p] && _ends[rule.lhs].reduces && rule.conditionedOnly());
    }
    std::vector<std::vector<std::array<std::uint32_t, 3>>> leads(
        packed.gotos.size());
    for (std::uint32_t nt = 0; nt < packed.gotos.size(); ++nt)
      for (const PackedGoto& site : packed.gotos[nt])
        if (_ends[nt].single)
          leads[nt] = {{kNone, site.target, 0}};
        else
          leads[nt].push_back({site.from, site.target, site_at(nt, site)});
    _alike = first_rows(leads);
  }

  void run(const LanguageNames& names, WriteSource write) {
    const auto ns = names.ns;
    _read.resize(_p.modeCount());
    // The steps of every language.
    for (const std::string_view fixed :
         {"newline", "dedent_at_end", "tie", "split", "doubt", "reread",
          "tied_arm", "refuse", "accepted", "pass"})
      _steps.number("&Drive<L>::template " + std::string(fixed) + "<M>");
    // Cell 0 refuses, and those that accept follow it.
    numbered({.step = kRefuse});
    for (const PackedState& state : _p.states)
      for (const PackedAction& a : state.actions)
        if (a.kind == PackedAction::Kind::accept)
          numbered({.step = kAccepted, .extra = a.gap});
    _lastAccept = _cells.size() - 1;
    // The rows of the states, then the reductions they reach: each asks for
    // more steps.
    const bool again = std::ranges::any_of(
        _p.states, [](const auto& s) { return s.again != kNoMode; });
    _rows.resize((again ? 2 : 1) * _p.states.size());
    _enters.resize(_p.states.size());
    // The machine's reads and shifts are written per state where the cells
    // of all states fit in a budget.
    constexpr std::size_t kStateCells = std::size_t{1} << 15;
    std::size_t cells = 0;
    for (const PackedState& state : _p.states) {
      if (state.reduce == kNone) cells += state.actions.size() + 1;
      for (const PackedAction& a : state.actions)
        if (a.gap < kNoGap) _read[a.gap] = true;
    }
    _perState = cells <= kStateCells;
    for (const Production& prod : _cfg.productions)
      for (const Test& test : prod.tests)
        if (!test.shadows.empty()) _read[test.alphabet] = true;
    for (std::uint32_t s = 0; s < _p.states.size(); ++s) rows_of(s);
    _prefixes->cache = {};
    lone_states();
    pack();
    // The step that enters each state that reads a token, or that accepts
    // without one: a token in hand is still read in its mode.
    std::set<std::uint16_t> reading;
    for (std::uint32_t s = 0; s < _p.states.size(); ++s)
      if (_p.states[s].reduce == kNone) {
        _enters[s] = entered(s);
        reading.insert(_enters[s]);
      }
    const auto [noToken, inlineLexer] = lexer(reading.size());
    const std::string lexers = take();
    transitions();
    matcher();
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
    line("// The tables of the steps.");
    line("struct StepTables {");
    _out += _stepTables;
    line("};");
    visibility("push(hidden)");
    line("extern const StepTables kSteps;");
    visibility("pop");
    line("}  // namespace ", ns);
    write("Table.hpp", {take()});

    line("// GENERATED by the parser generator -- do not edit.");
    line("#pragma once");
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
    ByteSet skipped;
    for (const ByteSet& bytes : _p.skipped) skipped |= bytes;
    std::array<std::uint8_t, 256> skip;
    for (unsigned b = 0; b < skip.size(); ++b) skip[b] = skipped.has(b);
    array("::std::uint8_t", "kSkip", skip);
    for (std::size_t r = 0; r < _p.runBytes.size(); ++r) scanner(r);
    openings();
    _out += lexers;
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
    line("// The language as its steps read it.");
    line("struct L {");
    append("  static ");
    array("Take", "takes", _takes, 8, "{}");
    line("  static constexpr ::std::uint32_t states = ", _p.states.size(), ";");
    line("  static constexpr bool splits = ", _arms.empty() ? "false" : "true",
         ";");
    line("  static constexpr ::std::uint16_t dedent = ", _cfg.dedent, ";");
    line("  static constexpr bool mutedLines = ",
         _cfg.newline && !_cfg.opens.empty() ? "true" : "false", ";");
    line("  static constexpr bool linesIn = ",
         _cfg.newlineIn.empty() ? "false" : "true", ";");
    line("  static constexpr bool hides = ", _hides ? "true" : "false", ";");
    line("  static constexpr ::std::uint32_t entries = ", _entering.all.size(),
         ";");
    line("  static constexpr ::std::uint32_t lastAccept = ", _lastAccept, ";");
    line("  static constexpr bool wholeRows = ",
         _blockOf.empty() ? "true" : "false", ";");
    // The steps of the cells that share theirs, each with the number after its
    // last cell; those that ask of the token come first.
    std::string shared;
    std::size_t asks = 0;
    for (std::size_t at = _lone; at < _cells.size(); ++at) {
      const auto step = _cells[at].step;
      asks += step <= kTie;
      if (at + 1 == _cells.size() || _cells[at + 1].step != step)
        shared += ", " + _steps.all[step] + ", " + std::to_string(at + 1);
    }
    line("  static constexpr ::std::uint32_t lone = ", _lone, ";");
    line("  static constexpr ::std::uint32_t cellCount = ", _cells.size(), ";");
    line("  static constexpr ::std::uint32_t asks = ", asks, ";");
    line("  static constexpr ::std::uint32_t rereads = ", _rereads, ";");
    line("  static constexpr GotoCells gotos{kSteps.gotoWords};");
    _out += _stepNames;
    line("  static constexpr const TieCheck* ties = kLrTieChecks;");
    line("  static constexpr const ::std::uint64_t* tieSets = kLrTieSets;");
    line("  static constexpr const Reduction* reductions = kLrReductions;");
    line(
        "  static constexpr ::std::size_t fuseSlots = sizeof kSteps.fuseMap / "
        "sizeof *kSteps.fuseMap;");
    line("  static constexpr Reader keep = full<true>;");
    if (!_p.conditions.empty()) {
      if (noToken == kNoToken)
        line("  static bool starts(unsigned, unsigned) { return true; }");
      else
        line(
            "  static bool starts(unsigned mode, unsigned byte) { return "
            "kSteps.lexArms[kLexRow[mode] + byte] != ",
            noToken, "; }");
    }
    line("  template <::std::uint32_t Mode = kNoStack>");
    line("  static constexpr Reader lexMode = ",
         inlineLexer ? "lex<Mode == kNoStack ? kNoStack : kLexRow[Mode]>;"
                     : "lex;");
    line("  template <class M>");
    line("  static constexpr auto steps = Drive<L>::template all_steps<M",
         shared, ">(");
    // The steps that enter a state come first, then the step of each cell.
    line("      typename Drive<L>::template Steps<M, ",
         _entering.all.size() + _lone, ">{{");
    for (const std::string& step : _entering.all)
      line("      ", placed(step), ",");
    for (const Cell& cell : std::span(_cells).first(_lone))
      line("      ", placed(_steps.all[cell.step]), ",");
    line("  }});");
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
      write(machine ? "Parser.cpp" : "Explorer.cpp", take());
    }

    line("// GENERATED by the parser generator -- do not edit.");
    line("#include \"Table.hpp\"");
    line("");
    line("namespace ", ns, " {");
    visibility("push(hidden)");
    _out += _tables;
    visibility("pop");
    line("}  // namespace ", ns);
    write("Transitions.cpp", _out);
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

  // A byte of each class.
  std::vector<unsigned> byte_of_class() const {
    std::vector<unsigned> out(_p.lexClassCount, 256);
    for (unsigned b = 256; b-- > 0;) out[_p.byteClass[b]] = b;
    return out;
  }

  // The place of the bytes that begin the texts `held` shares with `others`, of
  // those they have second, and of `others`, those the matcher reads apart.
  std::uint32_t tie_set(std::uint16_t held, const Bits& others) {
    std::array<ByteSet, 2> bytes;
    for (const auto& [one, other, of] : _p.shared)
      if ((one.test(held) && other.intersects(others)) ||
          (other.test(held) && one.intersects(others)))
        for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] |= of[i];
    std::vector<std::uint64_t> set;
    for (const ByteSet& of : bytes)
      set.insert(set.end(), of.words.begin(), of.words.end());
    std::array<Bits, 2> apart;
    apart.fill(Bits(_cfg.terminals.size()));
    others.each([&](std::size_t t) { apart[_p.matcher.matched[t]].set(t); });
    for (const Bits& of : apart)
      set.insert(set.end(), of.words().begin(), of.words().end());
    return _tieSetAt.at(set);
  }

  // `number` tells it apart by its order too, `step` by what it does alone.
  struct Reduction {
    std::uint32_t number = kNone, step = kNone;
    bool reached[2]{};
    std::uint16_t steps[2]{kNoToken, kNoToken};
  };

  // Number what a production reduced over `frames` frames does on first use and
  // visit each of its two token contexts once.
  Reduction& reached(std::uint32_t production, std::uint32_t frames,
                     bool held) {
    auto& reduction = _reduced[{production, frames}];
    if (!std::exchange(reduction.reached[held], true))
      _reduces.emplace_back(production, held);
    if (reduction.number == kNone) {
      auto key = does(production, frames);
      const auto next = static_cast<std::uint32_t>(_reductionsMade.size());
      reduction.step = _reductionOf.try_emplace(key, next).first->second;
      // An election tells apart those that stand apart for it.
      if (_ordered) {
        const Production& p = _cfg.productions[production];
        const bool passes = std::ranges::any_of(
            p.rhs, [&](Symbol s) { return _cfg.passes(s); });
        key.insert(key.end(), {kNone, _p.order[production],
                               passes ? production : kNone, p.lhs});
      }
      const auto made = _reductionOf.try_emplace(key, next).first;
      if (made->second == next)
        _reductionsMade.emplace_back(production, frames);
      reduction.number = made->second;
    }
    return reduction;
  }

  template <class Values>
  void array(std::string_view type, std::string_view name, const Values& values,
             std::size_t perLine = 24, std::string_view filler = "0") {
    emit_array(_out, type, name, values, perLine, filler);
  }
  static std::string initializer(const auto&... fields) {
    std::string out = "{";
    (std::format_to(std::back_inserter(out), "{},", fields), ...);
    out.back() = '}';
    return out;
  }

  // A name of the engine as the unit of the tables writes it.
  static std::string engine(std::string_view name) {
    return "::cursiv::engine::" + std::string(name);
  }
  // A lexer's test as the tables write it.
  static std::string lex_test(LexTest test) {
    static constexpr std::string_view kTests[] = {"none", "match", "word",
                                                  "eof", "ahead"};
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
    _tables += "extern ";
    emit_array(_tables, type, name, values, perLine, filler);
    _declared +=
        "extern const " + std::string(type) + " " + std::string(name) + "[" +
        std::to_string(std::max<std::size_t>(std::ranges::size(values), 1)) +
        "];\n";
  }

  // A table the steps read, which `L` names alike: all are parts of one object,
  // and a step finds them from one address.
  template <class Values>
  void step_table(std::string_view type, std::string_view name,
                  const Values& values, std::size_t perLine = 24) {
    std::string array;
    emit_array(array, type, name, values, perLine);
    _stepValues.append(array, array.find('{'),
                       array.rfind('}') + 1 - array.find('{'));
    _stepValues += ",\n";
    _stepTables +=
        std::format("  {} {}[{}];\n", type, name,
                    std::max<std::size_t>(std::ranges::size(values), 1));
    _stepNames +=
        std::format("  static constexpr auto* {0} = kSteps.{0};\n", name);
  }
  // One of the narrowest type that holds its values.
  template <class Values>
  void narrow(std::string_view name, const Values& values) {
    std::uint32_t most = 0;
    for (const std::uint32_t value : values) most = std::max(most, value);
    step_table(most > 0xFFFF ? "::std::uint32_t"
               : most > 0xFF ? "::std::uint16_t"
                             : "::std::uint8_t",
               name, values);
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
    table("::std::uint16_t", "kNextBlocks", _p.nextBlocks);
    std::vector<std::string> values;
    for (std::size_t s = 0; s < _p.lexAccept.size(); ++s)
      values.push_back(initializer(_p.lexAccept[s], _p.lexReachOf[s]));
    table(engine("LexState"), "kLexStates", values, 8, "{}");
    field("lexRun", _p.lexRun);
    std::vector<std::uint8_t> runSets;
    runSets.reserve(_p.runBytes.size() * 256);
    for (const auto& set : _p.runBytes)
      for (unsigned b = 0; b < 256; ++b) runSets.push_back(set.has(b));
    field("runSets", runSets);
    table("::std::uint16_t", "kLexWin", _p.lexWin);
    table("::std::uint16_t", "kWinBlocks", _p.winBlocks);
    table("::std::uint8_t", "kLexOnward", _p.lexOnward);
    std::vector<std::uint32_t> endAt;
    values.clear();
    for (const auto& set : _p.acceptSets) {
      endAt.push_back(static_cast<std::uint32_t>(values.size()));
      for (const auto& a : set)
        values.push_back(
            initializer(a.term, a.back, lex_test(a.guard), a.entry, a.literal));
    }
    endAt.push_back(static_cast<std::uint32_t>(values.size()));
    field("lexEndAt", endAt);
    table(engine("LexAccept"), "kLexEnds", values, 8, "{}");
    bindings += "  t.lexEnds = kLexEnds;\n";
    field("lexLeadAt", _p.paths.offsets);
    field("lexLeads", _p.paths.targets);
    field("lexBodies", _p.paths.bodies);
    field("lexOpeners", _p.paths.openers);
    field("terminalSets", _p.terminalSets);
    field("followOf", _p.followOf);
    field("kernelOf", _p.kernelOf);
    field("kernelAt", _p.kernelAt);
    field("kernels", _p.kernels);
    field("cornerAt", _p.cornerAt);
    field("corners", _p.corners);
    field("yields", _p.yields);
    field("wordBytes", _p.wordBytes);
    if (!_p.lineLeads.empty()) field("lineLeads", _p.lineLeads);
    field("terminalRank", _p.terminalRank);
    field("terminalEntry", _p.terminalElement);
    {
      std::vector<std::uint16_t> listed(_cfg.terminals.size());
      std::iota(listed.begin(), listed.end(), std::uint16_t{0});
      std::ranges::sort(listed, {}, [&](std::uint16_t t) {
        return std::pair{!_cfg.terminals[t].named, _cfg.terminals[t].place};
      });
      std::vector<std::uint16_t> order(listed.size());
      for (std::uint16_t at = 0; at < listed.size(); ++at)
        order[listed[at]] = at;
      field("terminalOrder", order);
    }
    const auto lists = [&](const std::string& name, const auto& rows) {
      using Row = std::ranges::range_value_t<decltype(rows)>;
      Row words;
      Interned<Row> known(words);
      known.number({});
      std::vector<std::uint32_t> of;
      for (const auto& row : rows) of.push_back(known.number(row) - 1);
      field(name + "Of", of);
      field(name + "At", known.offsets());
      field(name + "Word", words);
    };
    lists("insert", std::views::transform(_p.states, &PackedState::inserts));
    values.clear();
    for (const LexResolution& r : _p.resolutions)
      values.push_back(initializer(r.token, r.otherwise, r.back,
                                   lex_test(r.test), r.keyword, r.named,
                                   r.literal, r.entry));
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
    field("stateMode",
          std::views::transform(_p.states, [](const PackedState& s) {
            return s.reduce == kNone ? s.mode : kNoToken;
          }));
    field("modeFault", _p.modeFault);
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
    }
    // What an election reads, where a text may have several readings.
    if (_ordered) {
      field("productions", std::views::keys(_reductionsMade));
      std::vector<std::uint32_t> symbolAt{0};
      std::vector<std::uint64_t> symbolWord;
      for (const Production& p : _cfg.productions) {
        for (const Symbol s : p.rhs)
          symbolWord.push_back(
              std::uint64_t{_cfg.symbolNumber(s)} << 32 |
              (_cfg.passes(s) ? _cfg.passed[index_of(s)] : kNoProduction));
        symbolAt.push_back(static_cast<std::uint32_t>(symbolWord.size()));
      }
      field("symbolAt", symbolAt);
      field("symbolWord", symbolWord);
      if (std::ranges::any_of(symbolWord, [](std::uint64_t word) {
            return static_cast<std::uint32_t>(word) != kNoProduction;
          })) {
        const auto& all = _p.automaton.states;
        std::vector<std::uint32_t> by(all.size());
        for (const LrState& from : all) {
          for (const auto& [t, to] : from.shifts) by[to] = _cfg.symbolNumber(t);
          for (const auto& [nt, to] : from.gotos)
            by[to] = _cfg.symbolNumber(nonterminal(nt));
        }
        field("enteredBy",
              std::views::iota(std::uint32_t{0},
                               static_cast<std::uint32_t>(_p.states.size())) |
                  std::views::transform(
                      [&](std::uint32_t s) { return by[_p.lr(s)]; }));
      }
      field("productionOrder", _p.order);
      field("productionSymbol",
            std::views::transform(_cfg.productions, [&](const Production& p) {
              return _cfg.symbolNumber(nonterminal(p.lhs));
            }));
      if (_p.hops.size() > 1) {
        std::vector<std::uint32_t> number;
        field("unitWord", _p.unitWords(number));
        std::vector<std::vector<std::uint64_t>> rows(_p.states.size());
        for (std::uint32_t s = 0; s < rows.size(); ++s)
          for (const PackedAction& a : _p.states[s].actions)
            if (a.hops)
              rows[s].push_back(std::uint64_t{a.terminal} << 32 |
                                number[a.hops]);
        for (std::uint32_t nt = 0; nt < _p.gotos.size(); ++nt)
          for (const PackedGoto& site : _p.gotos[nt])
            if (site.hops)
              rows[site.from].push_back(
                  std::uint64_t{_cfg.symbolNumber(nonterminal(nt))} << 32 |
                  number[site.hops]);
        lists("derivation", rows);
      }
      constexpr std::uint32_t kSeveral = kNoProduction - 1;
      std::vector<std::uint32_t> soleOf(_p.states.size(), kNoProduction);
      for (std::size_t nt = 0; nt < _p.gotos.size(); ++nt) {
        const auto& ways = _cfg.productionsOf[nt];
        for (const PackedGoto& site : _p.gotos[nt]) {
          std::uint32_t& sole = soleOf[site.target];
          if (ways.size() != 1 ||
              (sole != kNoProduction && sole != ways.front()))
            sole = kSeveral;
          else
            sole = ways.front();
        }
      }
      std::ranges::replace(soleOf, kSeveral, kNoProduction);
      field("soleOf", soleOf);
    }
    line("constexpr LexMode kModes[] = {");
    for (std::uint16_t mode = 0; mode < _p.modeCount(); ++mode)
      line("  {",
           _read[mode] ? (_hides ? "full<false>" : "full<true>") : "nullptr",
           ", {kLexWin, kWinBlocks + ", _p.winOf[mode], "}, kLexOnward + ",
           _p.onwardOf[mode], "},");
    line("};");
    line("");
    if (predicts()) prefixes();
    line("constexpr Tables make_tables() {");
    line("  Tables t;");
    _out += bindings;
    line("  t.drive = &drive;");
    line("  t.explore = &drive;");
    line("  t.repair = &drive;");
    line("  t.followWords = ", (_p.terminalElement.size() + 63) / 64, ";");
    line("  t.modes = kModes;");
    line("  t.skipBytes = kSkip;");
    line("  t.forms = kLrForms;");
    if (predicts()) line("  t.predict = &predict;");
    if (_p.matcher.nstates() != 0) line("  t.match = &kMatch;");
    if (!_p.monitors.empty()) line("  t.monitors = kMonitors;");
    line("  t.runScanners = kRunScanners;");
    line("  t.lexNext = {kLexNext, kNextBlocks, ",
         LexBlocks::count(_p.lexClassCount), "};");
    line("  t.lexStates = kLexStates;");
    line("  t.resolutions = kResolutions;");
    line("  t.wordRanges = kWordRanges;");
    line("  t.wordRangeCount = ", _p.wordRanges.size(), ";");
    line("  t.lexClassCount = ", _p.lexClassCount, ";");
    line("  t.terminalTrivia = kTerminalTrivia;");
    if (_cfg.indent != 0) line("  t.indentTerminal = ", _cfg.indent, ";");
    if (_cfg.dedent != 0) line("  t.dedentTerminal = ", _cfg.dedent, ";");
    if (_cfg.newline != 0) line("  t.lines = ", _p.lines, ";");
    if (!_cfg.newlineIn.empty()) line("  t.newlineIn = ", _p.newlineIn, ";");
    if (_cfg.indent == 0 && _cfg.newline == 0 && _cfg.opens.empty())
      line("  t.stackTellsAll = true;");
    line("  t.terminalCount = ", _p.terminalElement.size(), ";");
    line("  t.hides = ", _hides ? "true" : "false", ";");
    line("  return t;");
    line("}");
    line("");
  }

  // The arms proved ahead, as `PrefixTable` has them, and the function that
  // looks one up.
  void prefixes() {
    const auto plan_of = [](PrefixPlan plan) {
      return plan.kind == kPlanNone ? std::string("{}")
                                    : initializer(plan.code, plan.kind);
    };
    // The rows of shifts, a byte per terminal, as rows of two bits each.
    const std::size_t nterms = _cfg.terminals.size() + 1;
    const std::size_t width = (nterms + 3) / 4;
    std::vector<std::uint8_t> shifts(_prefixes->shifts.size() / nterms * width);
    for (std::size_t i = 0; i < _prefixes->shifts.size(); ++i)
      shifts[i / nterms * width + i % nterms / 4] |= _prefixes->shifts[i]
                                                     << i % nterms % 4 * 2;
    table("::std::uint8_t", "kPrefixShifts", shifts);
    // Looks with the same arms share them.
    std::map<std::vector<PrefixArm>, std::size_t> armsOf;
    std::vector<std::string> values, looks;
    std::vector<std::pair<std::uint16_t, std::uint32_t>> steps;
    Interned stepsOf(steps);
    for (const auto& look : _prefixes->looks) {
      const auto [at, fresh] = armsOf.try_emplace(look.arms, values.size());
      looks.push_back(initializer(
          at->second, look.steps.empty() ? 0 : stepsOf.at(look.steps),
          look.arms.size(), look.steps.size()));
      if (!fresh) continue;
      std::uint16_t previous = kSameMode;
      for (const auto& [row, mode, origin, terminal] : look.arms) {
        const auto same = mode == previous ? kSameMode : mode;
        values.push_back(terminal == kNoToken
                             ? initializer(row, same, origin)
                             : initializer(row, same, origin, terminal));
        previous = mode;
      }
    }
    if (looks.size() > UINT16_MAX)
      throw Refused("the grammar has too many ambiguities to read ahead");
    table(engine("PrefixArm"), "kPrefixArms", values, 6, "{}");
    table(engine("PrefixLook"), "kPrefixLooks", looks, 6, "{}");
    table(engine("PrefixStep"), "kPrefixSteps",
          steps | std::views::transform([](const auto& step) {
            return initializer(step.first, step.second);
          }),
          8, "{}");
    std::vector<std::uint32_t> states;
    std::vector<std::string> plans;
    values.assign(_prefixes->ways.size(), {});
    for (const auto& [decision, way] : _prefixes->ways) {
      values[way] = initializer(states.size(), plan_of(decision.fallback),
                                decision.depth, decision.contexts.size());
      for (const auto& [state, plan] : decision.contexts) {
        states.push_back(state);
        plans.push_back(plan_of(plan));
      }
    }
    table(engine("PrefixWay"), "kPrefixWays", values, 8, "{}");
    table("::std::uint32_t", "kPrefixStates", states);
    table(engine("PrefixPlan"), "kPrefixPlans", plans, 12, "{}");
    line(
        "constexpr PrefixTable kPrefixes{kPrefixWays, kPrefixStates, "
        "kPrefixPlans, kPrefixShifts, ",
        width, ", kPrefixArms, kPrefixLooks, kPrefixSteps};");
    line("// The arms of split `guard` whose own tests hold.");
    line(
        "::std::uint32_t alive([[maybe_unused]] Machine& m, "
        "::std::uint32_t guard) {");
    line("  [[maybe_unused]] const Token tok = m.tok;");
    line("  [[maybe_unused]] const char* const p = m.at;");
    line("  ::std::uint32_t arms = 0;");
    line("  switch (guard) {");
    for (std::size_t guard = 0; guard < _guards.all.size(); ++guard) {
      line("    case ", guard + 1, ":");
      _out += _guards.all[guard];
      line("      break;");
    }
    line("    default: break;");
    line("  }");
    line("  return arms;");
    line("}");
    line("Prediction predict(Machine& m) {");
    line("  const auto* const split = &kSteps.arms[m.arms.first - ",
         2 * _p.states.size() + 2, "];");
    line("  return predict_arm(m, kPrefixes, split[1], alive(m, split[0]));");
    line("}");
    line("");
  }

  // The scanner of run `r`: the lanes of a register that lead in the run.
  void scanner(std::size_t r) {
    const ByteSet& set = _p.runBytes[r];
    // Use whichever of the set and its ASCII complement needs fewer ranges.
    std::vector<Lane> included, excluded;
    lanes_of(set, included);
    lanes_of(~set, excluded);
    const bool held = !included.empty() && included.size() < excluded.size();
    const auto& lanes = held ? included : excluded;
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
    line("CURSIV_ALWAYS_INLINE inline const char* run", r,
         "(const ::std::uint8_t* in, const char* p, const char* end) {");
    // Keep long range tests out of every inlined scanner.
    if (lanes.size() > 8) {
      line("  return scan_run(in, p, end);");
      line("}");
      line("");
      return;
    }
    // Lanes matching the chosen ranges, as an expression.
    std::string in = "(";
    for (std::size_t i = 0; i < lanes.size(); ++i)
      in +=
          (i == 0 ? "lanes_in(w, " : " | lanes_in(w, ") +
          std::to_string(lanes[i].lo) + ", " + std::to_string(lanes[i].hi) +
          (lanes[i].mask != 0x7f ? ", " + std::to_string(lanes[i].mask) : "") +
          ")";
    in += lanes.empty() ? "LaneWord{})" : ")";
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
    line("}");
    line("");
  }

  // The matcher's automaton as the runtime reads it.
  void matcher() {
    const LexMatcher& m = _p.matcher;
    if (m.nstates() == 0) return;
    const auto blocks =
        LexBlocks::count(static_cast<std::uint32_t>(m.nclasses));
    const LexBlocks next{_p.matchNext.data(), _p.matchBlocks.data(), blocks};
    // The bytes that lead out of `state`.
    const auto leaving = [&](std::uint32_t state) {
      ByteSet bytes;
      for (unsigned b = 0; b < 256; ++b)
        if (next.at(state, m.classOf[b]) != 0) bytes.add(b);
      return bytes;
    };
    // How far back a state's furthest ending is before the end of the text,
    // as `MatchState::plain`: an eof ending never holds there, an unguarded one
    // always does.
    const auto plain = [&](std::size_t state) {
      unsigned back = kNoPlainEnd;
      for (const LexAccept& a : m.endings(state)) {
        if (m.exits[a.term].action != MatchAction::end) return kTestedEnds;
        if (a.guard == LexTest::eof) continue;
        if (a.guard != LexTest::none || a.back >= kNoPlainEnd)
          return kTestedEnds;
        back = std::min<unsigned>(back, a.back);
      }
      return static_cast<std::uint8_t>(back);
    };
    // Whether a thread at `state` ends, and whether it does nothing else.
    const auto returns = [&](std::size_t state) {
      return m.endings(state).size() == 1 && plain(state) == 0;
    };
    const auto just_returns = [&](std::uint32_t state) {
      return returns(state) && !leaving(state).any();
    };
    std::vector<std::uint64_t> sets;
    Interned<std::vector<std::uint64_t>> known(sets);
    const auto set_of = [&](const ByteSet& bytes) {
      return static_cast<std::uint16_t>(
          known.number({bytes.words.begin(), bytes.words.end()}));
    };
    // A positive lookahead and its continuation start at the same byte.
    const auto first = [&](const MatchExit& e) -> std::uint16_t {
      std::uint16_t from;
      switch (e.action) {
        case MatchAction::jump:
          from = e.arg;
          break;
        case MatchAction::open:
        case MatchAction::close:
        case MatchAction::ahead:
        case MatchAction::unless:
          from = e.to;
          if (e.action == MatchAction::ahead && m.acceptSet[from]) from = e.arg;
          break;
        default:
          return 0;
      }
      if (!from || m.acceptSet[from]) return 0;
      const ByteSet bytes = leaving(from);
      return bytes == ~ByteSet{} ? 0 : set_of(bytes);
    };
    // The byte a call may read past its return: its continuation ends, or
    // reads one byte and ends.
    const auto suffix = [&](const MatchExit& e) -> std::uint16_t {
      if (e.action != MatchAction::call) return 0;
      const auto state = e.to;
      if (!returns(state)) return 0;
      for (unsigned c = 0; c < m.nclasses; ++c) {
        const auto to = next.at(state, c);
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
      values.push_back(initializer(
          engine("MatchAction::") +
              std::string(kActions[static_cast<unsigned>(e.action)]),
          e.to, scan ? scans.at(e.arg) : e.arg, first(e), suffix(e),
          scan && just_returns(e.to)));
    }
    table(engine("MatchExit"), "kMatchExits", values, 4, "{}");
    values.clear();
    std::vector<std::uint32_t> endAt;
    for (const auto& set : m.acceptSets) {
      endAt.push_back(static_cast<std::uint32_t>(values.size()));
      for (const LexAccept& a : set)
        values.push_back(initializer(a.term, a.back, lex_test(a.guard)));
    }
    endAt.push_back(static_cast<std::uint32_t>(values.size()));
    table(engine("MatchEnd"), "kMatchEnds", values, 4, "{}");
    values.clear();
    for (std::uint32_t state = 0; state < m.nstates(); ++state) {
      const auto set = m.acceptSet[state];
      values.push_back(initializer(endAt[set], endAt[set + 1],
                                   _p.matchRun[state], leaving(state).any(),
                                   plain(state)));
    }
    table(engine("MatchState"), "kMatchStates", values, 6, "{}");
    table("::std::uint8_t", "kMatchClass", m.classOf);
    table("::std::uint16_t", "kMatchNext", _p.matchNext);
    table("::std::uint16_t", "kMatchBlocks", _p.matchBlocks);
    table("::std::uint64_t", "kMatchSets", sets);
    line(
        "constexpr MatchTables kMatch{kMatchClass, {kMatchNext, kMatchBlocks, ",
        blocks, "}, kMatchStates, kMatchEnds,");
    line(
        "                             kMatchExits, kMatchSets, "
        "kMatchScans};");
    line("");
  }

  Trivia trivia_of(std::uint16_t terminal) const {
    return terminal < _cfg.terminals.size() ? _cfg.terminals[terminal].trivia
                                            : Trivia::none;
  }

  // A dropped token: the lexer reads on, in its loop or from a word of its
  // own by a tail call. A hidden one, or one an opening reads, goes back to it.
  enum class Within : std::uint8_t { loop, word, opening };
  void give(std::uint16_t terminal, std::string_view end,
            std::string_view indent, Within within = Within::loop) {
    const Trivia trivia = trivia_of(terminal);
    if (_p.matcher.matched[terminal])
      line(indent, "return Token{p, kLexWalk};");
    else if (trivia == Trivia::none)
      line(indent, "return token(begin, ", end, ", ", terminal, ");");
    else if (trivia == Trivia::hidden || within == Within::opening)
      line(indent, "return trivia_token(begin, ", end, ", ", terminal, ");");
    else if (within == Within::word)
      line(indent, "CURSIV_READ_ON(", end, ");");
    else
      line(indent, "p = ", end, ";\n", indent, "continue;");
  }

  // Compare the bytes of `term` past its first one in word-sized pieces. The
  // two cases of a letter differ by one bit.
  static void spells(const Terminal& term, std::vector<std::string>& tests) {
    std::string text(term.text.substr(1)), bits(text.size(), '\0');
    if (term.folded)
      for (std::size_t i = 0; i < text.size(); ++i)
        if ((static_cast<unsigned char>(text[i]) | 0x20u) - 'a' < 26u)
          text[i] |= bits[i] = '\x20';
    const auto piece = std::min<std::size_t>(std::bit_floor(text.size()), 8);
    for (std::size_t i = 0; i < text.size(); i += piece) {
      i = std::min(i, text.size() - piece);
      const auto at = std::to_string(i + 1);
      const auto want = cpp_literal(text.substr(i, piece));
      const auto mask = bits.substr(i, piece);
      tests.push_back(mask.find_first_not_of('\0') == std::string::npos
                          ? "::std::memcmp(p + " + at + ", " + want + ", " +
                                std::to_string(piece) + ") == 0"
                          : "folded_equal<" + std::to_string(piece) + ">(p + " +
                                at + ", " + want + ", " + cpp_literal(mask) +
                                ")");
    }
  }

  // The test that the byte at `e` is one of `set`, by its ranges.
  static std::string byte_in(const ByteSet& set) {
    const std::string byte = "byte_at(e)";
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
    if (!_p.wideWords()) return;
    tests.push_back("byte_at(" + where + ") >= 0x80");
    line("        if (", all_of(tests), ") return Token{p, kLexWalk};");
  }

  // Scan past the first byte, up to the watched boundary.
  void opening_run(std::size_t run, std::string_view indent) {
    line(indent, "const char* const e = run", run, "(kRunSets + ", run * 256,
         ", p + 1, m.mark);");
  }

  // The words of one run; `spells` where a keyword begins as they do. `opens`
  // reads on past the run.
  struct Words {
    std::uint16_t terminal;
    std::uint32_t run;
    ByteSet walked;
    std::optional<std::size_t> opens;
    bool spells;
    auto operator<=>(const Words&) const = default;
  };
  struct WordReader {
    Words words;
    // Per keyword, its text and the case bits of its letters: what each mode
    // that has it reads there, kNoToken where the walk tells. They are numbered
    // from 1.
    std::map<std::pair<std::string, std::string>,
             std::map<std::uint16_t, std::uint16_t>>
        keywords{};
  };

  // The tables of a reader's keywords: each alone in a slot, and per mode what
  // each reads as, the run's terminal where the mode has none.
  void keywords(std::size_t id, const WordReader& reader) {
    const bool folded = std::ranges::any_of(reader.keywords, [](const auto& x) {
      return x.first.second.find('\x20') != std::string::npos;
    });
    const KeywordText folds{};
    KeywordTable table{.folds = folded ? &folds : nullptr};
    // Texts that differ by their case alone are one keyword, for the walk in a
    // mode that does not read all its cases alike.
    std::map<std::string,
             std::vector<const decltype(reader.keywords)::value_type*>>
        forms;
    for (const auto& keyword : reader.keywords) {
      std::string form = keyword.first.first;
      if (folded)
        for (char& c : form) c |= 0x20;
      forms[form].push_back(&keyword);
    }
    std::vector<std::string> texts{"{}"}, bits{"{}"};
    std::vector<KeywordText> words(1);
    std::vector<std::vector<std::uint16_t>> reads(
        _p.modeCount(),
        std::vector<std::uint16_t>(forms.size() + 1, reader.words.terminal));
    const auto cases = [](const std::string& fold) {
      return 1u << std::ranges::count(fold, '\x20');
    };
    for (const auto& [form, same] : forms) {
      auto [text, fold] = same.front()->first;
      for (const auto* keyword : same)
        for (std::size_t i = 0; i < text.size(); ++i)
          fold[i] |=
              keyword->first.second[i] | (keyword->first.first[i] ^ text[i]);
      for (std::size_t i = 0; i < text.size(); ++i) text[i] |= fold[i];
      // What each mode reads, and in how many cases.
      std::map<std::uint16_t, unsigned> read;
      for (const auto* keyword : same)
        for (const auto [mode, terminal] : keyword->second) {
          auto& of = reads[mode][words.size()];
          of = read[mode] == 0 || of == terminal ? terminal : kNoToken;
          read[mode] += cases(keyword->first.second);
        }
      for (const auto [mode, count] : read)
        if (count != cases(fold)) reads[mode][words.size()] = kNoToken;
      words.emplace_back(text);
      texts.push_back("{" + quoted_view(text) + "}");
      bits.push_back("{" + quoted_view(fold) + "}");
    }
    if (words.size() > 0xFFFF)
      throw Refused("the terminals start in too many ways for one lexer");
    std::vector<std::uint16_t> slots;
    const auto alone = [&] {
      slots.assign(std::size_t{1} << (64 - table.shift), 0);
      for (std::uint16_t at = 1; at < words.size(); ++at) {
        auto& slot = slots[table.slot(words[at].half(0), words[at].half(1))];
        if (std::exchange(slot, at) != 0) return false;
      }
      return true;
    };
    table.shift = 64 - std::bit_width(2 * words.size());
    for (std::uint32_t tried = 0; !alone();) {
      table.multiplier *= 0xD1342543DE82EF95ull;
      if (++tried % 4096 == 0) --table.shift;
    }
    std::vector<std::uint16_t> values;
    Interned<std::vector<std::uint16_t>> known(values);
    std::vector<std::uint32_t> rows;
    for (const auto& row : reads) rows.push_back(known.at(row));
    const auto n = std::to_string(id);
    array("KeywordText", "kWords" + n, texts);
    if (folded) array("KeywordText", "kWordFolds" + n, bits);
    array("::std::uint16_t", "kWordSlots" + n, slots);
    line("constexpr KeywordTable kKeywords", n, "{kWords", n, ", ",
         folded ? "kWordFolds" + n : "nullptr", ", kWordSlots", n, ", ",
         table.multiplier, "ull, ", table.shift, "};");
    array("::std::uint16_t", "kWordReads" + n, values);
    array("::std::uint32_t", "kWordRow" + n, rows);
  }

  // A first byte then a run: what a keyword reads where the run spells it, the
  // run's terminal otherwise.
  void word(std::size_t id, const WordReader& reader, Within within) {
    const auto& [terminal, run, walked, opens, spells] = reader.words;
    opening_run(run, "        ");
    line("        if (e == m.mark) [[unlikely]] return Token{p, kLexWalk};");
    if (walked.any())
      line("        if (", byte_in(walked), ") return ",
           opens ? "open" + std::to_string(*opens) + "(m, p, mode);"
                 : "Token{p, kLexWalk};");
    if (!spells) {
      give(terminal, "e", "        ", within);
      return;
    }
    line("        if (end - p < 16) [[unlikely]] return Token{p, kLexWalk};");
    line("        const auto k = keyword_at<kKeywords", id, ">(p, e);");
    // A run that does not hold every byte of a word may stop a keyword where a
    // word goes on.
    ByteSet word;
    for (unsigned b = 0; b < 256; ++b)
      if (!_p.runBytes[run].has(b) && !walked.has(b) &&
          (_p.wordBytes[b] != 0 || (b >= 0x80 && _p.wideWords())))
        word.add(b);
    if (word.any())
      line("        if (", byte_in(word),
           " && k != 0) return Token{p, kLexWalk};");
    line("        const auto read = kWordReads", id, "[kWordRow", id,
         "[mode] + k];");
    line(
        "        if (read == kNoToken) [[unlikely]] return Token{p, "
        "kLexWalk};");
    if (trivia_of(terminal) != Trivia::none || _p.matcher.matched[terminal]) {
      line("        if (read == ", terminal, ") {");
      give(terminal, "e", "          ", within);
      line("        }");
    }
    line("        return token(begin, e, read);");
  }

  // The longest of `list` the text spells, else no token. Where the text
  // ends before the longest, the walk reads it and notes the end.
  void literals(const std::vector<std::uint16_t>& list) {
    for (const std::uint16_t literal : list) {
      const Terminal& term = _cfg.terminals[literal];
      const std::string length = std::to_string(term.text.size());
      std::vector<std::string> tests;
      if (term.text.size() > 1) tests.push_back("end - p >= " + length);
      spells(term, tests);
      if (term.word) {
        const std::string next = "p + " + length;
        tests.push_back(next + " != end");
        walk_before_wide(tests, next);
        tests.back() =
            "(" + next + " == end || kWordBytes[byte_at(" + next + ")] == 0)";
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
  // The terminal the matcher reads from `state` in `mode` by the entry that
  // reads all its ends, where no other one can end there or past it; none
  // otherwise.
  [[nodiscard]] std::uint16_t matched_alone(std::uint16_t mode,
                                            std::uint32_t state) const {
    const std::uint16_t ends = win(mode, state);
    if (ends <= kWinNone) return kNoToken;
    const LexResolution& r = _p.resolutions[ends & ~kWinResolved];
    const std::uint16_t terminal = r.token;
    const TerminalForm& form = _forms[terminal];
    if (r.test != LexTest::match || form.walked ||
        std::ranges::count(form.matched, 0) != 2)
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

  // What the next byte is to a word test: unknown, a word byte or another.
  enum class Next : std::uint8_t { unknown, word, other };

  // What `state` ends in `mode` short of the end of the text, where no end
  // test holds but a word test on a `next` byte that is known: a terminal,
  // kWinNone for none, kNoToken where the walk tells.
  [[nodiscard]] std::uint16_t ends_short(std::uint16_t mode,
                                         std::uint32_t state,
                                         bool* lookahead = nullptr,
                                         Next next = Next::unknown) const {
    std::uint16_t w = win(mode, state);
    while (w > kWinNone) {
      const LexResolution& r = _p.resolutions[w & ~kWinResolved];
      const bool flagged = r.keyword || r.named || r.literal;
      if (r.test == LexTest::word && r.back == 0 && !flagged &&
          next != Next::unknown) {
        if (next == Next::other)
          return r.token == kNoToken ? kWinNone : r.token;
      } else if (r.test != LexTest::eof) {
        if (r.test != LexTest::none || flagged) return kNoToken;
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

  // Whether the automaton reads `state` as code: what it ends is known, or is
  // once a word test reads the next byte.
  [[nodiscard]] bool coded(std::uint16_t mode, std::uint32_t state) const {
    return ends_short(mode, state) != kNoToken ||
           (ends_short(mode, state, nullptr, Next::word) != kNoToken &&
            ends_short(mode, state, nullptr, Next::other) != kNoToken);
  }

  // The states the automaton reads as code from `first` in `mode` on, the
  // first `kOpeningStates` it reaches by ASCII bytes; none where `first`
  // itself ends a terminal by a test. From the others that do, the walk reads.
  [[nodiscard]] std::vector<std::uint32_t> automaton_states(
      std::uint16_t mode, std::uint32_t first) const {
    constexpr std::size_t kOpeningStates = 32;
    if (!onward(mode, first) || !coded(mode, first)) return {};
    std::vector<std::uint32_t> states{first};
    std::set<std::uint32_t> seen{first};
    for (std::size_t i = 0; i < states.size(); ++i) {
      if (!coded(mode, states[i])) continue;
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
    // Restart at trivia, where a walk failed or a long span without a match.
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
    const std::vector<unsigned> byteOf = byte_of_class();
    // Per class, the bytes it holds: bit 0 word bytes, bit 1 other ASCII
    // bytes, bit 2 bytes past ASCII.
    std::vector<unsigned> kinds(byteOf.size(), 0);
    for (unsigned b = 0; b < 256; ++b)
      kinds[_p.byteClass[b]] |= b >= 0x80 ? 4u : _p.wordBytes[b] != 0 ? 1u : 2u;
    // Per state, its next classes by what they do; the labels a step goes to,
    // `states.size()` for where it is done; the terminals it can end.
    std::vector<std::map<std::string, std::vector<unsigned>>> next(
        states.size());
    std::set<std::size_t> entered;
    std::set<std::uint16_t> ends;
    bool loops = false;
    for (std::size_t i = 0; i < states.size(); ++i) {
      if (!coded(mode, states[i])) continue;
      const auto own = ends_short(mode, states[i]);
      loops = loops || _p.lexRun[states[i]] != 0;
      if (own < kWinNone) ends.insert(own);
      for (unsigned c = 0; c < byteOf.size(); ++c) {
        const auto to = _p.transition(states[i], byteOf[c]);
        // The run read first leaves none of the state's own bytes.
        if (to == states[i] && _p.lexRun[to] != 0) continue;
        // Where a word test tells the end, it reads the class of the next byte.
        const auto here =
            own != kNoToken ? own
            : kinds[c] == 1 ? ends_short(mode, states[i], nullptr, Next::word)
            : kinds[c] == 2 ? ends_short(mode, states[i], nullptr, Next::other)
                            : kNoToken;
        if (here == kNoToken) {
          next[i][walk(i)].push_back(c);
          continue;
        }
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
              ends_short(mode, to, here == kWinNone ? &lookahead : nullptr);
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
        if (action != walk(i)) {
          entered.insert(goes);
          if (own == kNoToken && here < kWinNone) {
            action = " last = q; got = " + std::to_string(here) + ";" + action;
            ends.insert(here);
          }
        }
        next[i][action].push_back(c);
      }
    }
    line("  const char* q = p + 1;");
    line("  [[maybe_unused]] const char* last = p;");
    line("  [[maybe_unused]] ::std::uint16_t got = ", nothing, ";");
    if (!trivia) line("  ::std::uint32_t state = ", states.front(), ";");
    if (loops) line("  if (m.failed(p)) [[unlikely]]", kAgain);
    for (std::size_t i = 0; i < states.size(); ++i) {
      if (entered.contains(i)) line("s", i, ":");
      if (next[i].empty()) {
        line(" ", walk(i));
        continue;
      }
      if (const auto run = _p.lexRun[states[i]]; run != 0)
        line("  q = run", run - 1, "(kRunSets + ", (run - 1) * 256,
             ", q, m.mark);");
      line("  if (q >= m.mark)", walk(i));
      if (const auto w = ends_short(mode, states[i]); w < kWinNone) {
        line("  last = q;");
        line("  got = ", w, ";");
      }
      auto largest = next[i].begin();
      for (auto it = next[i].begin(); it != next[i].end(); ++it)
        if (it->second.size() > largest->second.size()) largest = it;
      line("  switch (kByteClass[byte_at(q)]) {");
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
      give(terminal, "last", "      ", Within::opening);
    }
    line("    default: return token(begin, p, ", nothing, ");");
    line("  }");
    if (trivia) return;
    line("walk:");
    line("  if (m.failed(p) || q - last >= kQuietSpan)", kAgain);
    line("  return m.walk(p, mode, state, q, last, got);");
  }

  // Share each opening across modes. Without states to write as code, the DFA
  // walks from the first byte, after any initial run.
  std::optional<std::size_t> opening(std::uint16_t mode, std::uint32_t state) {
    const auto states = automaton_states(mode, state);
    // Only the full lexer can discard a token that turns out to be trivia.
    if (states.empty() && _p.lexTrivia[state]) return std::nullopt;
    std::string lexer = std::exchange(_out, {});
    if (!states.empty()) {
      automaton(mode, states);
    } else {
      if (const auto run = _p.lexRun[state]; run && onward(mode, state))
        opening_run(run - 1, "  ");
      else
        line("  const char* const e = p + 1;");
      if (const auto terminal = matched_alone(mode, state);
          terminal != kNoToken)
        line("  if (const char* r = m.match(",
             std::ranges::max(_forms[terminal].matched),
             ", p); r && r != p) return token(begin, r, ", terminal, ");");
      line("  return m.walk(p, mode, ", state, ", e);");
    }
    std::string body = std::exchange(_out, std::move(lexer));
    const auto [it, fresh] =
        _openings.try_emplace(std::move(body), _openings.size());
    if (fresh) _openingBodies.push_back(&it->first);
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
    line(indent, "[[maybe_unused]] const char* const end = m.end;");
    line(indent,
         "[[maybe_unused]] const auto begin = static_cast<TextOffset>(p - "
         "m.src);");
  }

  // Emit the first-byte dispatch and return its empty arm and whether the
  // reader is inline.
  std::pair<std::uint16_t, bool> lexer(std::size_t copies) {
    // Arms 0 and 1 walk the DFA and skip a byte. Number the others once
    // across modes, keeping the indices of what they read.
    enum Kind { Literal, Word, Skipped, Byte, Opening, Nothing };
    struct Arm {
      Kind kind;
      std::uint32_t at;
      auto operator<=>(const Arm&) const = default;
    };
    std::map<Arm, std::uint16_t> armOf;
    std::vector<Arm> bodies;
    std::map<Words, std::uint32_t> readerOf;
    std::vector<WordReader> readers;
    const auto arm = [&](Kind kind, std::uint32_t value) -> std::uint16_t {
      if (kind == Byte && _p.matcher.matched[value]) return 0;
      const auto [it, fresh] =
          armOf.try_emplace(Arm{kind, value}, bodies.size() + 2);
      if (fresh) {
        if (it->second == kNoToken)
          throw Refused("the terminals start in too many ways for one lexer");
        bodies.push_back(it->first);
      }
      return it->second;
    };
    std::vector<std::uint16_t> arms;
    Interned<std::vector<std::uint16_t>> rowOf(arms);
    std::vector<std::uint32_t> rowAt(_p.modeCount());
    bool skips = false;
    std::uint16_t nothing = kNoToken;
    const auto goes_on = [&](std::uint32_t code) {
      if (code < kFirstWord) return false;
      const WordPath& path = _p.wordPaths[code & kFirstIndex];
      return path.spelled.empty() &&
             (path.walked.words[0] | path.walked.words[1]) != 0;
    };
    for (std::uint16_t mode = 0; mode < _p.modeCount(); ++mode) {
      if (!_read[mode]) continue;
      std::vector<std::uint16_t> row(256);
      std::map<std::uint32_t, std::vector<unsigned>> byState;
      // By what the bytes read, and the state a word without a spelling goes
      // on from past its run.
      std::map<std::pair<std::uint32_t, std::uint32_t>, ByteSet> byCode;
      const auto* first = _p.lexFirst.data() + std::size_t{mode} * 256;
      for (unsigned b = 0; b < 256; ++b) {
        if (_p.skipped[mode].has(b)) {
          row[b] = 1;
          skips = true;
        } else if (first[b]) {
          byCode[{first[b], goes_on(first[b]) ? _p.transition(1, b) : 0}].add(
              b);
        } else if (b < 0x80) {
          // A byte no terminal of the mode begins with reads as none of them.
          const auto to = _p.transition(1, b);
          if (to && (win(mode, to) != kWinNone || onward(mode, to)))
            byState[to].push_back(b);
          else if (win(mode, 1) == kWinNone)
            row[b] = nothing = arm(Nothing, 0);
        }
      }
      const auto enter = [&](const ByteSet& bytes, std::uint16_t id) {
        for (unsigned b = 0; b < 256; ++b)
          if (bytes.has(b)) row[b] = id;
      };
      std::map<Words, std::vector<std::pair<const WordPath*, const ByteSet*>>>
          alike;
      for (const auto& [from, bytes] : byCode) {
        const auto [code, state] = from;
        const auto at = code & kFirstIndex;
        if (code >= kFirstWord) {
          const WordPath& path = _p.wordPaths[at];
          alike[{path.terminal, path.run, path.walked,
                 state != 0 ? opening(mode, state) : std::nullopt,
                 !path.spelled.empty()}]
              .emplace_back(&path, &bytes);
        } else {
          const auto t = _p.literalPaths[at].front();
          const auto& term = _cfg.terminals[t];
          enter(bytes, term.text.size() == 1 && !term.word ? arm(Byte, t)
                                                           : arm(Literal, at));
        }
      }
      for (const auto& [words, paths] : alike) {
        const auto [it, fresh] = readerOf.try_emplace(
            words, static_cast<std::uint32_t>(readers.size()));
        if (fresh) readers.push_back({words});
        const auto id = arm(Word, it->second);
        for (const auto& [path, bytes] : paths) {
          enter(*bytes, id);
          bytes->eachLetter([&](char c, char fold) {
            for (const Spelling& x : path->spelled) {
              auto text = c + x.text, bits = fold + x.fold;
              const bool walked = text.size() >= kKeywordBytes ||
                                  x.terminal == kNoToken ||
                                  _p.matcher.matched[x.terminal] ||
                                  trivia_of(x.terminal) != Trivia::none;
              text.resize(std::min(text.size(), kKeywordBytes));
              bits.resize(text.size());
              readers[it->second].keywords[{text, bits}][mode] =
                  walked ? kNoToken : x.terminal;
            }
          });
        }
      }
      // A byte that is a token alone gives it and one that begins a token
      // opens it; `full` reads a byte that may begin a trivia and is no token.
      for (const auto& [to, bytes] : byState) {
        std::uint16_t id = 0;
        if (const auto terminal = win(mode, to);
            terminal < kWinNone && !onward(mode, to))
          id = arm(Byte, terminal);
        else if (const auto at = opening(mode, to))
          id = arm(Opening, *at);
        for (const unsigned b : bytes) row[b] = id;
      }
      rowAt[mode] = rowOf.at(row);
    }
    if (skips && _p.resumed.any()) {
      std::array<std::uint8_t, 256> resumed;
      for (unsigned b = 0; b < resumed.size(); ++b)
        resumed[b] = _p.resumed.has(b);
      array("::std::uint8_t", "kResumed", resumed);
    }
    // The lexer stands in each step that reads a token while its copies hold
    // at most `kInlineArms` arms; it is called otherwise.
    constexpr std::size_t kInlineArms = 16384;
    const auto count = bodies.size() + 2;
    const bool inlined = copies != 0 && count * copies <= kInlineArms;
    // A shared lexer returns unconditional one-byte tokens from one table.
    // Keep their arms together after the cases that need code.
    std::vector<std::uint16_t> singles;
    if (!inlined) {
      std::vector<std::uint16_t> ids{0, 1};
      std::size_t kept = 0;
      for (const auto& body : bodies) {
        if (body.kind == Byte && trivia_of(body.at) == Trivia::none) {
          singles.push_back(body.at);
          ids.push_back(count - singles.size());
        } else {
          ids.push_back(kept + 2);
          bodies[kept++] = body;
        }
      }
      bodies.resize(kept);
      std::ranges::reverse(singles);
      for (auto& id : arms) id = ids[id];
      if (nothing != kNoToken) nothing = ids[nothing];
      if (!singles.empty()) array("::std::uint16_t", "kLexSingle", singles);
    }
    narrow("lexArms", arms);
    array("::std::uint32_t", "kLexRow", rowAt);
    if (!inlined)
      line("Token lex(Machine& m, const char* p, ::std::uint32_t mode);");
    for (auto& [kind, at] : bodies) {
      if (kind != Word) continue;
      const WordReader& reader = readers[at];
      if (reader.words.spells) keywords(at, reader);
      if (inlined || trivia_of(reader.words.terminal) != Trivia::ignored)
        continue;
      // A shared lexer keeps the words it drops out of its loop.
      kind = Skipped;
      line("CURSIV_NOINLINE inline Token skipped", at,
           "(Machine& m, const char* p, [[maybe_unused]] ::std::uint32_t mode) "
           "{");
      locals("  ");
      word(at, reader, Within::word);
      line("}");
    }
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
    line("  const auto* const arms = kSteps.lexArms + ",
         inlined ? "(Row == kNoStack ? kLexRow[mode] : Row);"
                 : "kLexRow[mode];");
    line("  for (;;) {");
    line("    const char* const stop = m.mark;");
    line("    if (p >= stop) return Token{p, kLexStop};");
    line("    auto arm = arms[byte_at(p)];");
    if (skips) {
      // The walk resumes at the first skipped byte if the next byte can
      // continue the run or lies beyond the watched stop.
      const bool resumes = _p.resumed.any();
      const char* const dropped =
          "return Token{first, kLexWalk | static_cast<::std::uint64_t>(p - "
          "first) << 32};";
      line("    if (arm == 1) {");
      if (resumes) line("      const char* const first = p;");
      line("      do {");
      line("        if (++p >= stop) {");
      if (resumes) line("          if (p != m.end) ", dropped);
      line("          return Token{p, kLexStop};");
      line("        }");
      line("        arm = arms[byte_at(p)];");
      line("      } while (arm == 1);");
      if (resumes) line("      if (kResumed[byte_at(p)]) ", dropped);
      line("    }");
    }
    line("    switch (arm) {");
    for (std::size_t id = 0; id < bodies.size(); ++id) {
      line("      case ", id + 2, ": {");
      if (inlined && rows[id + 2].size() != rowOf.size()) {
        append("        if constexpr (Row != kNoStack");
        for (const auto row : rows[id + 2])
          _out += " && Row != " + std::to_string(row);
        line(") __builtin_unreachable();");
      }
      const auto [kind, at] = bodies[id];
      if (kind == Skipped) {
        line("        CURSIV_READ_WORD(skipped", at, ");");
      } else if (kind == Opening) {
        line("        return open", at, "(m, p, mode);");
      } else {
        locals("        ");
        if (kind == Byte) give(at, "p + 1", "        ");
        if (kind == Literal) literals(_p.literalPaths[at]);
        if (kind == Word) word(at, readers[at], Within::loop);
        if (kind == Nothing)
          line("        return token(begin, p, ", _p.terminalElement.size(),
               ");");
      }
      line("      }");
    }
    line("      case 0: break;");
    if (singles.empty())
      line("      default: __builtin_unreachable();");
    else
      line(
          "      default: return token(static_cast<TextOffset>(p - m.src), "
          "p + 1, kLexSingle[arm - ",
          bodies.size() + 2, "]);");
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

  // Functions over machine `M`, each named by its expression and numbered once.
  struct Steps {
    std::vector<std::string> all;
    std::map<std::string, std::uint16_t> of{};
    std::uint16_t number(const std::string& expression) {
      const auto [at, fresh] =
          of.try_emplace(expression, static_cast<std::uint16_t>(all.size()));
      if (fresh) {
        if (all.size() == 0xFFFF)
          throw Refused("the grammar takes too many kinds of steps");
        all.push_back(expression);
      }
      return at->second;
    }
  };
  // The number, among those that enter a state, of the step of a cell.
  std::uint16_t entering(std::uint16_t step) {
    return _entering.number(_steps.all[step]);
  }
  // The steps of every language, in the order `run` names them. Those before
  // `kRefuse` ask of the token.
  static constexpr std::uint16_t kNewline = 0, kDedentAtEnd = 1, kTie = 2,
                                 kSplit = 3, kDoubt = 4, kReread = 5,
                                 kTiedArm = 6, kRefuse = 7, kAccepted = 8,
                                 kPass = 9;

  // The step that reduces a production over `frames` frames with its record
  // form and tests.
  std::string reduction_step(std::uint32_t production, std::uint32_t frames,
                             bool held, std::uint32_t reduction) {
    const Production& prod = _cfg.productions[production];
    unsigned form = 0;
    if (frames == 0) form |= kReadsNothing;
    if (_ends[prod.lhs].single) {
      form |= kOneSite;
      if (held && _ends[prod.lhs].reduces) form |= kThenReduces;
    }
    if (held && _givesBack[production]) form |= kGivesBack;
    if (held && _ends[prod.lhs].rereads) form |= kMayReread;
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
        std::to_string(recorded(production) ? _p.shapes[production] : 0) +
        (held && tested(production)
             ? ", &holds" + std::to_string(production) + "<M>"
             : ", nullptr") +
        ", " + std::to_string(reduction);
    return step + ">()";
  }
  // What a production reduced over `frames` frames does: where it leads, what
  // it takes, and the record it closes at each site, or at all of them.
  std::vector<std::uint32_t> does(std::uint32_t production,
                                  std::uint32_t frames) const {
    const Production& prod = _cfg.productions[production];
    std::vector<std::uint32_t> all{_alike[prod.lhs], frames, 0};
    for (std::size_t at = 0; at < prod.takes.size(); ++at)
      if (prod.takes[at] != kNone)
        all.insert(all.end(), {static_cast<std::uint32_t>(prod.rhs.size() - at),
                               prod.takes[at]});
    all.push_back(kNone);
    const std::size_t sites = all.size();
    for (const auto record : _p.records[production]) {
      all.push_back(record);
      if (record != kNone) all[2] = _p.shapes[production] & kRecordLone;
    }
    if (std::ranges::adjacent_find(all.begin() + sites, all.end(),
                                   std::not_equal_to{}) == all.end())
      all.resize(std::min(all.size(), sites + 1));
    return all;
  }
  // Whether a production closes a record at some call site: at the first then,
  // `kNone` coming last.
  bool recorded(std::uint32_t production) const {
    const auto& records = _p.records[production];
    return !records.empty() && records.front() != kNone;
  }
  // A list starts by pushing its state (back == 0). Further turns return
  // to the list already on the stack, back frames below the new one.
  struct Turn {
    std::uint32_t list = kNone;
    std::uint32_t back = 0;
  };
  // All callers return to their own list state.
  static constexpr std::uint32_t kSomeList = kNone - 1;
  Turn turn_at(std::uint32_t from, std::uint32_t tail) {
    const PackedState& state = _p.states[tail];
    if (state.reduce == kNone || state.rereads() || tail >= 1u << 24) return {};
    const Production& prod = _cfg.productions[state.reduce];
    if (prod.rhs.size() < 2 || prod.rhs.size() > 0x100 ||
        prod.rhs[0] != nonterminal(prod.lhs) || prod.tested() || prod.implied ||
        prod.start || !prod.takes.empty() || recorded(state.reduce))
      return {};
    // With the empty list passed, the first item reduces over its caller.
    if (state.height == 1) {
      const auto& sites = _p.gotos[prod.lhs];
      const auto site =
          std::ranges::lower_bound(sites, from, {}, &PackedGoto::from);
      if (site != sites.end() && site->from == from &&
          _p.states[site->target].reduce == kNone)
        return {site->target, 0};
      return {};
    }
    if (state.height != prod.rhs.size()) return {};
    constexpr std::size_t kFewStates = 16;
    const auto under = _prefixes->ancestors(from, state.height - 2, kFewStates);
    if (under.size() != 1 || _p.states[under.front()].reduce != kNone)
      return {};
    return {under.front(), state.height - 1};
  }
  // The cell of a step that reduces `production` over `frames` frames: its
  // value numbers the reduction.
  Cell reduce_cell(std::uint32_t production, std::uint32_t frames, bool held) {
    auto& reduction = reached(production, frames, held);
    auto& step = reduction.steps[held];
    if (step == kNoToken) {
      step = _steps.number(
          reduction_step(production, frames, held, reduction.step));
    }
    const bool unit =
        held && frames == 1 && !_cfg.productions[production].tested();
    return {.value = reduction.number,
            .step = step,
            .extra = unit ? kUnitGap : kAnyGap};
  }

  // A step's expression, the step that enters each state it names, `$state;`,
  // and each cell, `@cell;`, given its number.
  std::string placed(std::string expression) const {
    for (auto at = expression.find_first_of("$@"); at != std::string::npos;
         at = expression.find_first_of("$@", at)) {
      const auto end = expression.find(';', at);
      const auto of = std::stoul(expression.substr(at + 1, end - at - 1));
      expression.replace(
          at, end - at + 1,
          std::to_string(expression[at] == '$' ? _enters[of] : _placeOf[of]));
    }
    return expression;
  }

  // The step that enters state `s` with no token: a read written for its
  // mode, per state for its row, and for the cells of a row of few.
  std::uint16_t entered(std::uint32_t s) {
    constexpr std::size_t kFewCells = 3;
    if (_p.states[s].whole)
      return _entering.number("&Drive<L>::template accepted_whole<M>");
    std::string read =
        "Drive<L>::template read_step<M, " +
        std::string(_p.states[s].indents ? "true, " : "false, ") +
        std::to_string(_p.states[s].mode);
    if (_perState) {
      const Row& row = _rows[s];
      read += ", " + std::to_string(_bases[s]);
      if (row.cells.size() <= kFewCells) {
        for (const auto& [terminal, cell] : row.cells)
          read += ", " + std::to_string(terminal) + ", " + std::to_string(cell);
      }
    }
    return _entering.number(read + ">()");
  }

  // The number of a cell, written once for all its terminals.
  std::uint32_t numbered(const Cell& cell) {
    const auto [at, fresh] =
        _numberOf.try_emplace(cell, static_cast<std::uint32_t>(_cells.size()));
    if (fresh) _cells.push_back(cell);
    return at->second;
  }

  // The cell that shifts the token in hand: its shift goes on to the step
  // that enters the state reached, `$state;`, and per state knows that state
  // and its element. A list pushes its state once, then keeps it.
  Cell shift_cell(std::uint32_t s, const PackedAction& action) {
    std::string shift =
        "Drive<L>::template shift_step<M" + shift_how(action) + ", ";
    const Turn turn = turn_at(s, action.value);
    if (_perState || turn.back) {
      // A shared shift keeps one step across its callers.
      const auto to = turn.back || (turn.list != kNone &&
                                    _predecessors[action.value].size() == 1)
                          ? turn.list
                          : action.value;
      shift += (_perState ? "$" + std::to_string(to) + ";"
                          : std::to_string(entered(to))) +
               ", " + (turn.back ? engine("kInPlace") : std::to_string(to)) +
               ", " +
               (_perState ? std::to_string(_p.element(action.entry))
                          : engine("kNoStack"));
      if (turn.back) shift += ", " + std::to_string(turn.back - 1);
    } else {
      const PackedState& to = _p.states[action.value];
      shift += std::to_string(
          to.reduce == kNone
              ? entered(action.value)
              : entering(reduce_cell(to.reduce, to.height, false).step));
    }
    return {.value = action.value,
            .step = _steps.number(shift + ">()"),
            .element = _p.element(action.entry),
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
  // The cell that reads the text again in `mode` for row `row` of state `s`:
  // its first and its second row are not named, for states to share the cell.
  Cell reread_cell(std::uint32_t s, std::uint32_t row,
                   std::uint16_t mode) const {
    return {.value = row == s               ? kNone
                     : row == second_row(s) ? kNone - 1
                                            : row,
            .step = kReread,
            .element = mode};
  }
  // The row of state `s` once its tests refused a token, where not its first.
  std::uint32_t second_row(std::uint32_t s) const {
    return static_cast<std::uint32_t>(_p.states.size()) + s;
  }
  // The cell of one action of state `s`; `rows` names its row per mode.
  Cell action_cell(std::uint32_t s, const PackedAction& action,
                   const std::map<std::uint16_t, std::uint32_t>& rows) {
    switch (action.kind) {
      case PackedAction::Kind::shift:
        return shift_cell(s, action);
      case PackedAction::Kind::reduce: {
        Cell cell = reduce_cell(action.value, action.frames, true);
        if (action.gap != kAnyGap) cell.extra = action.gap;
        return cell;
      }
      case PackedAction::Kind::accept:
        return {.step = kAccepted, .extra = action.gap};
      case PackedAction::Kind::reread:
        break;
    }
    const auto mode = static_cast<std::uint16_t>(action.value);
    return reread_cell(s, rows.at(mode), mode);
  }

  // An arm a run goes on from: `action` on the token in hand, read first as
  // `terminal` where the arm is of tied ones.
  void arm(const Cell& action, std::uint16_t terminal = kNoToken) {
    const std::uint32_t acts = numbered(action);
    _arms.push_back(
        terminal == kNoToken
            ? acts
            : numbered({.value = acts, .step = kTiedArm, .element = terminal}));
  }
  // The cell that stops a run on the arms from `first` on.
  Cell split_cell(std::size_t first, std::size_t rereads) {
    _splits.push_back(static_cast<std::uint32_t>(first));
    const std::size_t count = _arms.size() - first;
    if (count > UINT16_MAX)
      throw Refused("a state has too many actions on one token");
    return {.value = static_cast<std::uint32_t>(2 * _p.states.size() + first),
            .step = kSplit,
            .element = static_cast<std::uint16_t>(count),
            .extra = static_cast<std::uint16_t>(rereads)};
  }

  // The rows of state `s`, and those it takes once its tests refused the token:
  // without the terminals they name.
  void rows_of(std::uint32_t s) {
    const PackedState& state = _p.states[s];
    if (state.reduce != kNone) return;
    if (state.again == kNoMode) return rows_of(s, state, s);
    PackedState own = state;
    own.again = kNoMode;
    rows_of(s, state.untested(), second_row(s));
    rows_of(s, own, s, state.again);
  }

  // The rows of state `s` where it acts as `state`, row `home` the first: what
  // it does with the token in hand, by the ties of the mode that read it. Its
  // second row, for mode `again`, is written already where `again` is given.
  void rows_of(std::uint32_t s, const PackedState& state, std::uint32_t home,
               std::uint16_t again = kNoMode) {
    const std::vector<PackedAction>& actions = state.actions;
    // A row per set of ties its modes tell apart, its own mode's first.
    std::vector<std::pair<std::vector<Tied>, std::uint32_t>> variants;
    std::map<std::uint16_t, std::uint32_t> rowOf;
    state.eachMode([&](std::uint16_t mode) {
      if (rowOf.contains(mode)) return;
      _read[mode] = true;
      auto ties = ties_of(_cfg, _p, state, mode);
      auto known = std::ranges::find(
          variants, ties, [](const auto& v) -> const auto& { return v.first; });
      if (known == variants.end()) {
        std::uint32_t row = home;
        if (!variants.empty()) {
          row = static_cast<std::uint32_t>(_rows.size());
          _rows.emplace_back();
        }
        variants.emplace_back(std::move(ties), row);
        known = variants.end() - 1;
      }
      rowOf.emplace(mode, known->second);
    });
    // Its tests may refuse a token: cell `otherwise` reads its text again then.
    const auto tested_cell = [&](const PackedAction& a, const Cell& otherwise) {
      Cell made = action_cell(s, a, rowOf);
      made.otherwise = numbered(otherwise);
      return made;
    };
    const auto cell_of = [&](const PackedAction& a) {
      if (again == kNoMode || a.kind != PackedAction::Kind::reduce ||
          !std::ranges::binary_search(state.tested, a.terminal))
        return action_cell(s, a, rowOf);
      return tested_cell(a, reread_cell(s, second_row(s), again));
    };
    // The cells of the tokens it acts on. A cell of several actions stops the
    // run on arms: its actions, then its fallbacks: its implied tokens, the
    // terminals its fallback lexer left out, and that lexer.
    std::map<std::uint16_t, Cell> plain;
    const auto implies = [&](const PackedAction& a) { return a.implies(_cfg); };
    // Per left-out terminal, the cell that reads the text again as it alone.
    std::map<std::uint16_t, Cell> alone;
    const auto fall_back = [&](const PackedAction& reread,
                               std::uint16_t terminal = kNoToken) {
      for (const auto rival : _p.retryTerminals[reread.rivals])
        if (const auto found = alone.find(rival); found != alone.end())
          arm(found->second, terminal);
      arm(action_cell(s, reread, rowOf), terminal);
    };
    const auto split_of = [&](std::span<const PackedAction> cell) {
      const std::size_t first = _arms.size();
      const bool rereads = cell.back().kind == PackedAction::Kind::reread;
      for (const PackedAction& a : cell.first(cell.size() - rereads))
        arm(cell_of(a));
      const std::size_t lexical = _arms.size();
      if (rereads) fall_back(cell.back());
      const bool doubt = rereads && _arms.size() == first + 2;
      Cell made = split_cell(
          first, std::ranges::count_if(cell, implies) + _arms.size() - lexical);
      if (doubt) made.step = kDoubt;
      if (_arms.size() - first == cell.size()) {
        prefix_predictions(*_prefixes, _cfg, _p, s, made.value, cell);
        guard(made.value, first, cell);
      }
      return made;
    };
    for (const PackedAction& a : actions)
      for (const auto rival : _p.retryTerminals[a.rivals]) {
        const auto acts = state.acts(rival);
        if (acts.empty() || alone.contains(rival)) continue;
        const std::uint32_t only =
            numbered(acts.size() == 1 ? cell_of(acts.front()) : split_of(acts));
        alone[rival] = reread_cell(s, static_cast<std::uint32_t>(_rows.size()),
                                   _p.solo[rival]);
        _read[_p.solo[rival]] = true;
        _rows.emplace_back().cells.emplace_back(rival, only);
      }
    for (std::size_t i = 0; i < actions.size();) {
      std::size_t end = i + 1;
      while (end != actions.size() &&
             actions[end].terminal == actions[i].terminal)
        ++end;
      const std::uint16_t terminal = actions[i].terminal;
      const auto cell = std::span(actions).subspan(i, end - i);
      const auto taken = cell.subspan(1);
      const PackedAction& lone = cell.front();
      const bool asks =
          lone.kind == PackedAction::Kind::reduce && tested(lone.value);
      if (asks && taken.size() == 1 &&
          taken.front().kind == PackedAction::Kind::reread &&
          _p.retryTerminals[taken.front().rivals].empty() &&
          std::ranges::binary_search(state.lr->settled, terminal)) {
        plain[terminal] =
            tested_cell(lone, action_cell(s, taken.front(), rowOf));
      } else if (!taken.empty() && std::ranges::all_of(taken, implies) &&
                 !implies(lone) && lone.gap != kAnyGap &&
                 lone.kind != PackedAction::Kind::accept && !asks) {
        // Its gap alone may refuse it, for the implied tokens.
        const std::uint32_t otherwise =
            numbered(taken.size() == 1 ? action_cell(s, taken.front(), rowOf)
                                       : split_of(taken));
        PackedAction free = lone;
        free.gap = kAnyGap;
        Cell& made = plain[terminal] = action_cell(s, free, rowOf);
        made.extra = lone.gap;
        made.step = _steps.number("&Drive<L>::template guarded<M, " +
                                  _steps.all[made.step] + ", @" +
                                  std::to_string(otherwise) + ";>");
      } else if (cell.size() > 1) {
        plain[terminal] = split_of(cell);
      } else {
        plain[terminal] = cell_of(lone);
      }
      i = end;
    }
    for (const std::uint16_t terminal : state.passes)
      plain[terminal] = {.step = kPass};
    // Tied terminals try their ordinary actions before a matching terminal's
    // lexical fallback, first those all of them have: a later state then tells
    // the terminal.
    std::map<std::uint32_t, TieCheck> branches;
    const auto branch = [&](std::uint32_t id) {
      const auto [it, fresh] = branches.try_emplace(id);
      if (fresh) {
        std::vector<std::uint16_t> own;
        std::ranges::copy_if(_p.ties[id], std::back_inserter(own),
                             [&](auto t) { return state.reads(t); });
        std::map<PackedAction::Key, std::size_t> times;
        for (const auto t : own)
          for (const PackedAction& a : state.acts(t)) ++times[a.key(_cfg)];
        const auto common = [&](const PackedAction& a) {
          return own.size() > 1 && times[a.key(_cfg)] == own.size();
        };
        const std::size_t first = _arms.size();
        std::vector<PackedAction> taken;
        std::vector<std::uint16_t> told;
        const auto take = [&](const PackedAction& a, std::uint16_t terminal) {
          arm(cell_of(a), terminal);
          taken.push_back(a);
          told.push_back(terminal);
        };
        std::size_t implied = 0;
        for (const bool last : {false, true}) {
          const std::size_t before = _arms.size();
          for (const PackedAction& a : state.acts(own.front()))
            if (implies(a) == last && common(a)) take(a, kNoToken);
          for (const auto t : own)
            for (const PackedAction& a : state.acts(t))
              if (implies(a) == last && !common(a)) take(a, t);
          implied = _arms.size() - before;
        }
        const std::size_t lexical = _arms.size();
        for (const auto t : _p.ties[id])
          if (state.retries(t)) fall_back(state.on(t).back(), t);
        const Cell split = split_cell(first, implied + _arms.size() - lexical);
        if (_arms.size() == lexical)
          prefix_predictions(*_prefixes, _cfg, _p, s, split.value, taken, told);
        it->second = {split.value, split.element, split.extra, 0};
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
            .value = held == cells.end() ? 0 : numbered(held->second),
            .step = asking,
            .element = static_cast<std::uint16_t>(operand),
            .extra = static_cast<std::uint16_t>(operand >> 16)};
      };
      for (const auto& [held, id, others] : ties) {
        TieCheck& made = _ties.emplace_back(branch(id));
        made.others = tie_set(held, others);
        ask(held, kTie, _ties.size() - 1);
      }
      if (dedents) ask(kEndOfInput, kDedentAtEnd, row);
      for (const auto line : _cfg.lines) ask(line, kNewline, 0);
      Row& made = _rows[row];
      for (const auto& [terminal, cell] : cells)
        made.cells.emplace_back(terminal, numbered(cell));
    }
  }

  // A state that only reduces is entered by its reduction: with no token
  // where a shift or a reduction made with none leads to it, with one in
  // hand where a reduction made with one does. Entered otherwise, it refuses.
  void lone_states() {
    const auto enter = [&](std::uint32_t state, bool held) {
      const PackedState& to = _p.states[state];
      if (to.reduce != kNone) reached(to.reduce, to.height, held);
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
      const bool gives = !held || _givesBack[production];
      if (std::exchange(followed[prod.lhs][held][gives], true)) continue;
      for (const PackedGoto& site : _p.gotos[prod.lhs]) {
        if (gives || _p.states[site.target].rereads())
          enter(site.target, false);
        if (held) enter(site.target, true);
      }
    }
    for (std::uint32_t s = 0; s < _p.states.size(); ++s) {
      const PackedState& state = _p.states[s];
      if (state.reduce == kNone) continue;
      const auto found = _reduced.find({state.reduce, state.height});
      const bool reached =
          found != _reduced.end() && found->second.reached[false];
      _enters[s] =
          entering(reached ? reduce_cell(state.reduce, state.height, false).step
                           : kRefuse);
      if (found == _reduced.end()) continue;
      const Reduction& lone = found->second;
      if (lone.number > UINT16_MAX)
        throw Refused("the grammar has too many distinct reductions");
      _rows[s].reduction = static_cast<std::uint16_t>(lone.number);
      if (lone.reached[true])
        _rows[s].otherwise =
            numbered(reduce_cell(state.reduce, state.height, true));
    }
  }

  // The place of a goto's entry among those of its nonterminal.
  std::uint32_t site_at(std::uint32_t nt, const PackedGoto& site) const {
    const auto& sites = _p.siteEntries[nt];
    return static_cast<std::uint32_t>(
        std::ranges::lower_bound(sites, site.entry) - sites.begin());
  }

  // The first occurrence of each row. Keep only indices in the set.
  static std::vector<std::uint32_t> first_rows(const auto& rows) {
    const auto less = [&](auto a, auto b) { return rows[a] < rows[b]; };
    std::set<std::uint32_t, decltype(less)> seen(less);
    std::vector<std::uint32_t> first(rows.size());
    for (std::uint32_t r = 0; r < rows.size(); ++r)
      first[r] = *seen.insert(r).first;
    return first;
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
    const auto byColumns = [&](auto a, auto b) { return rows[a] < rows[b]; };
    std::map<std::uint32_t, std::size_t, decltype(byColumns)> next(byColumns);
    std::vector<std::uint32_t> base(rows.size(), 0);
    std::size_t lowest = 0;
    width = 0;
    for (const std::uint32_t r : order) {
      const std::vector<std::uint32_t>& columns = rows[r];
      const std::uint32_t first = columns.front();
      std::size_t& from = next[r];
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
      width = std::max(width, at + columns.back() + 1);
      used.resize((width + 63) / 64);
      for (const auto c : columns)
        used[(at + c) / 64] |= std::uint64_t{1} << ((at + c) % 64);
      from = at + 1;
      base[r] = static_cast<std::uint32_t>(at);
      while (lowest < width && ((used[lowest / 64] >> (lowest % 64)) & 1))
        ++lowest;
    }
    for (std::uint32_t r = 0; r < rows.size(); ++r)
      if (rows[r].empty()) base[r] = static_cast<std::uint32_t>(width);
    return base;
  }

  // Gives cells alike one number, those whose step reads what they hold last,
  // by step.
  void settle_cells() {
    // A cell names only cells and arms numbered before it.
    const auto from = static_cast<std::uint32_t>(2 * _p.states.size());
    std::vector<std::uint32_t> same;
    Interned<std::vector<std::uint32_t>> lists(_armNumbers);
    // Before the arms of a split stand its guard and the way of its prediction,
    // where the language has some.
    _prefixes->share();
    const std::uint32_t leading = predicts() ? 2 : 0;
    std::set<std::uint32_t> before;
    const auto place = [&](std::uint32_t& split) {
      std::vector<std::uint32_t> arms;
      if (leading != 0) {
        const auto guard = _guardOf.find(split);
        arms.push_back(guard == _guardOf.end() ? 0 : guard->second);
        const auto way = _prefixes->cells.find(split);
        arms.push_back(way == _prefixes->cells.end() ? 0 : way->second + 1);
      }
      const auto next = std::ranges::upper_bound(_splits, split - from);
      const auto end = next == _splits.end() ? _arms.size() : *next;
      for (std::size_t a = split - from; a < end; ++a)
        arms.push_back(same[_arms[a]]);
      const auto at = static_cast<std::uint32_t>(lists.at(arms));
      for (std::uint32_t i = 0; i < leading; ++i) before.insert(at + i);
      split = from + at + leading;
    };
    const auto names_cell = [](const Cell& cell) {
      return cell.step <= kTie || cell.step == kTiedArm;
    };
    std::vector<TieCheck> checks;
    Interned checkOf(checks);
    _numberOf.clear();
    for (std::uint32_t at = 0; at < _cells.size(); ++at) {
      Cell& cell = _cells[at];
      if (names_cell(cell)) cell.value = same[cell.value];
      cell.otherwise = same.empty() ? 0 : same[cell.otherwise];
      if (cell.step == kSplit || cell.step == kDoubt) place(cell.value);
      if (cell.step == kTie) {
        TieCheck check = _ties[cell.element | std::uint32_t{cell.extra} << 16];
        place(check.first);
        const std::uint32_t number = checkOf.at({check});
        cell.element = static_cast<std::uint16_t>(number);
        cell.extra = static_cast<std::uint16_t>(number >> 16);
      }
      same.push_back(_numberOf.try_emplace(cell, at).first->second);
    }
    _ties.swap(checks);

    const auto shares = [&](std::uint32_t at) {
      return _cells[at].step < kRefuse ? _cells[at].step + 1 : 0;
    };
    std::vector<std::uint32_t> order;
    for (std::uint32_t at = 0; at < same.size(); ++at)
      if (same[at] == at) order.push_back(at);
    std::ranges::stable_sort(order, {}, shares);
    _lone = static_cast<std::size_t>(std::ranges::count(order, 0, shares));
    _placeOf.resize(same.size());
    for (std::uint32_t at = 0; at < order.size(); ++at)
      _placeOf[order[at]] = at;
    for (std::uint32_t at = 0; at < same.size(); ++at)
      _placeOf[at] = _placeOf[same[at]];

    _rereads = static_cast<std::uint32_t>(
        std::ranges::lower_bound(order, kReread + 1, {}, shares) -
        order.begin());
    std::vector<Cell> cells;
    for (const auto at : order) {
      Cell cell = _cells[at];
      if (names_cell(cell)) cell.value = _placeOf[cell.value];
      if (cell.otherwise != 0) {
        const std::uint32_t number = _placeOf[cell.otherwise] - _rereads + 1;
        if (number > 0xFFFF)
          throw Refused("the grammar takes too many kinds of steps");
        cell.element = static_cast<std::uint16_t>(number);
      }
      cells.push_back(cell);
    }
    _cells.swap(cells);
    for (std::uint32_t at = 0; at < _armNumbers.size(); ++at)
      if (std::uint32_t& arm = _armNumbers[at]; !before.contains(at))
        arm = _placeOf[arm];
    for (Row& row : _rows) {
      row.otherwise = _placeOf[row.otherwise];
      for (auto& cell : row.cells | std::views::values) cell = _placeOf[cell];
    }
  }

  // The rows in blocks of `kRowBlock` cells, up to the text no terminal reads:
  // a row is the numbers of its blocks, and rows and blocks are written once.
  // Rows that all fit in `kWholeRows` bytes are written whole instead.
  void pack() {
    settle_cells();
    const std::size_t blocks = _cfg.terminals.size() / kRowBlock + 1;
    Interned<std::vector<std::uint32_t>> blockAt(_blocks), rowAt(_blockOf);
    for (const Row& row : _rows) {
      std::vector<std::uint32_t> cells(blocks * kRowBlock, row.otherwise);
      for (const auto& [terminal, cell] : row.cells) cells[terminal] = cell;
      std::vector<std::uint32_t> numbers;
      for (auto at = cells.begin(); at != cells.end(); at += kRowBlock)
        numbers.push_back(blockAt.at({at, at + kRowBlock}) / kRowBlock);
      _bases.push_back(rowAt.at(numbers));
    }
    if (_blockOf.size() * kRowBlock * (_cells.size() > 0x100 ? 2 : 1) >
        kWholeRows)
      return;
    std::vector<std::uint32_t> cells;
    for (const std::uint32_t block : _blockOf) {
      const auto at = _blocks.begin() + block * kRowBlock;
      cells.insert(cells.end(), at, at + kRowBlock);
    }
    _blocks = std::move(cells);
    _blockOf.clear();
    for (std::uint32_t& base : _bases) base *= kRowBlock;
  }

  // A tie check as the code and the tables write it.
  static std::string tie_check(const TieCheck& check) {
    return engine("TieCheck") +
           initializer(check.first, check.count, check.rereads, check.others);
  }

  // Three fields as the word a table holds.
  static std::uint64_t cell_word(std::uint32_t low, std::uint16_t mid,
                                 std::uint16_t high) {
    return low | std::uint64_t{mid} << 32 | std::uint64_t{high} << 48;
  }

  // The tables of the steps.
  void transitions() {
    step_table(engine("ActionCell"), "cells",
               _cells | std::views::transform([](const Cell& cell) {
                 return initializer(
                     cell.value,
                     cell.element | std::uint32_t{cell.extra} << 16);
               }),
               12);
    narrow("blocks", _blocks);
    narrow("blockOf", _blockOf);
    narrow("arms", _armNumbers);
    narrow("rows", _bases);
    narrow("enters", _enters);
    narrow("reductionOf",
           std::views::transform(std::span(_rows).first(_p.states.size()),
                                 &Row::reduction));

    // Per nonterminal, where it leads from each state it is reduced over.
    using Lead = std::pair<std::uint32_t, std::array<std::uint64_t, 2>>;
    std::vector<std::vector<Lead>> ledFrom(_p.gotos.size());
    for (std::uint32_t nt = 0; nt < _p.gotos.size(); ++nt) {
      if (_ends[nt].single) continue;
      for (const PackedGoto& site : _p.gotos[nt]) {
        const auto id = static_cast<std::uint16_t>(site_at(nt, site));
        const Turn turn = turn_at(site.from, site.target);
        const std::uint32_t to = turn.list != kNone ? turn.list : site.target;
        const std::uint64_t tail =
            turn.list != kNone ? site.target << 8 | turn.back : 0;
        ledFrom[nt].emplace_back(
            site.from,
            std::array<std::uint64_t, 2>{
                cell_word(
                    to, _enters[to],
                    id | (_p.states[to].rereads() ? GotoCell::kRereads : 0)),
                _bases[to] | tail << 32});
      }
    }
    // Per state, its columns and where they lead; the columns most states
    // hold come first.
    std::vector<std::uint32_t> order(ledFrom.size()), columnOf(ledFrom.size());
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, std::greater{}, [&](std::uint32_t nt) {
      return _alike[nt] == nt ? ledFrom[nt].size() : 0;
    });
    std::vector<std::vector<Lead>> leads(_p.states.size());
    for (std::uint32_t column = 0; column < order.size(); ++column) {
      const std::uint32_t nt = order[column];
      columnOf[nt] = column;
      if (_alike[nt] == nt)
        for (const auto& [from, cell] : ledFrom[nt])
          leads[from].emplace_back(column, cell);
    }
    for (std::uint32_t nt = 0; nt < _alike.size(); ++nt)
      columnOf[nt] = ledFrom[nt].empty() ? 0 : columnOf[_alike[nt]];
    const auto like = first_rows(leads);
    std::vector<std::vector<std::uint32_t>> columns(leads.size());
    for (std::uint32_t s = 0; s < leads.size(); ++s)
      if (like[s] == s)
        for (const auto& [column, cell] : leads[s])
          columns[s].push_back(column);
    std::size_t width = 0;
    const std::vector<std::uint32_t> gotoBases = comb(columns, width);
    std::vector<std::uint64_t> words;
    Interned<std::vector<std::uint64_t>> known(words);
    std::vector<std::uint32_t> gotos(std::max<std::size_t>(width, 1));
    for (std::uint32_t s = 0; s < leads.size(); ++s)
      if (like[s] == s)
        for (const auto& [column, cell] : leads[s])
          gotos[gotoBases[s] + column] =
              known.number({cell.begin(), cell.end()}) - 1;
    step_table("::std::uint64_t", "gotoWords", words, 12);
    narrow("gotoOf", gotos);
    narrow("gotoBase",
           like | std::views::transform([&](auto s) { return gotoBases[s]; }));

    table(engine("TieCheck"), "kLrTieChecks",
          std::views::transform(_ties, tie_check), 4, "{}");
    table("::std::uint64_t", "kLrTieSets", _tieSets);
    const auto form_of = [](const TerminalForm& f) {
      return initializer(initializer(f.matched[0], f.matched[1], f.matched[2]),
                         f.late, f.walked);
    };
    table(engine("TerminalForm"), "kLrForms",
          std::views::transform(_forms, form_of), 6);

    // One row per outer entry. Column zero holds the child with no element.
    const auto column = [&](std::uint32_t inner) {
      return static_cast<std::uint16_t>(_p.element(inner) + 1);
    };
    std::vector<std::vector<std::uint32_t>> inners(_cfg.entries.size());
    for (const auto& [outer, inner] : _p.fused | std::views::keys)
      inners[outer].push_back(column(inner));
    for (auto& row : inners) std::ranges::sort(row);
    std::size_t slots = 0;
    const auto fuseAt = comb(inners, slots);
    std::vector<ElementId> map(std::max<std::size_t>(slots, 1));
    for (const auto& [pair, result] : _p.fused)
      map[fuseAt[pair.first] + column(pair.second)] = _p.element(result);

    // The records, one per call site where they differ, each run written
    // once: each word a record and, above it, its fuse row.
    std::vector<std::uint64_t> records;
    Interned<std::vector<std::uint64_t>> runs(records);
    Interned<std::vector<std::string>> taken(_takes);
    std::vector<std::string> values;
    for (const auto& [production, frames] : _reductionsMade) {
      const Production& prod = _cfg.productions[production];
      std::vector<std::uint64_t> run;
      for (const auto entry : _p.records[production]) {
        const auto fuse =
            entry != kNone && (_p.shapes[production] & kRecordLone)
                ? fuseAt[entry]
                : 0;
        run.push_back(_p.element(entry) | std::uint64_t{fuse} << 32);
      }
      const bool bySite =
          std::ranges::adjacent_find(run, std::not_equal_to{}) != run.end();
      const std::uint64_t record = bySite        ? runs.at(run)
                                   : run.empty() ? kNoElement
                                                 : run.front();
      // Where every site leads to one state, its goto, and the cell a token in
      // hand takes there where that state only reduces.
      const bool one = _ends[prod.lhs].single;
      const std::uint32_t target = one ? _p.gotos[prod.lhs].front().target : 0;
      const Turn turn = _ends[prod.lhs].all;
      const bool told = turn.list == kSomeList;
      const std::uint32_t to = turn.list != kNone && !told ? turn.list : target;
      const std::uint32_t next =
          one && _ends[prod.lhs].reduces ? _rows[target].otherwise : 0;
      // Each taken symbol has a fixed distance from the end of the stack.
      std::vector<std::string> takes;
      for (std::size_t at = 0; at < prod.takes.size(); ++at)
        if (prod.takes[at] != kNone) {
          const auto frame = frames - (prod.rhs.size() - at);
          takes.push_back(initializer(frame, fuseAt[prod.takes[at]]));
        }
      const auto first = takes.empty() ? 0 : taken.at(takes);
      const std::string site =
          !one ? "{}"
               : initializer(
                     told ? engine("kNoStack") : std::to_string(to),
                     told ? 0 : _enters[to],
                     !told && _p.states[to].rereads() ? GotoCell::kRereads : 0,
                     told ? 0 : _bases[to],
                     turn.list == kNone
                         ? ""
                         : std::format("{},{}", target, turn.back));
      values.push_back(initializer(
          columnOf[prod.lhs], frames, static_cast<std::uint32_t>(record),
          record >> 32, next, site, bySite,
          takes.empty() ? ""
                        : std::format("{},{}", first, first + takes.size())));
    }
    _declared += "inline ";
    emit_array(_declared, engine("Reduction"), "kLrReductions", values, 4,
               "{}");
    step_table("::std::uint64_t", "records", records);
    step_table("::std::uint16_t", "fuseMap", map);
    _tables += "constexpr StepTables kSteps = {\n" + _stepValues + "};\n";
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
      const std::string from = m + ".src + tok.begin()";
      // A token a repair invents has no text: it holds a test of the gap
      // before it, of the tokens read from it, or of a word it may spell. An
      // implied token is left out only where the text says so.
      const std::string invented =
          "(tok.head & kReplaced) != 0 && tok.end == " + from;
      const auto heldBefore = [&](const std::string& held) {
        return prod.implied ? held : "((" + invented + ") || " + held + ")";
      };
      if (prod.readsText(test)) {
        // The token is one the test names, or its whole text reads as one in
        // the test's alphabet, which skips its trivia, as it does before the
        // end of the text. A dedent where the text ends stands for its end.
        const bool ends = std::ranges::count(test.ahead, kEndOfInput) != 0;
        const bool dedents = _cfg.dedent != 0 && ends;
        const std::string terminal =
            dedents
                ? "(tok.terminal() == " + std::to_string(_cfg.dedent) + " && " +
                      from + " == " + m + ".end ? 0 : tok.terminal())"
                : "tok.terminal()";
        std::string in, read, word;
        for (const std::uint16_t t : test.ahead) {
          const bool localEnd = t == kEndOfInput && !test.shadows.empty() &&
                                test.shadows.front() == t;
          if (!in.empty()) in += " || ";
          const auto matches = terminal + " == " + std::to_string(t);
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
                                  listed + "; } }(" + terminal + ")";
          in += " || (" + may +
                " && [&] { "
                "const Token a = m.observed(" +
                m + ".t.modes[" + alphabet + "].read(" + m + ", " +
                (ends ? terminal + " == 0 ? p : " : "") + from + ", " +
                alphabet + ")); return (" + read +
                ") && (a.begin() != tok.begin() || a.end "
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
        parts.push_back(
            heldBefore("Drive<L>::condition<" +
                       std::string(test.unless ? "true" : "false") + ">(m, " +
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
      // It asks nothing more than the state's actions already do.
      if (parts.empty()) {
        holds.clear();
        break;
      }
      holds += (holds.empty() ? "(" : " || (") + all_of(parts) + ")";
    }
    // The gap's beginning is looked up only for a production that tests it.
    const bool gaps = std::ranges::any_of(prod.tests, [](const Test& t) {
      return t.gap != Test::Gap::any && t.gap != Test::Gap::line;
    });
    if (ahead && !holds.empty())
      holds =
          "m.lexing().check([](Machine& m, [[maybe_unused]] const char* p, "
          "[[maybe_unused]] const char* gap, Token tok, "
          "[[maybe_unused]] Indented indent) { return " +
          holds + "; }, p, " + (gaps ? gapFrom : "p") + ", tok, m.indented)";
    return holds;
  }

  // Whether `production` has tests a token in hand must hold: function
  // `holds` of its number, written once.
  bool tested(std::uint32_t production) {
    const auto [at, fresh] = _holds.try_emplace(production);
    if (fresh) at->second = holds_of(_cfg.productions[production]);
    return !at->second.empty();
  }

  // The code that leaves out the arms of `cell`, those from `first` on, whose
  // own test fails, where that can leave a single one.
  void guard(std::uint32_t cell, std::size_t first,
             std::span<const PackedAction> arms) {
    if (arms.size() > 31) return;
    std::string tests;
    std::uint32_t implied = 0, reread = 0;
    unsigned unconditional = 0;
    for (std::size_t a = 0; a < arms.size(); ++a) {
      const std::uint32_t bit = 1u << a;
      if (arms[a].implies(_cfg)) implied |= bit;
      if (arms[a].kind == PackedAction::Kind::reread) reread |= bit;
      // One whose test fails may read the text again.
      if (arms[a].kind == PackedAction::Kind::reduce && tested(arms[a].value) &&
          _cells[_arms[first + a]].otherwise == 0)
        std::format_to(std::back_inserter(tests),
                       "      if (!holds{}(m, p, tok)) arms &= ~{}u;\n",
                       arms[a].value, bit);
      else if (!arms[a].implies(_cfg) && ++unconditional == 2)
        return;
    }
    if (tests.empty()) return;
    // An implied token is taken only where no other action holds, and the text
    // is not read again where one is.
    const auto drop = [&](std::uint32_t where, std::uint32_t dropped) {
      std::format_to(std::back_inserter(tests),
                     "      if ((arms & {}u) != 0) arms &= ~{}u;\n", where,
                     dropped);
    };
    if (implied != 0) {
      drop(~(implied | reread), implied);
      if (reread != 0) drop(implied, reread);
    }
    _guardOf.emplace(
        cell, _guards.number(std::format("      arms = {}u;\n{}",
                                         (1u << arms.size()) - 1, tests)) +
                  1);
  }

  // Whether the drive predicts any cell's arm.
  bool predicts() const {
    return !_prefixes->cells.empty() || !_guardOf.empty();
  }

  const Cfg& _cfg;
  const Packed& _p;
  std::optional<PrefixPredictions> _prefixes;
  // The guards, each the code of a case of `alive`, and one past the number of
  // each cell's.
  Steps _guards;
  std::map<std::uint32_t, std::uint32_t> _guardOf;
  // Per state, the states a step enters it from.
  std::vector<std::vector<std::uint32_t>> _predecessors;
  // Per production, whether the token read for its tests goes back to the text.
  std::vector<bool> _givesBack;
  // Per production asked, its tests as function `holds` writes them: empty
  // for none.
  std::map<std::uint32_t, std::string> _holds;
  std::string _out;
  // The plain tables, defined in a unit of their own, and their declarations.
  std::string _tables;
  std::string _declared;
  // The tables of the steps: their declarations, values and names in `L`.
  std::string _stepTables, _stepValues, _stepNames;
  // The steps asked for, each an expression of a function over machine `M`;
  // and the reductions in the order they were first reached, with and
  // without a token in hand.
  Steps _steps, _entering;
  std::vector<std::pair<std::uint32_t, bool>> _reduces;
  // Reductions by production and frame count, their numbers by what they do,
  // and the first pair of each number.
  std::map<std::pair<std::uint32_t, std::uint32_t>, Reduction> _reduced;
  std::unordered_map<std::vector<std::uint32_t>, std::uint32_t, WordsHash>
      _reductionOf;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> _reductionsMade;
  // Whether the readings of a text may be several, and what orders them.
  const bool _ordered;
  // The symbols that take an entry, shared across reductions.
  std::vector<std::string> _takes;
  // The rows of cells, the states' first; the arms of the cells with several
  // actions.
  struct Row {
    // Each terminal and the number of its cell.
    std::vector<std::pair<std::uint16_t, std::uint32_t>> cells;
    std::uint32_t otherwise = 0;
    std::uint16_t reduction = 0;
  };
  std::vector<Row> _rows;
  std::map<Cell, std::uint32_t> _numberOf;
  std::vector<std::uint32_t> _arms;
  // Where the arms of each split begin.
  std::vector<std::uint32_t> _splits;
  // The cells, each once, the arms by number, the slots of the rows, and per
  // row its base.
  std::vector<Cell> _cells;
  std::size_t _lastAccept = 0;
  // The first cell whose step is shared; per number given, the final one.
  std::size_t _lone = 0;
  // The first cell that reads a text again.
  std::uint32_t _rereads = 0;
  std::vector<std::uint32_t> _placeOf;
  std::vector<std::uint32_t> _armNumbers, _blocks, _blockOf, _bases;
  // The size of a second-level cache.
  static constexpr std::size_t kWholeRows = 2 * 1024 * 1024;
  // Per state, the step that enters it with no token; whether the machine's
  // reads and shifts are written per state.
  std::vector<std::uint16_t> _enters;
  bool _perState = false;
  std::vector<TieCheck> _ties;
  std::vector<std::uint64_t> _tieSets;
  Interned<std::vector<std::uint64_t>> _tieSetAt{_tieSets};
  std::vector<TerminalForm> _forms;
  struct Ends {
    Turn all;
    // Whether its gotos have exactly one target and tree entry.
    bool single = false;
    bool some = false;
    bool reduces = false;
    bool rereads = false;
  };
  std::vector<Ends> _ends;
  // Per nonterminal, the first that leads alike; they share a goto column.
  std::vector<std::uint32_t> _alike;
  // Whether the language hides trivia: a shift then writes what was read.
  bool _hides = false;
  // The modes a lexer is written for.
  std::vector<bool> _read;
  // The functions that read a token by the automaton's first steps: each
  // body once, numbered in the order met.
  std::map<std::string, std::size_t, std::less<>> _openings;
  std::vector<const std::string*> _openingBodies;
};

}  // namespace

void emit_drive(const Cfg& cfg, const Packed& packed,
                const LanguageNames& names, WriteSource write) {
  Emitter(cfg, packed).run(names, write);
}

}  // namespace cursiv::engine::gen
