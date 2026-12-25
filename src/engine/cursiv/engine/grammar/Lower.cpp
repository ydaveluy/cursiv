#include "cursiv/engine/grammar/Lower.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include "cursiv/engine/grammar/StrongComponents.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/utils/Descent.hpp"

namespace cursiv::engine::gen {

using detail::Descent;

namespace {

class Lowering {
 public:
  Lowering(GrammarImage& image, const LowerDesc& desc) : _image(image) {
    if (desc.rows.size() > kActionLimit)
      throw Refused("the grammar publishes too many actions");
    for (std::size_t i = 0; i < desc.rows.size(); ++i)
      _action.emplace(desc.rows[i], static_cast<std::uint16_t>(i));
    _cfg.rows.assign(desc.rows.begin(), desc.rows.end());
  }

  Cfg run() {
    add_terminal({.name = "end of input"});
    _cfg.nonterminals = 1;
    inspect_rules(0);
    for (auto rule : _image.trivia.ignored)
      _cfg.terminals[terminal_of(_image.rule(*rule))].trivia = Trivia::ignored;
    for (auto rule : _image.trivia.hidden)
      _cfg.terminals[terminal_of(_image.rule(*rule))].trivia = Trivia::hidden;
    _region = region_of(_image.trivia);
    brackets(_image.indentOpen, _cfg.opens);
    brackets(_image.indentBlock, _cfg.blocks);
    brackets(_image.indentClose, _cfg.closes);
    // A bracket opens, opens a block or closes: one of the three.
    std::vector<std::uint16_t> named(_cfg.opens);
    named.insert(named.end(), _cfg.blocks.begin(), _cfg.blocks.end());
    named.insert(named.end(), _cfg.closes.begin(), _cfg.closes.end());
    std::ranges::sort(named);
    if (std::ranges::adjacent_find(named) != named.end())
      throw Refused(
          "a bracket is named by more than one of indent_open, indent_block "
          "and "
          "indent_close");
    if (_image.indentNewline != kNoImage)
      _cfg.lines.assign(1, _cfg.newline = terminal_of(_image.indentNewline));
    const Symbol entry = rule_symbol(0);
    if (is_terminal(entry)) throw Refused("the entry is a terminal");
    _cfg.productions.emplace_back().rhs = {entry};
    // Rules are lowered as they are met: a rule's productions follow those of
    // the rules met before it. A node rule's record hands back the node its
    // body built, a data rule's converts what it read.
    for (std::size_t at = 0; at < _cfg.rules.size(); ++at) {
      const auto [rule, nt, region] = _cfg.rules[at];
      _region = region;
      _rule = rule;
      const ImageStageDesc& stage = _image.stage(rule);
      if (stage.kind == ImageRuleKind::infix) {
        infix(nt, stage);
        continue;
      }
      const RowDesc* const closing =
          stage.kind == ImageRuleKind::node ? stage.closeRow : stage.convertRow;
      // No action is published for a data rule only conditions read: its
      // record writes nothing.
      const auto action = _action.find(closing);
      const bool silent =
          stage.kind == ImageRuleKind::data && action == _action.end();
      if (stage.kind == ImageRuleKind::data && !silent)
        _cfg.dataRules.emplace_back(action->second, nt);
      detail::descend(alternatives(body_of(rule), nt,
                                   silent ? kNone : entry_of(closing), {}));
    }
    _cfg.index_productions();
    operator_copies();
    newline_trivia();
    return std::move(_cfg);
  }

 private:
  // Copies the operator starts that several levels share, one per level and
  // place. An indentation token has no text to copy: refused.
  // Guarded operators leave their operands where their tests fail.
  void operator_copies() {
    if (_cfg.infixes.empty()) return;
    // The nonterminals that may read nothing.
    std::vector<bool> blank = _cfg.nullable();
    // The symbols production `p` may begin with, each with its place in it.
    const auto leading = [&](std::uint32_t p, auto&& each) {
      for (std::size_t i = 0; i < _cfg.productions[p].rhs.size(); ++i) {
        const Symbol s = _cfg.productions[p].rhs[i];
        each(i, s);
        if (is_terminal(s) || !blank[index_of(s)]) break;
      }
    };
    std::vector<std::uint32_t> work;
    // Ownership saturates after two levels meet, so shared starts are not
    // walked again for each level that reaches them.
    constexpr std::uint32_t kSeveral = kNone - 1;
    // Per place, the terminals several levels start with and the nonterminals
    // that may begin with one: each level reads its own copy of them.
    std::set<std::pair<std::uint32_t, Symbol>> split;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> levels;
    struct Opening {
      std::uint32_t last, guard;
    };
    struct Read {
      std::map<Symbol, Opening> starts;
      std::vector<std::uint32_t> nodes;
    };
    std::vector<Read> read(_cfg.infixes.size());
    for (std::uint32_t x = 0; x < _cfg.infixes.size(); ++x) {
      const auto& table = _cfg.infixes[x];
      const auto base = static_cast<std::uint32_t>(levels.size());
      for (std::uint32_t l = 0; l < table.levels.size(); ++l) {
        levels.emplace_back(x, l);
        if (table.levels[l].group != Association::Postfix)
          read[x].nodes.push_back(l);
      }
      for (std::uint32_t place = x << 1; place < (x << 1) + 2; ++place) {
        std::map<Symbol, std::uint32_t> opens;
        std::map<Symbol, std::vector<std::uint32_t>> readers;
        for (std::uint32_t l = 0; l < table.levels.size(); ++l) {
          const auto& told = table.levels[l];
          if ((told.group == Association::Prefix) != ((place & 1) != 0))
            continue;
          opens.emplace(nonterminal(told.operators), base + l);
          work.push_back(told.operators);
        }
        while (!work.empty()) {
          const std::uint32_t at = work.back();
          work.pop_back();
          const auto owner = opens.at(nonterminal(at));
          for (const std::uint32_t p : _cfg.productionsOf[at])
            leading(p, [&](std::size_t, Symbol s) {
              readers[s].push_back(at);
              const auto [begun, fresh] = opens.try_emplace(s, owner);
              if (!fresh) {
                if (begun->second == owner || begun->second == kSeveral) return;
                begun->second = kSeveral;
                if (is_terminal(s) && _cfg.terminals[s].body == kNoImage)
                  throw Refused(
                      "two levels of an infix rule start with the same "
                      "indentation token");
              }
              if (!is_terminal(s)) work.push_back(index_of(s));
            });
        }
        std::vector<Symbol> shared;
        for (const auto& [s, owner] : opens)
          if (is_terminal(s) && owner == kSeveral) shared.push_back(s);
        while (!shared.empty()) {
          const Symbol s = shared.back();
          shared.pop_back();
          if (split.emplace(place, s).second)
            for (const std::uint32_t nt : readers[s])
              shared.push_back(nonterminal(nt));
        }
      }
    }
    // Each level rewrites its own starts. A walk carries the conjunction of
    // gap-only nonterminals in `tested`; kNone means no common guard.
    struct Walk {
      std::uint32_t nt, guard;
    };
    std::vector<std::vector<std::uint32_t>> tested;
    std::map<std::vector<std::uint32_t>, std::uint32_t> listed;
    const auto and_then = [&](std::uint32_t guard,
                              std::span<const std::uint32_t> more) {
      std::span<const std::uint32_t> prior;
      if (guard != kNone) prior = tested[guard];
      std::vector<std::uint32_t> list;
      list.reserve(prior.size() + more.size());
      std::ranges::set_union(prior, more, std::back_inserter(list));
      const auto [known, fresh] =
          listed.try_emplace(list, static_cast<std::uint32_t>(tested.size()));
      if (fresh) tested.push_back(std::move(list));
      return known->second;
    };
    // Gap-only nonterminals keep their conjunction of tests in `tested`;
    // alternatives stay whole. Other nonterminals are `kSeveral`.
    constexpr std::uint32_t kUntold = kNone - 2, kOpen = kNone - 3;
    std::vector<std::uint32_t> gaps, ways, seen(_cfg.nonterminals, kNone),
        entered(_cfg.nonterminals, kNone);
    // One condition per nonterminal whose tests a node must negate.
    std::map<std::uint32_t, std::uint32_t> asks;
    const auto ask = [&](std::uint32_t nt) {
      const auto [known, fresh] = asks.try_emplace(nt);
      if (!fresh) return known->second;
      const Production& first =
          _cfg.productions[_cfg.productionsOf[nt].front()];
      const std::uint32_t rule = first.rule;
      known->second = _cfg.addCondition(nt, first.region);
      _cfg.productions.back().rule = rule;
      _cfg.productionsOf.emplace_back(1, _cfg.conditions.back());
      return known->second;
    };
    const auto gaps_of = [&](std::uint32_t nt) {
      gaps.resize(_cfg.nonterminals, kUntold);
      for (std::vector<std::uint32_t> open{nt}; !open.empty();) {
        const std::uint32_t at = open.back();
        if (gaps[at] != kUntold && gaps[at] != kOpen) {
          open.pop_back();
          continue;
        }
        gaps[at] = kOpen;
        const std::size_t waits = open.size();
        ways.clear();
        for (const std::uint32_t p : _cfg.productionsOf[at]) {
          const Production& q = _cfg.productions[p];
          std::uint32_t list = kSeveral;
          if (q.rhs.empty() && q.tests.size() == 1 &&
              q.tests.front().ahead.empty() && q.tests.front().condition == 0 &&
              q.tests.front().gap != Test::Gap::any) {
            list = and_then(kNone, std::span(&at, 1));
          } else if (!q.rhs.empty() && q.tests.empty() &&
                     std::ranges::all_of(q.rhs, [&](Symbol s) {
                       return !is_terminal(s) && blank[index_of(s)];
                     })) {
            list = kNone;
            for (const Symbol s : q.rhs) {
              const std::uint32_t read = gaps[index_of(s)];
              if (read == kUntold)
                open.push_back(index_of(s));
              else if (list != kSeveral)
                list = read >= kOpen ? kSeveral : and_then(list, tested[read]);
            }
          }
          ways.push_back(list);
        }
        if (open.size() != waits) continue;
        std::uint32_t list = ways.size() == 1 ? ways.front() : kSeveral;
        if (ways.size() > 1 && std::ranges::none_of(ways, [&](std::uint32_t w) {
              return w == kSeveral;
            })) {
          list = and_then(kNone, std::span(&at, 1));
        }
        gaps[at] = list;
        open.pop_back();
      }
      return gaps[nt];
    };
    std::vector<Walk> walk;
    std::map<std::pair<Symbol, std::uint32_t>, Symbol> copies;
    std::map<Symbol, std::uint32_t> guards;
    // The terminal each operator start is a copy of, or itself.
    std::map<Symbol, Symbol> spelling;
    for (std::uint32_t level = 0; level < levels.size(); ++level) {
      const auto [x, l] = levels[level];
      Infix::Level& told = _cfg.infixes[x].levels[l];
      const std::uint32_t place =
          x << 1 | (told.group == Association::Prefix ? 1u : 0u);
      const bool behind =
          !read[x].nodes.empty() && told.group != Association::Prefix;
      const auto nt = told.operators;
      guards.clear();
      walk.assign(1, {nt, kNone});
      seen[nt] = level;
      entered[nt] = kNone;
      while (!walk.empty()) {
        const Walk from = walk.back();
        walk.pop_back();
        for (std::size_t k = 0; k < _cfg.productionsOf[from.nt].size(); ++k) {
          const std::uint32_t p = _cfg.productionsOf[from.nt][k];
          std::uint32_t guard = from.guard;
          leading(p, [&](std::size_t i, Symbol s) {
            if (const std::uint32_t g =
                    is_terminal(s) ? kSeveral : gaps_of(index_of(s));
                g != kSeveral) {
              guard = and_then(guard, tested[g]);
              return;
            }
            Symbol mine = s;
            if (split.contains({place, s})) {
              const auto [copy, made] = copies.try_emplace({s, level});
              if (made) {
                copy->second = is_terminal(s)
                                   ? Symbol{add_terminal(_cfg.terminals[s])}
                                   : nonterminal(copy_of(index_of(s)));
                if (!is_terminal(s)) {
                  blank.push_back(blank[index_of(s)]);
                  seen.push_back(kNone);
                  entered.push_back(kNone);
                } else {
                  // A copy of a bracket or of the line's terminal holds its
                  // role too: the newest terminal, it ends each list.
                  for (auto* named :
                       {&_cfg.opens, &_cfg.blocks, &_cfg.closes, &_cfg.lines})
                    if (std::ranges::binary_search(*named, s))
                      named->push_back(
                          static_cast<std::uint16_t>(copy->second));
                }
              }
              mine = copy->second;
              _cfg.productions[p].rhs[i] = mine;
            }
            if (is_terminal(mine)) {
              if (behind) {
                spelling.emplace(mine, s);
                const auto [known, fresh] = guards.try_emplace(mine, guard);
                if (!fresh && known->second != guard) known->second = kNone;
              }
              return;
            }
            const std::uint32_t n = index_of(mine);
            if (seen[n] != level) {
              seen[n] = level;
              entered[n] = guard;
              walk.push_back({n, guard});
            } else if (entered[n] != guard && entered[n] != kNone) {
              entered[n] = kNone;
              walk.push_back({n, kNone});
            }
            guard = kNone;
          });
        }
      }
      if (!behind) continue;
      for (const auto& [t, guard] : guards) {
        const auto [entry, fresh] =
            read[x].starts.try_emplace(t, Opening{l, guard});
        entry->second.last = l;
        if (!fresh && entry->second.guard != guard) entry->second.guard = kNone;
      }
    }
    // A node may finish before a guarded operator where its tests fail, unless
    // another operator reads the same spelling there.
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> past;
    const auto finish = [&](Infix::Level& level, Symbol t,
                            std::uint32_t guard) {
      const auto [copy, made] = past.try_emplace({level.node, guard});
      if (made) {
        Production node = _cfg.productions[level.node];
        node.tests.clear();
        for (const std::uint32_t g : tested[guard]) {
          const auto& of = _cfg.productionsOf[g];
          const Production& q = _cfg.productions[of.front()];
          Test& fails = node.tests.emplace_back();
          if (of.size() == 1 && q.rhs.empty() && q.tests.size() == 1)
            fails = q.tests.front();
          else
            fails.condition = ask(g);
          fails.negate();
        }
        node.copyOf = level.node;
        copy->second = static_cast<std::uint32_t>(_cfg.productions.size());
        _cfg.productions.push_back(std::move(node));
      }
      level.past.emplace_back(static_cast<std::uint16_t>(t), copy->second);
    };
    for (std::uint32_t x = 0; x < _cfg.infixes.size(); ++x) {
      Infix& table = _cfg.infixes[x];
      const auto& nodes = read[x].nodes;
      if (nodes.empty()) continue;
      std::map<Symbol, unsigned> alike;
      for (const auto& [t, opening] : read[x].starts) ++alike[spelling.at(t)];
      for (const auto& [t, opening] : read[x].starts) {
        if (opening.guard == kNone || alike.at(spelling.at(t)) > 1) continue;
        for (auto at = std::ranges::lower_bound(nodes, opening.last);
             at != nodes.end(); ++at) {
          Infix::Level& level = table.levels[*at];
          if (*at != opening.last || level.group != Association::Left)
            finish(level, t, opening.guard);
        }
      }
    }
    for (Infix& table : _cfg.infixes)
      for (Infix::Level& level : table.levels) std::ranges::sort(level.past);
  }

  // A nonterminal that reads what `nt` reads: its productions over again.
  std::uint32_t copy_of(std::uint32_t nt) {
    const std::uint32_t made = _cfg.nonterminals++;
    _cfg.productionsOf.emplace_back();
    for (std::size_t k = 0; k < _cfg.productionsOf[nt].size(); ++k) {
      Production copy = _cfg.productions[_cfg.productionsOf[nt][k]];
      copy.lhs = made;
      _cfg.productionsOf[made].push_back(
          static_cast<std::uint32_t>(_cfg.productions.size()));
      _cfg.productions.push_back(std::move(copy));
    }
    return made;
  }

  std::uint16_t add_terminal(Terminal terminal) {
    const auto id = _cfg.terminals.size();
    if (id + 1 >= kWinNone) throw Refused("the grammar has too many terminals");
    terminal.place = static_cast<std::uint16_t>(id);
    _cfg.terminals.push_back(std::move(terminal));
    return static_cast<std::uint16_t>(id);
  }

  // One alternative being written: its symbols, and per symbol the scope of
  // the gap before it, told as it is put.
  struct Alternative {
    std::vector<Symbol> symbols;
    std::vector<std::uint16_t> scopes;
    std::uint16_t opening = kNoToken;
    // The fold whose prefix is its first symbol, if any.
    std::uint32_t prefix = kNone;
    Alternative() = default;
    Alternative(std::initializer_list<Symbol> list) : symbols(list) {}
    [[nodiscard]] std::size_t size() const { return symbols.size(); }
    [[nodiscard]] Symbol back() const { return symbols.back(); }
  };

  static void refuse_long(std::size_t items) {
    if (items > kProductionLimit)
      throw Refused(
          "a rule repeats what it reads too many times to be written out");
  }
  // Appends `s` to `out`, after a gap of the scope written in; the first
  // symbol of a scope written where it stands after a gap of its caller's.
  void put(Alternative& out, Symbol s) {
    refuse_long(out.size() + 1);
    const auto opening = std::exchange(out.opening, kNoToken);
    const auto gap = opening == kNoToken ? _region : opening;
    out.scopes.resize(out.symbols.size(), gap);
    out.scopes.push_back(gap);
    out.symbols.push_back(s);
  }

  [[noreturn]] void unsupported(std::string_view what) const {
    throw Refused("unsupported grammar expression: " + std::string(what));
  }

  // Collects documented spellings and flag operands from the reachable rules.
  void inspect_rules(std::uint32_t entry) {
    std::vector<std::uint32_t> rules;
    std::vector<bool> seen, visited;
    const auto reach = [&](std::uint32_t rule) {
      if (rule >= seen.size()) seen.resize(rule + 1, false);
      if (seen[rule]) return;
      seen[rule] = true;
      rules.push_back(rule);
    };
    const auto document = [&](const GrammarWord& word) {
      if (word.doc.data() == nullptr) return;
      auto& group = _texts[word.text];
      group.all = GrammarWord::shared_doc(group.all, word.doc);
      auto& docs = word.folded ? group.folded : _exactDocs[word.text];
      docs = GrammarWord::shared_doc(docs, word.doc);
    };
    reach(entry);
    for (std::size_t at = 0; at < rules.size(); ++at) {
      const std::uint32_t rule = rules[at];
      const ImageStageDesc& stage = _image.stage(rule);
      if (stage.primary != nullptr) reach(_image.rule(*stage.primary));
      if (stage.kind == ImageRuleKind::terminal) {
        Terminal terminal;
        terminal.body = body_of(rule);
        const auto kind = _image.nodes[terminal.body].kind;
        if (kind == ImageKind::choice || kind == ImageKind::doc) {
          spelled(terminal);
          terminal.each_word(document);
        }
        continue;
      }
      std::vector<ImageId> open;
      if (stage.body != nullptr) open.push_back(body_of(rule));
      for (const auto& level : stage.levels)
        for (const auto& op : level.ops) open.push_back(_image.node(*op.op));
      while (!open.empty()) {
        const ImageId id = open.back();
        open.pop_back();
        if (id >= visited.size()) visited.resize(_image.nodes.size());
        if (visited[id]) continue;
        visited[id] = true;
        const ImageNode n = _image.nodes[id];
        if (n.kind == ImageKind::ref) reach(n.a);
        if (n.kind == ImageKind::flag) _cfg.flags.emplace_back(id, rule);
        if (n.kind == ImageKind::doc) {
          const auto& word = _image.nodes[_image.children[n.first]];
          document({word.text, (word.flags & kLitFolded) != 0, n.text});
        }
        for (std::uint32_t i = 0; i < n.count; ++i)
          open.push_back(_image.children[n.first + i]);
      }
    }
  }

  // Intern a record marker with no AST action.
  std::uint32_t marked(WriteKind kind, std::string_view text = {}) {
    const auto [known, fresh] = _marks.try_emplace({kind, text}, 0);
    if (fresh) {
      if (_cfg.rows.size() >= kActionLimit)
        throw Refused("the grammar publishes too many actions");
      _cfg.texts.push_back(
          std::make_unique<const RowDesc>(RowDesc{.kind = kind, .name = text}));
      _cfg.rows.push_back(_cfg.texts.back().get());
      known->second = static_cast<std::uint16_t>(_cfg.rows.size() - 1);
    }
    return _cfg.extended(kNone, known->second);
  }

  // The entry of a record that applies the published action `row`; none for
  // no action.
  std::uint32_t entry_of(const RowDesc* row) {
    if (row == nullptr) return kNone;
    if (row->noValue)
      throw Refused(
          "rule " + std::string(_image.rules[_rule]->name) +
          " writes no value into the member '" +
          std::string(row->member->name) + "' of " + std::string(row->name) +
          (is_ref_content(row->member->content)
               ? ": read the name of the target, such as ref<ID>"
           : row->node
               ? ": read a rule that builds its class on every path"
               : ": point the member at the class of the node it reads, put "
                 "assign or append inside the quantifier, or read the group "
                 "with a data rule"));
    const auto at = _action.find(row);
    if (at == _action.end())
      throw Refused("a rule asks for an action its grammar does not publish");
    return _cfg.extended(kNone, at->second);
  }

  ImageId body_of(std::uint32_t rule) {
    return _image.node(*_image.stage(rule).body);
  }

  // How `alt` stands in the fold under way: `led` where its first symbol
  // carries the fold, `reads` where that symbol is the fold's prefix.
  [[nodiscard]] Production::PrefixTurn turn_of(const Alternative& alt) const {
    if (_fold == kNone || alt.symbols.empty())
      return Production::PrefixTurn::none;
    const Symbol lead = alt.symbols.front();
    if (!is_terminal(lead) && index_of(lead) < _prefixes.size() &&
        _prefixes[index_of(lead)] == _fold)
      return Production::PrefixTurn::led;
    return alt.prefix == _fold ? Production::PrefixTurn::reads
                               : Production::PrefixTurn::none;
  }

  void produce(std::uint32_t lhs, Alternative&& rhs,
               std::uint32_t entry = kNone, std::uint32_t rank = 0) {
    // An alternative that ends before its scope's first token reads an empty
    // symbol where that token would stand, after the caller's gap.
    if (rhs.opening != kNoToken && rhs.opening != _region) put(rhs, empty());
    Production& made = _cfg.productions.emplace_back();
    made.lhs = lhs;
    made.rule = _rule;
    made.alternative = _alternative;
    made.prefixTurn = turn_of(rhs);
    if (made.prefixTurn != Production::PrefixTurn::none)
      slot(_prefixes, lhs) = _fold;
    made.rhs = std::move(rhs.symbols);
    rhs.scopes.resize(made.rhs.size(), _region);
    if (std::ranges::any_of(rhs.scopes,
                            [&](std::uint16_t s) { return s != _region; }))
      made.scopes = std::move(rhs.scopes);
    made.entry = entry;
    made.region = _region;
    made.rank = rank;
  }

  // The symbol a call to `rule` reads. A rule met for the first time waits
  // its turn to be lowered: no call nests another's lowering. A terminal is
  // read as a token, which the scope under way must not pass as trivia.
  Symbol rule_symbol(std::uint32_t rule) {
    const ImageStageDesc& stage = _image.stage(rule);
    if (stage.kind == ImageRuleKind::terminal) {
      const std::uint16_t t = terminal_of(rule);
      const Region& scope = _cfg.regions[_region];
      const auto passed = [&](const auto& tokens, Trivia role) {
        if (tokens.empty()) return false;
        if (std::ranges::binary_search(tokens, t)) return true;
        const auto copy = _twins.find({t, role});
        return copy != _twins.end() &&
               std::ranges::binary_search(tokens, copy->second);
      };
      if (passed(scope.ignored, Trivia::ignored) ||
          passed(scope.hidden, Trivia::hidden))
        throw Refused(
            "a rule reads " + _cfg.terminals[t].name +
            ", which its trivia scope passes: it never comes as a token there");
      return twin(t, Trivia::none);
    }
    // A rule is lowered once a scope.
    Symbol& known = slot(scope().rules, rule);
    if (known == kNone) {
      const std::uint32_t nt = _cfg.nonterminals++;
      _cfg.rules.push_back({rule, nt, _region});
      known = nonterminal(nt);
    }
    return known;
  }

  // The terminal of terminal rule `rule`, as the grammar passes it.
  std::uint16_t terminal_of(std::uint32_t rule) {
    const ImageStageDesc& stage = _image.stage(rule);
    if (stage.kind != ImageRuleKind::terminal)
      throw Refused(std::string(_image.rules[rule]->name) +
                    " is not a terminal");
    Symbol& known = slot(_scopes[0].rules, rule);
    if (known != kNone) return static_cast<std::uint16_t>(known);
    // A terminal that is indentation is made by the parse, not read.
    const ImageId body = body_of(rule);
    const ImageKind kind = _image.nodes[body].kind;
    const bool made = kind == ImageKind::indent || kind == ImageKind::dedent;
    known = made ? indentation(kind == ImageKind::indent) : add_terminal({});
    Terminal& t = _cfg.terminals[known];
    if (t.named)
      throw Refused("terminal " + std::string(_image.rules[rule]->name) +
                    " is a second indent or dedent terminal");
    bool folds = false;
    if (!made) {
      t.body = body;
      folds = spelled(t);
    }
    t.name = std::string(_image.rules[rule]->name);
    t.named = true;
    // A named terminal's leaf carries its conversion, an indentation token's
    // only where it converts. No action is published for one that only
    // conditions name: it writes no leaf.
    if (const auto action = _action.find(stage.convertRow);
        action != _action.end() &&
        (!made || _cfg.rows[action->second]->converts != Converts::nothing))
      t.entry = entry_of(stage.convertRow);
    if (folds) t.entry = _cfg.fuse(marked(WriteKind::fold), t.entry);
    return static_cast<std::uint16_t>(known);
  }

  // The terminal of an indent, or of a dedent, made where it is new.
  std::uint16_t indentation(bool indent) {
    std::uint16_t& made = indent ? _cfg.indent : _cfg.dedent;
    if (made == 0) made = add_terminal({.name = indent ? "indent" : "dedent"});
    return made;
  }

  // The trivia `indent_newline_in` names, as every scope passes them: each
  // a terminal, trivia in one scope at least.
  void newline_trivia() {
    if (_image.indentNewlineIn == kNoImage) return;
    if (_cfg.newline == 0)
      throw Refused(
          "indent_newline_in names trivia, but indent_newline names no line "
          "terminal");
    std::vector<std::uint16_t> named;
    const auto choice = [](const ImageNode& n) {
      return n.kind == ImageKind::choice;
    };
    walk(_image.indentNewlineIn, choice, [&](ImageId, const ImageNode& n) {
      if (n.kind != ImageKind::ref ||
          _image.stage(n.a).kind != ImageRuleKind::terminal)
        throw Refused("indent_newline_in names a token that is not trivia");
      named.push_back(terminal_of(n.a));
      return true;
    });
    std::ranges::sort(named);
    for (std::uint16_t t = 1,
                       end = static_cast<std::uint16_t>(_cfg.terminals.size());
         t < end; ++t) {
      const Terminal& x = _cfg.terminals[t];
      if (x.trivia != Trivia::none &&
          (std::ranges::binary_search(named, t) ||
           std::ranges::binary_search(named, x.twin)))
        _cfg.newlineIn.push_back(t);
    }
    // Each named token is trivia itself or through a twin some scope passes.
    for (const std::uint16_t n : named)
      if (_cfg.terminals[n].trivia == Trivia::none &&
          !_twins.contains({n, Trivia::ignored}) &&
          !_twins.contains({n, Trivia::hidden}))
        throw Refused("indent_newline_in names a token that is not trivia");
  }

  // The tokens `id` names as brackets: each one token.
  void brackets(ImageId id, std::vector<std::uint16_t>& out) {
    if (id == kNoImage) return;
    if (!named(id, out))
      throw Refused("an indentation bracket is not one token");
  }

  // Terminal `t` as a scope passes it with `role`: a twin of it where the
  // grammar passes it otherwise.
  std::uint16_t twin(std::uint16_t t, Trivia role) {
    if (_cfg.terminals[t].trivia == role) return t;
    const auto [at, fresh] = _twins.try_emplace({t, role});
    if (fresh) {
      Terminal copy = _cfg.terminals[t];
      copy.trivia = role;
      copy.twin = t;
      at->second = add_terminal(std::move(copy));
    }
    return at->second;
  }

  // An infix rule reads its primary, itself around a binary operator, or itself
  // beside a prefix or postfix one; its production gives each operand's record
  // its entry. A prefix operator wins over a primary of the same text, and an
  // operator over those written after it.
  void infix(std::uint32_t nt, const ImageStageDesc& stage) {
    const bool prefixed =
        std::ranges::find(stage.levels, Association::Prefix,
                          &ImageStageLevelDesc::group) != stage.levels.end();
    produce(nt, {rule_symbol(_image.rule(*stage.primary))}, kNone,
            prefixed ? 1 : 0);
    Infix table;
    std::uint32_t rank = 0;
    for (const auto& level : stage.levels) {
      Infix::Level& told = table.levels.emplace_back();
      told.group = level.group;
      told.operators = _cfg.nonterminals++;
      for (const auto& op : level.ops) {
        Alternative read;
        detail::descend(emit(_image.node(*op.op), read));
        produce(told.operators, std::move(read), entry_of(op.row), rank++);
      }
      told.node = static_cast<std::uint32_t>(_cfg.productions.size());
      const Symbol self = nonterminal(nt), ops = nonterminal(told.operators);
      switch (level.group) {
        case Association::Prefix:
          produce(nt, {ops, self}, entry_of(level.climbRow));
          _cfg.productions.back().takes = {kNone, entry_of(level.operandRow)};
          break;
        case Association::Postfix:
          produce(nt, {self, ops}, entry_of(level.climbRow));
          _cfg.productions.back().takes = {entry_of(level.operandRow), kNone};
          break;
        default:
          produce(nt, {self, ops, self}, entry_of(stage.climbRow));
          _cfg.productions.back().takes = {entry_of(stage.leftRow), kNone,
                                           entry_of(stage.rightRow)};
      }
    }
    _cfg.infixes.push_back(std::move(table));
  }

  // The terminal of a token written in a rule: a literal, a class, a
  // delimited run or a scan.
  Symbol token(ImageId id) {
    Symbol& known = slot(_scopes[0].nodes, id);
    if (known == kNone) {
      known = add_terminal({});
      Terminal& t = _cfg.terminals[known];
      t.body = id;
      // The leaf of a word read in any letter case says so.
      if (spelled(t)) t.entry = marked(WriteKind::fold);
    }
    return known;
  }

  // Describes `t` past comments and terminal calls. Whether its leaf reads a
  // folded word, and no word of one letter case.
  bool spelled(Terminal& t) {
    ImageId id = t.body;
    if (_image.nodes[id].kind == ImageKind::doc) {
      t.doc = _image.nodes[id].text;
      id = _image.children[_image.nodes[id].first];
    }
    id = _image.bare(id);
    const ImageNode& n = _image.nodes[id];
    if (n.kind != ImageKind::lit) {
      t.name = "a token";
      words(id, t);
      return spelling(id) == kFolded;
    }
    t.name = "'" + std::string(n.text) + "'";
    t.text = n.text;
    t.folded = (n.flags & kLitFolded) != 0;
    t.word = _image.wordGuarded(n);
    return t.folded;
  }

  // What reads `id`.
  enum : std::uint8_t { kFolded = 1, kOther = 2 };
  std::uint8_t spelling(ImageId root) {
    const auto visit = [&](ImageId id, auto child) {
      const ImageNode n = _image.nodes[id];
      std::uint8_t own = 0;
      switch (n.kind) {
        case ImageKind::lit:
          if (n.flags & kLitFolded)
            own = kFolded;
          else if (detail::has_cased_letter(n.text))
            own = kOther;
          break;
        case ImageKind::through:
          own = kOther;
          [[fallthrough]];
        case ImageKind::seq:
        case ImageKind::choice:
        case ImageKind::repeat:
        case ImageKind::mark:
          for (std::uint32_t k = 0; k < n.count; ++k)
            child(_image.bare(_image.children[n.first + k]));
          break;
        case ImageKind::epsilon:
        case ImageKind::eof:
        case ImageKind::notOf:
        case ImageKind::andOf:
          break;
        default:
          own = kOther;
      }
      return own;
    };
    return reached_flags(_spells, _image.bare(root), 0, visit);
  }

  // Exhaustive choices publish their spellings; a visited choice has offered
  // every arm.
  void words(ImageId id, Terminal& terminal) {
    // A node several calls reach gives its words once.
    std::set<ImageId> opened;
    std::vector<ImageId> todo{id};
    while (!todo.empty()) {
      ImageId child = todo.back();
      todo.pop_back();
      const ImageNode outer = _image.nodes[child];
      if (outer.kind == ImageKind::doc) child = _image.children[outer.first];
      child = _image.bare(child);
      const ImageNode n = _image.nodes[child];
      if (n.kind == ImageKind::choice) {
        if (opened.insert(child).second)
          for (std::uint32_t k = n.count; k-- > 0;)
            todo.push_back(_image.children[n.first + k]);
        continue;
      }
      if (n.kind != ImageKind::lit || n.count != 0 ||
          n.text.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos) {
        terminal.words.clear();
        return;
      }
      terminal.words.push_back(
          {n.text, (n.flags & kLitFolded) != 0,
           outer.kind == ImageKind::doc ? outer.text : terminal.doc});
    }
  }

  // The nonterminal kept in `symbols` for `id`, and whether this call made
  // it: its maker then writes its productions.
  std::pair<std::uint32_t, bool> auxiliary(std::vector<Symbol>& symbols,
                                           ImageId id) {
    Symbol& known = slot(symbols, id);
    if (known != kNone) return {index_of(known), false};
    const std::uint32_t nt = _cfg.nonterminals++;
    known = nonterminal(nt);
    return {nt, true};
  }

  // One production per alternative of `id`, each reading `before` first, its
  // record carrying `closing`, and over a fold's prefix ranked with all it
  // makes after what earlier alternatives make.
  Descent<void> alternatives(ImageId id, std::uint32_t lhs,
                             std::uint32_t closing, Alternative before) {
    const ImageNode n = _image.nodes[id];
    if (n.kind != ImageKind::choice) {
      Alternative alt = std::move(before);
      co_await emit(id, alt);
      produce(lhs, std::move(alt), closing);
      co_return;
    }
    const bool folds = turn_of(before) != Production::PrefixTurn::none;
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < n.count; ++i) {
      const auto outer = std::exchange(_alternative, i + 1);
      const auto from = _cfg.productions.size();
      Alternative alt = before;
      co_await emit(_image.children[n.first + i], alt);
      produce(lhs, std::move(alt), closing, folds ? 0 : i);
      _alternative = outer;
      if (folds) next = rank_branch(from, next);
    }
  }

  // Appends what `id` reads to `out`. The walk keeps its calls on the heap: a
  // grammar's depth costs no native stack.
  Descent<void> emit(ImageId id, Alternative& out) {
    const ImageNode n = _image.nodes[id];
    switch (n.kind) {
      case ImageKind::eof: {
        // What is read so far stands under a nonterminal of its own, which
        // is whole only where the input ends.
        wrap(out);
        _cfg.productions.back().tests.emplace_back().ahead = {kEndOfInput};
        co_return;
      }
      case ImageKind::skip: {
        const auto outer = _region;
        const ImageId body = _image.children[n.first];
        // A nest in a scope wraps the preceding symbols in the caller's
        // scope, and the scope ends under a nonterminal of its own.
        const bool wrapping = wraps(body);
        _region =
            region_of(*n.trivia, wrapping ? outer : kNoToken, out.opening);
        if (wrapping) {
          const auto opening = out.opening;
          if (opening == kNoToken) out.opening = outer;
          co_await emit(body, out);
          if (out.opening != kNoToken) {
            out.opening = opening;
          } else {
            wrap(out);
          }
          _region = outer;
          co_return;
        }
        const auto [nt, made] = auxiliary(scope().nodes, id);
        if (made) {
          Alternative scoped;
          co_await emit(body, scoped);
          produce(nt, std::move(scoped));
        }
        _region = outer;
        put(out, nonterminal(nt));
        co_return;
      }
      case ImageKind::unordered:
        co_await unordered(id, n, out);
        co_return;
      case ImageKind::gapHas:
      case ImageKind::gapIs:
      case ImageKind::notOf:
      case ImageKind::andOf: {
        // A condition or a gap test reads nothing: a nonterminal of its own is
        // whole only where the text that comes is, or is not, what it names.
        const auto [nt, made] = auxiliary(scope().nodes, id);
        put(out, nonterminal(nt));
        if (!made) co_return;
        std::vector<Test> tests = co_await asks(id);
        produce(nt, {});
        _cfg.productions.back().tests = std::move(tests);
        co_return;
      }
      case ImageKind::implied: {
        // The token where it is written; where it is not, nothing, if what
        // its condition asks holds and the state can do nothing else.
        const auto [nt, made] = auxiliary(scope().nodes, id);
        put(out, nonterminal(nt));
        if (!made) co_return;
        Alternative read;
        co_await emit(_image.children[n.first], read);
        // A bracket changes how the lines after it read: the text spells it.
        const auto spelled = [&](std::uint16_t b, Symbol s) {
          const Terminal& x = _cfg.terminals[b];
          const Terminal& y = _cfg.terminals[s];
          return b == s || (x.literal() && x.text == y.text);
        };
        for (const Symbol s : read.symbols)
          for (const auto* named : {&_cfg.opens, &_cfg.blocks, &_cfg.closes})
            if (is_terminal(s) &&
                std::ranges::any_of(
                    *named, [&](std::uint16_t b) { return spelled(b, s); }))
              throw Refused(
                  "an implied token cannot be a bracket named by indent_open, "
                  "indent_block or indent_close");
        produce(nt, std::move(read));
        std::vector<Test> tests = co_await asked(_image.children[n.first + 1]);
        produce(nt, {}, kNone, 1);
        _cfg.productions.back().tests = std::move(tests);
        _cfg.productions.back().implied = true;
        co_return;
      }
      case ImageKind::epsilon:
        co_return;
      case ImageKind::indent:
      case ImageKind::dedent:
        put(out, indentation(n.kind == ImageKind::indent));
        co_return;
      case ImageKind::seq:
        for (std::uint32_t i = 0; i < n.count; ++i)
          co_await emit(_image.children[n.first + i], out);
        co_return;
      case ImageKind::choice: {
        if (!wraps(id)) {
          co_await over(id, id, kNone, out);
          co_return;
        }
        // Each alternative reads what stands before the choice too, a fold
        // over it: a nest in an alternative wraps that.
        const auto fold = fold_over(out);
        const std::uint32_t nt = _cfg.nonterminals++;
        co_await alternatives(id, nt, kNone, std::move(out));
        out = {nonterminal(nt)};
        _fold = fold;
        co_return;
      }
      case ImageKind::repeat:
        refuse_long(n.n == detail::kUnbounded ? n.m : n.n);
        if (wraps(id))
          co_await nesting(n, out);
        else
          co_await repeat(id, n, out);
        co_return;
      case ImageKind::nest:
        co_await built(n, out);
        co_return;
      case ImageKind::ref:
        put(out, rule_symbol(n.a));
        co_return;
      case ImageKind::doc: {
        const std::size_t before = out.size();
        const ImageId word = _image.children[n.first];
        co_await emit(word, out);
        if (out.size() != before + 1 || !is_terminal(out.back())) co_return;
        Terminal& terminal = _cfg.terminals[out.back()];
        terminal.doc = GrammarWord::shared_doc(terminal.doc, n.text);
        const auto group = _texts.find(terminal.text);
        if (group == _texts.end()) co_return;
        const auto docs =
            terminal.folded ? group->second.all
                            : GrammarWord::shared_doc(_exactDocs[terminal.text],
                                                      group->second.folded);
        if (!docs.empty()) co_return;
        const auto [nt, made] = auxiliary(scope().nodes, id);
        if (made) produce(nt, {out.back()}, marked(WriteKind::doc, n.text));
        out.symbols.back() = nonterminal(nt);
        co_return;
      }
      case ImageKind::trigger:
        // A commit's prefix, where its exit tests it, is read as it stands.
        co_await emit(_image.children[n.first], out);
        co_return;
      case ImageKind::lit:
      case ImageKind::cpset:
      case ImageKind::byte:
      case ImageKind::through:
      case ImageKind::scan:
        put(out, token(id));
        co_return;
      case ImageKind::create:
      case ImageKind::flag:
      case ImageKind::assign:
      case ImageKind::append:
        if (!wraps(id)) {
          co_await over(id, _image.children[n.first], entry_of(n.row), out);
        } else if (n.kind == ImageKind::create) {
          co_await built(n, out);
        } else {
          // A nest in the flag wraps what stands before it, and the flag marks
          // the node the nest makes: its record reads both.
          co_await emit(_image.children[n.first], out);
          wrap(out, entry_of(n.row));
        }
        co_return;
      case ImageKind::mark:
        unsupported("a mark");
      case ImageKind::same:
        unsupported("an echo");
      case ImageKind::commit:
        unsupported("a commit");
    }
  }

  // The tests one of which holds where the condition or gap test `id` does.
  // An `&` of a choice that tests a gap asks each alternative: the gap reads
  // no text.
  Descent<std::vector<Test>> asks(ImageId id) {
    const ImageNode n = _image.nodes[id];
    if (n.kind != ImageKind::andOf) co_return co_await asked(id);
    const ImageNode tested = _image.nodes[_image.children[n.first]];
    const auto alternatives =
        std::span(_image.children).subspan(tested.first, tested.count);
    if (tested.kind != ImageKind::choice ||
        std::ranges::none_of(alternatives,
                             [&](ImageId child) { return is_gap(child); }))
      co_return co_await asked(id);
    std::vector<Test> all;
    std::size_t groups[2]{alternatives.size(), alternatives.size()};
    for (std::uint32_t i = 0; i < tested.count; ++i) {
      // Read by its place: lowering an alternative may grow the children.
      const ImageId child = _image.children[tested.first + i];
      if (is_gap(child)) {
        gap_of(child, all.emplace_back());
        continue;
      }
      ImageNode alternative;
      alternative.kind = ImageKind::andOf;
      alternative.first = tested.first + i;
      alternative.count = 1;
      Test test = co_await condition(alternative);
      // Positive token alternatives share their first test in each election
      // mode; a negated one stands apart.
      auto& group = groups[test.elected];
      const bool tokens = test.condition == 0 && !test.unless;
      if (tokens && group < all.size()) {
        auto& ahead = all[group].ahead;
        ahead.insert(ahead.end(), test.ahead.begin(), test.ahead.end());
      } else {
        if (tokens) group = all.size();
        all.push_back(std::move(test));
      }
    }
    for (const auto group : groups) {
      if (group == alternatives.size()) continue;
      auto& ahead = all[group].ahead;
      sort_unique(ahead);
    }
    co_return all;
  }

  // What the condition `n`, an `&e` or a `!e`, asks of the text that comes.
  Descent<Test> condition(ImageNode n) {
    Test test;
    // Nested lookaheads test the same input. Only their polarity composes.
    ImageId body;
    do {
      test.unless ^= n.kind == ImageKind::notOf;
      body = _image.children[n.first];
      n = _image.nodes[body];
    } while (n.kind == ImageKind::notOf || n.kind == ImageKind::andOf);
    test.elected = n.kind == ImageKind::trigger;
    if (named(body, test.ahead)) co_return test;
    // What it reads is more than a token: a production of its own reads
    // that from where the condition stands.
    test.ahead.clear();
    Alternative read;
    co_await emit(body, read);
    produce(_cfg.nonterminals++, std::move(read));
    _cfg.productions.back().start = true;
    _cfg.conditions.push_back(
        static_cast<std::uint32_t>(_cfg.productions.size()) - 1);
    test.condition = static_cast<std::uint32_t>(_cfg.conditions.size());
    co_return test;
  }

  // The tests of a condition or gap. A choice needs one, a sequence all.
  Descent<std::vector<Test>> asked(ImageId id) {
    const ImageNode n = _image.nodes[id];
    std::vector<Test> all;
    switch (n.kind) {
      case ImageKind::doc:
        co_return co_await asked(_image.children[n.first]);
      case ImageKind::choice:
        for (std::uint32_t i = 0; i < n.count; ++i)
          for (Test& test : co_await asked(_image.children[n.first + i]))
            all.push_back(std::move(test));
        co_return all;
      case ImageKind::seq: {
        all.emplace_back();
        for (std::uint32_t i = 0; i < n.count; ++i) {
          const std::vector<Test> more =
              co_await asked(_image.children[n.first + i]);
          std::vector<Test> both;
          for (const Test& a : all)
            for (const Test& b : more) {
              // Two tests of the token, or two of the gap, are not one test.
              if ((a.gap != Test::Gap::any && b.gap != Test::Gap::any) ||
                  ((!a.ahead.empty() || a.condition != 0) &&
                   (!b.ahead.empty() || b.condition != 0)))
                unsupported(
                    "a condition of an implied token that asks two things of "
                    "one text");
              Test joined = a.gap != Test::Gap::any ? a : b;
              const Test& token = !a.ahead.empty() || a.condition != 0 ? a : b;
              joined.ahead = token.ahead;
              joined.condition = token.condition;
              joined.unless = token.unless;
              joined.elected = token.elected;
              both.push_back(std::move(joined));
            }
          all = std::move(both);
        }
        co_return all;
      }
      case ImageKind::eof:
        all.emplace_back().ahead = {kEndOfInput};
        co_return all;
      case ImageKind::gapHas:
      case ImageKind::gapIs:
      case ImageKind::notOf:
      case ImageKind::andOf:
        if (Test gap; gap_of(id, gap))
          all.push_back(std::move(gap));
        else
          all.push_back(co_await condition(n));
        co_return all;
      default:
        unsupported("this condition of an implied token");
    }
  }

  // Whether `id` tests the text between two tokens.
  [[nodiscard]] bool is_gap(ImageId id) const {
    const ImageKind kind = _image.nodes[id].kind;
    return kind == ImageKind::gapHas || kind == ImageKind::gapIs;
  }

  // What the gap test `id`, or the `&` or `!` of one, asks of the text
  // between two tokens; false where `id` is a condition of another kind.
  bool gap_of(ImageId id, Test& test) {
    const bool unless = _image.nodes[id].kind == ImageKind::notOf;
    if (!is_gap(id)) id = _image.children[_image.nodes[id].first];
    if (!is_gap(id)) return false;
    const ImageNode n = _image.nodes[id];
    test.gapUnless = unless;
    if (n.kind == ImageKind::gapHas && (n.flags & kGapLine) != 0) {
      test.gap = Test::Gap::line;
    } else if (n.kind == ImageKind::gapIs &&
               _image.nodes[_image.children[n.first]].kind ==
                   ImageKind::epsilon) {
      test.gap = Test::Gap::empty;
    } else {
      test.gap = n.kind == ImageKind::gapHas ? Test::Gap::has : Test::Gap::is;
      test.gapPattern = _image.children[n.first];
    }
    return true;
  }

  // Each subset shares its remaining items, or its prefix where a nest
  // needs the node already built there. A group may stop once only optional
  // items remain.
  Descent<void> unordered(ImageId id, ImageNode n, Alternative& out) {
    if (n.count > 11) throw Refused("an unordered group has too many items");
    const std::uint32_t all = (1u << n.count) - 1;
    const bool prefix = wraps(id);
    const auto opening = out.opening;
    const auto start = _cfg.nonterminals;
    if (!prefix) {
      const auto [nt, made] = auxiliary(scope().nodes, id);
      put(out, nonterminal(nt));
      if (!made) co_return;
      _cfg.nonterminals += all - 1;
    } else {
      _cfg.nonterminals += all + 1;
    }
    const auto part = [&](std::uint32_t i) {
      return _image.children[n.first + i];
    };
    std::uint32_t optional = 0;
    for (std::uint32_t i = 0; i < n.count; ++i) {
      const auto& item = _image.nodes[part(i)];
      if (item.kind == ImageKind::repeat && item.m == 0) optional |= 1u << i;
    }
    const auto end = start + all;
    const auto outer = _fold;
    bool carriesOuter = false;
    if (prefix) {
      produce(start, std::move(out));
      carriesOuter =
          _cfg.productions.back().prefixTurn != Production::PrefixTurn::none;
      slot(_prefixes, start) = _fold = start;
      out = {nonterminal(end)};
    }
    for (std::uint32_t done = 0; done < all; ++done) {
      for (std::uint32_t i = 0; i < n.count; ++i) {
        if ((done >> i & 1) != 0) continue;
        Alternative alt;
        if (prefix) {
          const auto choice = _cfg.nonterminals++;
          produce(choice, {nonterminal(start + done)}, kNone, i);
          alt = {nonterminal(choice)};
          if (done == 0) alt.opening = opening;
        }
        const ImageNode item = _image.nodes[part(i)];
        if ((optional >> i & 1) == 0) {
          co_await emit(_image.children[n.first + i], alt);
        } else {
          // An item that may be left out, read: once, and for a repetition
          // with no bound the rest of it.
          if (item.n != 1 && item.n != detail::kUnbounded)
            unsupported("a counted repetition in an unordered group");
          co_await emit(_image.children[item.first], alt);
          if (item.n == detail::kUnbounded) co_await emit(part(i), alt);
        }
        const std::uint32_t then = done | 1u << i;
        if (!prefix && then != all) put(alt, nonterminal(start + then));
        produce(start + (prefix ? then : done), std::move(alt), kNone,
                prefix ? 0 : i);
      }
      if ((~done & all & ~optional) == 0) {
        if (prefix)
          produce(end, {nonterminal(start + done)}, kNone, n.count);
        else
          produce(start + done, {}, kNone, n.count);
      }
    }
    if (carriesOuter) _prefixes[end] = outer;
    _fold = outer;
  }

  // Expand each shared expression once, visiting the leaves in stack order.
  bool walk(ImageId id, auto expands, auto leaf) {
    _expanded.next();
    std::vector<ImageId> open;
    for (;;) {
      const ImageNode n = _image.nodes[id];
      if (expands(n)) {
        if (n.count && _expanded.first(id))
          for (std::uint32_t i = 0; i < n.count; ++i)
            open.push_back(_image.children[n.first + i]);
      } else if (!leaf(id, n))
        return false;
      if (open.empty()) return true;
      id = open.back();
      open.pop_back();
    }
  }

  // The distinct terminals a condition names, ascending, when it tests one
  // token.
  bool named(ImageId id, std::vector<std::uint16_t>& out) {
    const auto expands = [](const ImageNode& n) {
      return n.kind == ImageKind::choice || n.kind == ImageKind::doc ||
             n.kind == ImageKind::trigger ||
             (n.kind == ImageKind::seq && n.count == 1);
    };
    const auto terminal = [&](ImageId at, const ImageNode& n) {
      switch (n.kind) {
        case ImageKind::lit:
        case ImageKind::cpset:
        case ImageKind::byte:
        case ImageKind::through:
        case ImageKind::scan:
          out.push_back(static_cast<std::uint16_t>(token(at)));
          break;
        case ImageKind::eof:
          out.push_back(kEndOfInput);
          break;
        case ImageKind::indent:
        case ImageKind::dedent:
          out.push_back(static_cast<std::uint16_t>(
              indentation(n.kind == ImageKind::indent)));
          break;
        case ImageKind::ref: {
          const Symbol s = rule_symbol(n.a);
          if (!is_terminal(s)) return false;
          out.push_back(static_cast<std::uint16_t>(s));
          break;
        }
        default:
          return false;
      }
      return true;
    };
    if (!walk(id, expands, terminal)) return false;
    sort_unique(out);
    return true;
  }

  // Whether `id` holds a nest that wraps what stands before `id`: one in the
  // same construction context. Nodes are read in order, parts first, but for
  // the side nodes of a cycle, which hold no nest.
  bool wraps(ImageId id) {
    const std::size_t read = _wraps.size();
    _wraps.resize(_image.nodes.size());
    for (std::size_t at = read; at < _wraps.size(); ++at) {
      const ImageNode& n = _image.nodes[at];
      bool found = n.kind == ImageKind::nest;
      switch (n.kind) {
        case ImageKind::seq:
        case ImageKind::choice:
        case ImageKind::unordered:
        case ImageKind::repeat:
        case ImageKind::doc:
        case ImageKind::create:
        case ImageKind::flag:
        case ImageKind::skip:
          for (std::uint32_t i = 0; i < n.count && !found; ++i)
            found = _wraps[_image.children[n.first + i]] != 0;
          break;
        default:
          break;
      }
      _wraps[at] = found ? 1 : 0;
    }
    return _wraps[id] != 0;
  }

  // The last child of a nest, ignoring trivia and skipped text, holds
  // its suffix. A nested directive can then wrap the result.
  Descent<void> built(ImageNode made, Alternative& out) {
    const ImageId payload = _image.children[made.first];
    const ImageNode n = _image.nodes[payload];
    const std::uint32_t count = n.kind == ImageKind::seq ? n.count : 1;
    const auto part = [&](std::uint32_t i) {
      return n.kind == ImageKind::seq ? _image.children[n.first + i] : payload;
    };
    const std::uint32_t entry = entry_of(made.row);
    const std::uint32_t nt = _cfg.nonterminals++;
    Alternative own;
    std::uint32_t at = 0;
    for (; at < count && !wraps(part(at)); ++at) co_await emit(part(at), own);
    produce(nt, std::move(own),
            made.kind == ImageKind::nest ? marked(WriteKind::nestBody) : entry);
    put(out, nonterminal(nt));
    if (made.kind == ImageKind::nest) wrap(out, entry);
    for (; at < count; ++at) co_await emit(part(at), out);
  }

  // A repetition whose item nests: each turn reads what stands before it,
  // which its nest wraps, so the list is that and the turns that follow.
  Descent<void> nesting(ImageNode n, Alternative& out) {
    const ImageId item = _image.children[n.first];
    for (std::uint64_t i = 0; i < n.m; ++i) co_await emit(item, out);
    if (n.n <= n.m) co_return;
    if (n.n == detail::kUnbounded) {
      const std::uint32_t list = _cfg.nonterminals++;
      produce(list, std::move(out));
      Alternative turn{nonterminal(list)};
      co_await emit(item, turn);
      produce(list, std::move(turn));
      out = {nonterminal(list)};
      co_return;
    }
    // `x` up to k times after `a` is `a` or (`a x`, then `x` up to k - 1): a
    // fold over `a`.
    const auto outer = fold_over(out);
    const bool folds = turn_of(out) != Production::PrefixTurn::none;
    std::vector<std::size_t> absent;
    for (std::uint64_t left = n.n - n.m; left != 0; --left) {
      produce(_cfg.nonterminals++, Alternative(out), kNone, 1);
      absent.push_back(_cfg.productions.size() - 1);
      co_await emit(item, out);
    }
    for (auto at = absent.rbegin(); at != absent.rend(); ++at) {
      const std::uint32_t option = _cfg.productions[*at].lhs;
      produce(option, std::move(out));
      out = {nonterminal(option)};
    }
    // In a fold, an option left out ranks after all that its presence makes.
    std::uint32_t next = 1;
    auto at = absent.rbegin();
    for (auto p = _cfg.productions.size(); folds && at != absent.rend();) {
      Production& q = _cfg.productions[--p];
      if (p == *at) {
        q.rank = next;
        ++at;
      }
      if (q.prefixTurn != Production::PrefixTurn::none)
        next = std::max(next, q.rank + 1);
    }
    _fold = outer;
  }

  // Ranks the marked productions made from `from` on after `base`, in their
  // order; returns the rank past the highest.
  std::uint32_t rank_branch(std::size_t from, std::uint32_t base) {
    std::uint32_t next = base;
    for (auto p = from; p < _cfg.productions.size(); ++p)
      if (Production& q = _cfg.productions[p];
          q.prefixTurn != Production::PrefixTurn::none) {
        q.rank += base;
        next = std::max(next, q.rank + 1);
      }
    return next;
  }

  void wrap(Alternative& out, std::uint32_t entry = kNone) {
    const auto nt = _cfg.nonterminals++;
    produce(nt, std::move(out), entry);
    out = {nonterminal(nt)};
  }

  // Reads `out` as one symbol, the prefix of a fold, unless it goes on the fold
  // under way; returns the fold to restore once this one is lowered.
  std::uint32_t fold_over(Alternative& out) {
    const auto outer = _fold;
    if (out.size() > 1) {
      const auto opening = std::exchange(out.opening, kNoToken);
      wrap(out);
      out.opening = opening;
    }
    if (out.size() != 0 && turn_of(out) == Production::PrefixTurn::none)
      out.prefix = _fold = _cfg.nonterminals;
    return outer;
  }

  // A directive stands over what it wraps: a nonterminal of its own reads
  // that, and its record applies the directive.
  Descent<void> over(ImageId id, ImageId payload, std::uint32_t entry,
                     Alternative& out) {
    const auto [nt, made] = auxiliary(scope().nodes, id);
    if (made) co_await alternatives(payload, nt, entry, {});
    put(out, nonterminal(nt));
  }

  Descent<void> repeat(ImageId id, ImageNode n, Alternative& out) {
    const ImageId item = _image.children[n.first];
    for (std::uint64_t i = 0; i < n.m; ++i) co_await emit(item, out);
    if (n.n == detail::kUnbounded) {
      // Left recursion: each turn is reduced as it ends.
      const auto [nt, made] = auxiliary(scope().nodes, id);
      if (made) {
        produce(nt, {});
        Alternative turn{nonterminal(nt)};
        co_await emit(item, turn);
        produce(nt, std::move(turn));
      }
      put(out, nonterminal(nt));
      co_return;
    }
    if (n.n <= n.m) co_return;
    // `x` up to k times is `option(x + (x up to k - 1 times))`.
    const auto [outer, made] = auxiliary(scope().nodes, id);
    put(out, nonterminal(outer));
    if (!made) co_return;
    std::uint32_t at = outer;
    for (std::uint64_t left = n.n - n.m; left != 0; --left) {
      produce(at, {}, kNone, 1);
      Alternative present;
      co_await emit(item, present);
      std::uint32_t next = kNone;
      if (left > 1) {
        next = _cfg.nonterminals++;
        put(present, nonterminal(next));
      }
      produce(at, std::move(present));
      at = next;
    }
  }

  // The symbol kept for a rule or a node, none yet where it is `kNone`.
  static Symbol& slot(std::vector<Symbol>& symbols, std::uint32_t index) {
    if (index >= symbols.size()) symbols.resize(index + 1, kNone);
    return symbols[index];
  }

  GrammarImage& _image;
  Cfg _cfg;
  // The published actions, by the address the image names each with; the
  // actions that carry a use's text, by that text.
  std::unordered_map<const RowDesc*, std::uint16_t> _action;
  std::map<std::pair<WriteKind, std::string_view>, std::uint16_t> _marks;
  // Folded uses can match every spelling in their group; exact uses match only
  // their own.
  struct Texts {
    std::string_view all, folded;
  };
  std::unordered_map<std::string_view, Texts, decltype(&foldedHash),
                     decltype(&foldedEqual)>
      _texts{0, foldedHash, foldedEqual};
  std::unordered_map<std::string_view, std::string_view> _exactDocs;
  // Per scope, the symbols of its rules and expressions. Terminals are kept in
  // scope 0 alone.
  struct Scope {
    std::vector<Symbol> rules, nodes;
  };
  // A symbol that reads nothing, one per use: what may follow it is its use's.
  Symbol empty() {
    const Symbol made = nonterminal(_cfg.nonterminals++);
    produce(index_of(made), {});
    return made;
  }
  Scope& scope() { return _scopes[_region]; }
  // The scope of the given trivia rules, made where new. One that wraps a nest
  // is `around` where it reads alike, else kept apart from it and from
  // `opening`.
  std::uint16_t region_of(const ImageTrivia& trivia,
                          std::uint16_t around = kNoToken,
                          std::uint16_t opening = kNoToken) {
    Region region;
    const auto listed = [&](ImageRules rules, Trivia role,
                            std::vector<std::uint16_t>& out) {
      out.reserve(rules.size());
      for (auto rule : rules)
        out.push_back(twin(terminal_of(_image.rule(*rule)), role));
      sort_unique(out);
    };
    listed(trivia.ignored, Trivia::ignored, region.ignored);
    listed(trivia.hidden, Trivia::hidden, region.hidden);
    for (const auto* rule : trivia.ignored)
      if (std::ranges::find(trivia.hidden, rule) != trivia.hidden.end())
        throw Refused(std::string(rule->name) + " is both ignored and hidden");
    if (around != kNoToken) {
      if (region.trivia() == _cfg.regions[around].trivia()) return around;
      region.apart = static_cast<std::uint16_t>(*_readings.find(around));
      if (opening != kNoToken && region == _cfg.regions[opening])
        region.apart = opening;
    }
    const auto index = _cfg.regions.size();
    _cfg.regions.push_back(std::move(region));
    const auto [known, fresh] = _regionIds.insert(index);
    if (fresh && index == kNoToken)
      throw Refused("the grammar has too many trivia scopes");
    if (fresh) {
      _scopes.resize(_cfg.regions.size());
      _readings.insert(index);
    } else {
      _cfg.regions.pop_back();
    }
    return static_cast<std::uint16_t>(*known);
  }

  struct RegionOrder {
    const std::vector<Region>& regions;
    bool operator()(std::size_t a, std::size_t b) const {
      return regions[a] < regions[b];
    }
  };
  std::set<std::size_t, RegionOrder> _regionIds{RegionOrder{_cfg.regions}};
  // The first region of each reading.
  struct ReadingOrder {
    const std::vector<Region>& regions;
    bool operator()(std::size_t a, std::size_t b) const {
      return regions[a].trivia() < regions[b].trivia();
    }
  };
  std::set<std::size_t, ReadingOrder> _readings{ReadingOrder{_cfg.regions}};
  std::vector<Scope> _scopes = std::vector<Scope>(1);
  // Per terminal and role, its twin.
  std::map<std::pair<std::uint16_t, Trivia>, std::uint16_t> _twins;
  // Per image node in postorder, whether it holds a nest of its own context.
  std::vector<std::uint8_t> _wraps;
  VisitMarks _expanded;
  // The fold under way, an unordered group's, a bounded nest's or a nesting
  // choice's, and per marked nonterminal the fold whose prefix it carries.
  std::vector<std::uint32_t> _prefixes;
  std::uint32_t _fold = kNone;
  // Per image node, what `spelling` knows of it.
  std::unordered_map<ImageId, std::uint32_t> _spells;
  std::uint16_t _region = 0;
  std::uint32_t _rule = kNone;
  std::uint32_t _alternative = 0;
};

}  // namespace

Cfg lower(GrammarImage& image, const LowerDesc& desc) {
  return Lowering(image, desc).run();
}

}  // namespace cursiv::engine::gen
