#include "cursiv/engine/parser/Prefixes.hpp"

#include <algorithm>
#include <iterator>
#include <ranges>

#include "cursiv/engine/grammar/Refused.hpp"

namespace cursiv::engine::gen {

namespace {

constexpr std::uint32_t kUncertain = kNone - 1;

// The one action `state` takes on each terminal: kNone where it takes none,
// kUncertain where several, a tie or a token it may read again.
const PrefixPredictions::Actions& one_actions(PrefixPredictions::Cache& cache,
                                              const Cfg& cfg, const Packed& p,
                                              std::uint32_t state) {
  auto& known = cache.actions[state];
  auto& [row, doubted] = known;
  if (!row.empty()) return known;
  const PackedState& s = p.states[state];
  row.assign(cfg.terminals.size() + 1, kNone);
  doubted = Bits(row.size());
  for (std::size_t i = 0; i < s.actions.size();) {
    const auto t = s.actions[i].terminal;
    const auto first = i++;
    while (i < s.actions.size() && s.actions[i].terminal == t) ++i;
    row[t] = (i == first + 1 ||
              s.actions[first + 1].kind == PackedAction::Kind::reread)
                 ? static_cast<std::uint32_t>(first)
                 : kUncertain;
    if (s.doubts(t)) doubted.set(t);
  }
  for (const auto t : s.passes) row[t] = kUncertain;
  cache.tied[s.mode].each([&](std::size_t t) { row[t] = kUncertain; });
  return known;
}

// The terminals whose token can leave the reader at the start of a line, a
// dedent of no width too.
Bits line_ends(const Cfg& cfg, const Packed& p) {
  Bits out(cfg.terminals.size());
  if (cfg.indent == 0 && cfg.dedent == 0) return out;
  if (cfg.dedent != 0) out.set(cfg.dedent);
  std::vector<bool> afterLine(p.acceptSets.size());
  for (std::uint32_t s = 1; s < p.lexAccept.size(); ++s)
    for (const unsigned char c : {'\n', '\r'})
      afterLine[p.lexAccept[p.transition(s, c)]] = true;
  // Backtracking and matchers can move the end of a token off the automaton's
  // step.
  for (std::size_t set = 0; set < p.acceptSets.size(); ++set)
    for (const LexAccept& a : p.acceptSets[set])
      if (afterLine[set] || a.back != 0 || a.guard == LexTest::match)
        out.set(a.term);
  return out;
}

}  // namespace

PrefixPredictions::PrefixPredictions(
    const Packed& packed,
    const std::vector<std::vector<std::uint32_t>>& predecessors,
    const std::vector<bool>& givesBack)
    : predecessors(predecessors), givesBack(givesBack) {
  for (const auto& gotos : packed.gotos)
    singleGoto.push_back(!gotos.empty() &&
                         std::ranges::all_of(gotos, [&](const auto& site) {
                           return site.target == gotos.front().target;
                         }));
}

std::span<const std::uint32_t> PrefixPredictions::ancestors(std::uint32_t state,
                                                            std::uint32_t depth,
                                                            std::size_t limit) {
  std::span<const std::uint32_t> below;
  for (std::uint32_t d = 0;; ++d) {
    const auto [at, fresh] =
        cache.ancestors.try_emplace(std::uint64_t{state} << 32 | d);
    auto& level = at->second;
    if (fresh) {
      if (d == 0) level.push_back(state);
      for (const auto s : below)
        level.insert(level.end(), predecessors[s].begin(),
                     predecessors[s].end());
      sort_unique(level);
    }
    if (level.size() > limit) return {};
    if (d == depth) return level;
    below = level;
  }
}

void PrefixPredictions::share() {
  // Split the looks with the same arms until their steps agree too.
  std::vector<std::uint32_t> classOf(looks.size()), next(looks.size());
  std::map<std::vector<PrefixArm>, std::uint32_t> armsOf;
  for (std::size_t i = 0; i < looks.size(); ++i)
    classOf[i] = armsOf
                     .try_emplace(looks[i].arms,
                                  static_cast<std::uint32_t>(armsOf.size()))
                     .first->second;
  std::vector<std::size_t> first;
  for (std::size_t count = armsOf.size();; count = first.size()) {
    std::map<std::pair<std::uint32_t, Steps>, std::uint32_t> known;
    first.clear();
    for (std::size_t i = 0; i < looks.size(); ++i) {
      auto steps = looks[i].steps;
      for (auto& step : steps) step.second = classOf[step.second];
      const auto [at, fresh] =
          known.try_emplace({classOf[i], std::move(steps)},
                            static_cast<std::uint32_t>(first.size()));
      if (fresh) first.push_back(i);
      next[i] = at->second;
    }
    classOf.swap(next);
    if (first.size() == count) break;
  }
  std::vector<Look> kept;
  for (const auto i : first) {
    auto& look = kept.emplace_back(std::move(looks[i]));
    for (auto& step : look.steps) step.second = classOf[step.second];
  }
  looks = std::move(kept);
  // Ways come after those they lead to.
  std::vector<const Decision*> decisions(ways.size());
  for (const auto& [decision, way] : ways) decisions[way] = &decision;
  std::vector<PrefixPlan> planOf;
  std::map<Decision, std::uint32_t> left;
  const auto shared = [&](PrefixPlan plan) {
    if (plan.kind == kPlanWay) return planOf[plan.code];
    if (plan.kind == kPlanLook) plan.code = classOf[plan.code];
    return plan;
  };
  for (const auto* old : decisions) {
    Decision decision{old->depth, shared(old->fallback)};
    for (const auto& [state, plan] : old->contexts)
      if (const auto now = shared(plan); now != decision.fallback)
        decision.contexts.emplace_back(state, now);
    planOf.push_back(
        decision.contexts.empty()
            ? decision.fallback
            : PrefixPlan{left.try_emplace(std::move(decision), left.size())
                             .first->second,
                         kPlanWay});
  }
  for (auto& [cell, way] : cells) {
    const auto plan = planOf[way];
    way = plan.kind == kPlanWay
              ? plan.code
              : left.try_emplace({.fallback = plan}, left.size()).first->second;
  }
  ways = std::move(left);
}

// How many contexts one prediction may tell apart past the first state it reads
// under the cell's.
static constexpr std::size_t kDeepContexts = 32;
// How many looks one prediction takes to tell its arms.
static constexpr std::size_t kPrefixLooks = 32;
// How many terminals each arm beside one with no stack may take on average.
static constexpr std::size_t kFewTerminals = 4;

void prefix_predictions(PrefixPredictions& out, const Cfg& cfg, const Packed& p,
                        std::uint32_t state, std::uint32_t cell,
                        std::span<const PackedAction> actions,
                        std::span<const std::uint16_t> told) {
  // Reread arms are decided on the held token. Other arms reach a new reader.
  const bool rereads = actions.back().kind == PackedAction::Kind::reread;
  const auto terminal = actions.front().terminal;
  // The runtime starts a prediction only after a nonempty held token.
  if (terminal == kEndOfInput || terminal == cfg.dedent) return;
  if (out.cache.tied.empty()) {
    out.cache.tied.assign(p.modeCount(), Bits(cfg.terminals.size() + 1));
    for (std::uint16_t mode = 0; mode < p.modeCount(); ++mode)
      for (const auto held : p.modeTies[mode] | std::views::keys)
        out.cache.tied[mode].set(held);
    out.cache.endsLine = line_ends(cfg, p);
    out.cache.actions.resize(p.states.size());
    out.cache.rows.resize(p.states.size());
    out.cache.gotos.resize(p.states.size());
    out.cache.common.assign(p.gotos.size(), kNone);
    for (const PackedState& reader : p.states)
      // The raw mode cannot reproduce a line synthesized from trivia.
      out.cache.reads.push_back(
          (cfg.newlineIn.empty() ||
           std::ranges::none_of(reader.actions, [&](const PackedAction& a) {
             return std::ranges::binary_search(cfg.lines, a.terminal);
           })));
    // The column for an unknown caller holds the common destination. Two
    // different states may reach it by the same unconditional reduction.
    for (std::uint32_t nt = 0; nt < p.gotos.size(); ++nt) {
      const auto& sites = p.gotos[nt];
      if (sites.empty()) continue;
      const auto first = sites.front().target;
      const auto reduce = p.states[first].reduce;
      bool same = reduce != kNone;
      for (const PackedGoto& site : sites) {
        out.cache.gotos[site.from].emplace_back(nt, site.target);
        const auto& next = p.states[site.target];
        same &= next.reduce == reduce && next.height && !next.rereads();
      }
      if (out.singleGoto[nt]) {
        out.cache.common[nt] = first;
      } else if (same) {
        const auto& rule = cfg.productions[reduce];
        if (rule.mute() && out.singleGoto[rule.lhs])
          out.cache.common[nt] = p.gotos[rule.lhs].front().target;
      }
    }
  }
  const PackedState& from = p.states[state];
  struct Walk {
    const Cfg& cfg;
    const Packed& p;
    PrefixPredictions& predictions;
    // The states read under the first of the stack, by their depth.
    const std::map<std::uint32_t, std::uint32_t>* known = nullptr;
    // The stack is the frame `head` with the states `pushed` over it. It starts
    // `below` frames under the cell's state.
    std::uint32_t head = 0, below = 0;
    std::vector<std::uint32_t> pushed{};
    const PrefixPredictions::Frame& base() const {
      return predictions.cache.frames[head];
    }
    std::uint32_t state() const {
      return pushed.empty() ? base().state : pushed.back();
    }
    std::uint32_t size() const {
      return base().size + static_cast<std::uint32_t>(pushed.size());
    }
    void push(std::uint32_t state) { pushed.push_back(state); }
    void pop(std::uint32_t count) {
      for (; count && !pushed.empty(); --count) pushed.pop_back();
      for (; count; --count) head = base().parent;
    }
    // The frame of the whole stack, kept for other walks.
    std::uint32_t stack() {
      auto& frames = predictions.cache.frames;
      for (const auto state : pushed) {
        const auto [at, fresh] = predictions.cache.frameOf.try_emplace(
            std::uint64_t{head} << 32 | state,
            static_cast<std::uint32_t>(frames.size()));
        if (fresh) frames.push_back({state, head, base().size + 1});
        head = at->second;
      }
      pushed.clear();
      return head;
    }
    void restart(std::uint32_t frame, std::uint32_t under) {
      head = frame;
      below = under;
      pushed.clear();
    }
    // The depth of the unread state a reduction stopped on, zero for none.
    std::uint32_t missing = 0;
    // The last action lookup. kNone refuses the token, kUncertain may be a
    // split.
    std::uint32_t column = 0;
    // The fewest frames of the stack a reduction left.
    std::uint32_t kept = 0;
    bool tested = false;   // A condition on the text may still refuse it.
    bool doubted = false;  // The token may be read again where it is refused.

    void begin(std::uint32_t frame,
               const std::map<std::uint32_t, std::uint32_t>& under) {
      known = &under;
      resume(frame, 0);
      kept = size();
    }

    void resume(std::uint32_t frame, std::uint32_t under) {
      restart(frame, under);
      missing = 0;
      predictions.cache.walked.next();
      column = 0;
      tested = doubted = false;
    }

    bool go(std::uint32_t target, bool held) {
      if (held && p.states[target].rereads()) return false;
      const auto node =
          target + (held ? 0 : static_cast<std::uint32_t>(p.states.size()));
      if (!predictions.cache.walked.first(node)) return false;
      push(target);
      return true;
    }

    // Reduces `production`, which takes `count` frames off. A test may give the
    // held token back to the text.
    bool reduce(std::uint32_t production, std::uint32_t count, bool held) {
      const Production& rule = cfg.productions[production];
      if (rule.start || rule.implied) return false;
      tested |= rule.tested();
      doubted |= held && predictions.givesBack[production];
      const auto height = size();
      kept = std::min(kept, height - std::min(count, height));
      if (count >= height) {
        const auto wanted = below + count + 1 - height;
        const auto at = known->lower_bound(wanted);
        if (at == known->end() || at->first != wanted) {
          // A folded reduction may pop different heights. Use it only
          // beyond the last frame whose depth the prediction can inspect.
          const auto common = predictions.cache.common[rule.lhs];
          if (common == kNone ||
              (at != known->end() && !predictions.singleGoto[rule.lhs])) {
            missing = wanted;
            return false;
          }
          restart(0, wanted - 1);
          return go(common, held);
        }
        restart(0, wanted);
        push(at->second);
      } else {
        pop(count);
      }
      const auto& gotos = predictions.cache.gotos[state()];
      const auto site = std::ranges::lower_bound(
          gotos, rule.lhs, {}, &std::pair<std::uint32_t, std::uint32_t>::first);
      return site != gotos.end() && site->first == rule.lhs &&
             go(site->second, held);
    }

    // The one action of the top state on `terminal`.
    bool on(std::uint16_t terminal, PackedAction& action) {
      const PackedState& reader = p.states[state()];
      if (reader.reduce != kNone) {
        action = {terminal, PackedAction::Kind::reduce, reader.reduce};
        action.frames = reader.height;
        return true;
      }
      const auto& actions = one_actions(predictions.cache, cfg, p, state());
      column = actions.one[terminal];
      doubted |= actions.doubted.test(terminal);
      if (column >= kUncertain) return false;
      action = reader.actions[column];
      return true;
    }

    // Takes `action` on `terminal`, then the top state's, to its shift.
    bool shift(std::uint16_t terminal, PackedAction action) {
      for (;;) {
        if (action.kind == PackedAction::Kind::shift) {
          tested |= action.gap != kAnyGap;
          push(action.value);
          return true;
        }
        if (action.kind != PackedAction::Kind::reduce ||
            !reduce(action.value, action.frames, true) || !on(terminal, action))
          return false;
      }
    }

    // Whether no reading of the token goes on where the walk stopped.
    bool refused() const { return column == kNone && !doubted; }
    // Whether another token may be read where a condition fails.
    bool open() const { return tested && doubted; }

    bool reader(std::uint16_t shifted) {
      predictions.cache.walked.first(p.states.size() + state());
      while (p.states[state()].reduce != kNone)
        if (!reduce(p.states[state()].reduce, p.states[state()].height, false))
          return false;
      const auto top = state();
      return predictions.cache.reads[top] &&
             !(p.states[top].indents &&
               predictions.cache.endsLine.test(shifted));
    }

    // The conflict encountered by the last lookup on t.
    std::span<const PackedAction> stopped_fork(std::uint16_t t) const {
      if (column != kUncertain) return {};
      const auto top = state();
      if (doubted || predictions.cache.tied[p.states[top].mode].test(t))
        return {};
      const auto choices = p.states[top].on(t);
      return choices.size() > 1 ? choices : std::span<const PackedAction>{};
    }
  };
  // The states a plan is made for, by their depth under the cell's.
  std::map<std::uint32_t, std::uint32_t> under;
  const std::map<std::uint32_t, std::uint32_t> nothing;
  Walk w{cfg, p, out};
  std::string rowShifts;
  const auto intern_row = [&] {
    const auto [at, fresh] = out.cache.shifts.try_emplace(rowShifts);
    if (fresh) {
      auto& shifts = at->second;
      shifts.taken = shifts.ends = Bits(rowShifts.size());
      for (std::size_t t = 0; t < rowShifts.size(); ++t)
        if (rowShifts[t] != 0)
          (rowShifts[t] == 1 ? shifts.ends : shifts.taken).set(t);
    }
    return std::to_address(at);
  };
  const auto row_of = [&](std::uint32_t reader) -> PrefixPredictions::Row& {
    using enum PackedAction::Kind;
    auto& row = out.cache.rows[reader];
    if (row.shifts) return row;
    const auto& actions = p.states[reader].actions;
    const auto& columns = one_actions(out.cache, cfg, p, reader).one;
    rowShifts.assign(cfg.terminals.size() + 1, 0);
    for (const auto line : cfg.lines) rowShifts[line] = 1;
    for (std::size_t i = 0; i < actions.size(); ++i) {
      const auto& action = actions[i];
      const auto t = action.terminal;
      if (cfg.dedent && t == cfg.dedent) rowShifts[kEndOfInput] = 1;
      if (action.kind == reread) continue;
      row.direct = row.direct || action.kind == shift;
      if (t == kEndOfInput || std::ranges::binary_search(cfg.lines, t)) {
        rowShifts[t] = 1;
      } else {
        rowShifts[t] = 2;
        row.tentative = row.tentative || columns[t] != i ||
                        action.kind != shift || action.gap != kAnyGap;
      }
    }
    row.shifts = intern_row();
    return row;
  };
  using Rival = PrefixPredictions::Rival;
  // Drop only proven refusals.
  const auto next_shifts = [&](std::uint32_t stack) {
    auto& frames = out.cache.frames;
    if (frames[stack].next) return frames[stack].next;
    std::vector<std::uint32_t> states;
    for (auto at = stack; at; at = frames[at].parent) {
      states.push_back(frames[at].state);
      const auto found = out.cache.tops.find(states);
      if (found != out.cache.tops.end())
        return frames[stack].next = found->second;
    }
    const auto top = states.front();
    const auto& row = row_of(top);
    rowShifts = row.shifts->first;
    auto kept = frames[stack].size;
    if (row.tentative)
      for (std::uint16_t t = 1; t < rowShifts.size(); ++t) {
        if (rowShifts[t] != 2) continue;
        w.begin(stack, nothing);
        PackedAction step;
        if (!(w.on(t, step) && w.shift(t, step)) && w.refused())
          rowShifts[t] = 0;
        kept = std::min(kept, w.kept);
      }
    // A token may be read as any terminal its own is tied with.
    const std::string own = rowShifts;
    for (const auto& [held, tie] : p.modeTies[p.states[top].mode])
      for (const auto t : p.ties[tie])
        rowShifts[held] = std::max(rowShifts[held], own[t]);
    auto* const made = frames[stack].next = intern_row();
    if (kept) {
      states.resize(states.size() - kept + 1);
      out.cache.tops[std::move(states)] = made;
    }
    return made;
  };
  // The stack the last walk left to read the next token, 0 where unproven.
  const auto reads_on = [&](bool shifted, std::uint16_t t) {
    return shifted && w.reader(t) && !p.states[w.state()].whole ? w.stack() : 0;
  };
  // That stack once `stack` shifted `t`.
  const auto after = [&](std::uint32_t stack, std::uint16_t t) {
    if (t == cfg.indent || t == cfg.dedent) return 0u;
    w.begin(stack, nothing);
    PackedAction step;
    return reads_on(w.on(t, step) && w.shift(t, step) && !w.open(), t);
  };
  // What a reader does on each next token: one with no stack may take any.
  const auto row_under = [&](std::uint32_t stack) {
    if (stack) return next_shifts(stack);
    rowShifts.assign(cfg.terminals.size() + 1, 2);
    rowShifts[kEndOfInput] = 1;
    return intern_row();
  };
  // An open arm takes the token the others read.
  const auto mode_of = [&](const Rival& rival) -> std::uint16_t {
    return rival.open ? kSameMode
                      : p.states[out.cache.frames[rival.stack].state].mode;
  };
  const auto store_row = [&](PrefixPredictions::ShiftRows::value_type& entry) {
    const auto& shifts = entry.first;
    auto& row = entry.second.row;
    if (row == kNone) {
      row = static_cast<std::uint32_t>(out.shifts.size() / shifts.size());
      if (row > UINT16_MAX) throw Refused("too many prediction shifts");
      out.shifts.insert(out.shifts.end(), shifts.begin(), shifts.end());
    }
    return static_cast<std::uint16_t>(row);
  };
  // Adds a reader, those of one mode together.
  const auto add_arm = [&](PrefixPredictions::Look& look, std::uint16_t mode,
                           PrefixPredictions::ShiftRows::value_type& row,
                           std::size_t origin, std::uint16_t held) {
    if (!std::in_range<std::uint16_t>(origin))
      throw Refused("too many arms in a prediction cell");
    const auto at =
        std::ranges::upper_bound(look.arms, mode, {}, &PrefixArm::mode);
    look.arms.insert(
        at, {store_row(row), mode, static_cast<std::uint16_t>(origin), held});
  };
  // The rivals of an arm follow each other.
  const auto add_rival = [](std::vector<Rival>& to, const Rival& rival) {
    for (auto i = to.size(); i && to[i - 1].arm == rival.arm; --i)
      if (to[i - 1] == rival) return;
    to.push_back(rival);
  };
  const auto one_arm = [](const std::vector<Rival>& of) {
    return of.front().arm == of.back().arm;
  };
  // Two arms that may read otherwise are never told apart.
  const auto tellable = [](const std::vector<Rival>& of) {
    std::uint32_t open = kNone;
    for (const Rival& rival : of) {
      if (!rival.open) continue;
      if (open != kNone && open != rival.arm) return false;
      open = rival.arm;
    }
    return true;
  };
  // The look at the next token of `rivals`, and at those after it while
  // several arms take the same.
  const auto plan_of = [&](const std::vector<Rival>& rivals) -> PrefixPlan {
    const auto known = out.cache.plans.find(rivals);
    if (known != out.cache.plans.end()) return known->second;
    struct Node {
      std::vector<Rival> rivals;
      std::uint32_t look = kNone;
      std::vector<std::pair<std::uint16_t, std::uint32_t>> steps{};
      std::size_t unique = 0, shared = 0;
      bool direct = false, blind = false, told = false;
    };
    const Bits& every = row_under(0)->second.taken;
    std::vector<Node> nodes;
    std::map<std::vector<Rival>, std::uint32_t> places;
    const auto node_of = [&](std::vector<Rival> of) {
      const auto [place, fresh] =
          places.try_emplace(of, static_cast<std::uint32_t>(nodes.size()));
      if (fresh) {
        auto& node = nodes.emplace_back(Node{std::move(of)});
        const auto stored = out.cache.plans.find(node.rivals);
        node.told =
            stored != out.cache.plans.end() && stored->second.kind == kPlanLook;
        if (node.told) node.look = stored->second.code;
      }
      return place->second;
    };
    node_of(rivals);
    for (std::uint32_t n = 0; n < nodes.size(); ++n) {
      if (nodes[n].told) continue;
      const auto here = nodes[n].rivals;
      // The terminals some arm reads on, those several do, an open one any, and
      // those that end the look.
      const auto width = cfg.terminals.size() + 1;
      std::vector<const Bits*> rows;
      Bits read(width), arm(width), once(width), several(width), ends(width);
      for (std::size_t i = 0; i < here.size(); ++i) {
        const Rival& rival = here[i];
        if (rival.stack)
          nodes[n].direct |= row_of(out.cache.frames[rival.stack].state).direct;
        else
          nodes[n].blind = true;
        const auto& shifts = row_under(rival.stack)->second;
        rows.push_back(&shifts.taken);
        read.merge(shifts.taken);
        ends.merge(shifts.ends);
        arm.merge(rival.open ? every : shifts.taken);
        if (i + 1 < here.size() && here[i + 1].arm == rival.arm) continue;
        Bits both = once;
        several.merge(both &= arm);
        once.merge(arm);
        arm.clear();
      }
      read.remove(ends);
      several &= read;
      read.remove(several);
      nodes[n].unique = read.count();
      nodes[n].shared = several.count();
      // Readers of other modes may read other tokens.
      if (std::ranges::any_of(here, [&](const Rival& rival) {
            return mode_of(rival) != mode_of(here.front());
          }))
        ++nodes[n].unique;
      // An arm with no stack tells nothing of its next tokens.
      if (nodes[n].blind) continue;
      several.each([&](std::size_t t) {
        if (nodes.size() >= kPrefixLooks) return;
        // An open arm stays where its known reading refuses the token.
        std::vector<Rival> then;
        for (std::size_t i = 0; i < here.size(); ++i) {
          if (!here[i].open && !rows[i]->test(t)) continue;
          const auto stack =
              after(here[i].stack, static_cast<std::uint16_t>(t));
          add_rival(then,
                    {stack, here[i].arm, kNoToken, here[i].open || !stack});
        }
        // The arms that meet stay together.
        if (tellable(then) &&
            std::ranges::any_of(then, [&](const Rival& rival) {
              return rival.stack != then.front().stack;
            })) {
          const auto next = node_of(std::move(then));
          nodes[n].steps.emplace_back(t, next);
        }
      });
    }
    // Keep the steps to looks that tell arms. Before reductions, look only when
    // more terminals tell than do not, and beside an arm with no stack when the
    // others take few.
    const auto telling = [&](const Node& node) {
      return static_cast<std::size_t>(std::ranges::count_if(
          node.steps,
          [&](const auto& step) { return nodes[step.second].told; }));
    };
    for (bool changed = true; changed;) {
      changed = false;
      for (auto& node : nodes | std::views::reverse) {
        if (node.told) continue;
        const auto steps = telling(node);
        const auto rest = node.shared - steps;
        if (node.blind ? rest <= kFewTerminals * (node.rivals.size() - 1)
                       : node.unique + steps > (node.direct ? 0 : rest))
          changed = node.told = true;
      }
    }
    PrefixPlan plan;
    if (nodes.front().told) {
      std::vector<std::uint32_t> kept{0};
      std::vector<bool> seen(nodes.size());
      seen[0] = true;
      for (std::size_t i = 0; i < kept.size(); ++i)
        for (const auto& [t, next] : nodes[kept[i]].steps)
          if (nodes[next].told && nodes[next].look == kNone && !seen[next]) {
            seen[next] = true;
            kept.push_back(next);
          }
      // Number them first: a step may lead back.
      for (const auto n : kept) {
        nodes[n].look = static_cast<std::uint32_t>(out.looks.size());
        out.looks.emplace_back();
        out.cache.plans[nodes[n].rivals] = {nodes[n].look, kPlanLook};
      }
      for (const auto n : kept) {
        auto& look = out.looks[nodes[n].look];
        for (const auto& rival : nodes[n].rivals)
          add_arm(look, mode_of(rival),
                  *row_under(rival.open ? 0 : rival.stack), rival.arm,
                  rival.held);
        for (const auto& [t, next] : nodes[n].steps)
          if (nodes[next].told) look.steps.emplace_back(t, nodes[next].look);
      }
      plan = {nodes.front().look, kPlanLook};
    }
    out.cache.plans[rivals] = plan;
    return plan;
  };
  struct Branch {
    std::uint32_t head, below;
    std::span<const PackedAction> actions;
  };
  std::vector<Branch> pending;
  VisitMarks forks;
  w.push(state);
  const auto cellStack = w.stack();
  // The plan under the known states. `needed` receives the depth of a state
  // that has to be known too.
  const auto plan_under = [&](std::uint32_t& needed) -> PrefixPlan {
    if (rereads) {
      // The stack takes the token where one action's walk shifts it and the
      // others' are refused; none of them where every walk is refused.
      auto taker = static_cast<std::uint32_t>(actions.size()) - 1;
      for (std::uint32_t a = 0; a + 1 < actions.size(); ++a) {
        w.begin(cellStack, under);
        const bool shifts = w.shift(terminal, actions[a]);
        if (!shifts && w.refused()) continue;
        if (!shifts) needed = w.missing;
        if (!shifts || w.tested || taker + 1 != actions.size()) return {};
        taker = a;
      }
      return {taker, kPlanArm};
    }
    // The stacks each action's walks read the next token with, through every
    // split on the held one. A refused walk leaves the split; one that stops
    // unproven is open.
    std::vector<Rival> rivals;
    for (std::uint32_t a = 0; a < actions.size(); ++a) {
      const auto t = actions[a].terminal;
      const auto held = told.empty() ? kNoToken : told[a];
      w.begin(cellStack, under);
      forks.next();
      pending.assign(1, {cellStack, 0, actions.subspan(a, 1)});
      while (!pending.empty()) {
        const auto [head, below, choices] = pending.back();
        pending.pop_back();
        for (const auto& action : choices) {
          w.resume(head, below);
          w.doubted = from.doubts(t);
          const auto stack = reads_on(w.shift(t, action), t);
          if ((needed = w.missing)) return {};
          if (!stack && w.refused()) continue;
          const auto nested = stack || w.tested
                                  ? std::span<const PackedAction>{}
                                  : w.stopped_fork(t);
          if (nested.empty() || !forks.first(w.state()))
            add_rival(rivals, {stack, a, held, !stack || w.open()});
          else
            pending.push_back({w.stack(), w.below, nested});
        }
      }
    }
    if (rivals.empty() || !tellable(rivals)) return {};
    // An arm that takes the token blocks an insertion, whatever comes after
    // it: the arms that insert stand last.
    const auto implies = [&](const Rival& rival) {
      return actions[rival.arm].implies(cfg);
    };
    if (implies(rivals.front()) != implies(rivals.back())) return {};
    if (one_arm(rivals)) return {rivals.front().arm, kPlanArm};
    return plan_of(rivals);
  };
  const auto way_of = [&](PrefixPredictions::Decision decision) {
    return out.ways
        .try_emplace(std::move(decision),
                     static_cast<std::uint32_t>(out.ways.size()))
        .first->second;
  };
  // Reads one more state wherever a plan needs it.
  std::size_t left = kDeepContexts;
  const auto decide = [&](const auto& self) -> PrefixPlan {
    std::uint32_t needed = 0;
    const PrefixPlan plan = plan_under(needed);
    if (needed == 0) return plan;
    const auto over = under.lower_bound(needed);
    const auto above =
        over == under.begin()
            ? std::pair{0u, state}
            : std::pair<std::uint32_t, std::uint32_t>(*std::prev(over));
    const bool nearest = under.empty();
    const auto sources = out.ancestors(above.second, needed - above.first,
                                       nearest ? p.states.size() : left);
    if (!nearest) left -= sources.size();
    PrefixPredictions::Decision decision{.depth = needed};
    // The plan most states take stands for all; the others are listed.
    std::map<PrefixPlan, std::size_t> taken;
    for (const auto source : sources) {
      under[needed] = source;
      decision.contexts.emplace_back(source, self(self));
      ++taken[decision.contexts.back().second];
    }
    under.erase(needed);
    if (taken.empty()) return {};
    decision.fallback = std::ranges::max_element(taken, {}, [](const auto& t) {
                          return t.second;
                        })->first;
    if (taken.size() == 1) return decision.fallback;
    std::erase_if(decision.contexts, [&](const auto& context) {
      return context.second == decision.fallback;
    });
    return {way_of(std::move(decision)), kPlanWay};
  };
  const PrefixPlan plan = decide(decide);
  if (plan.kind == kPlanWay)
    out.cells[cell] = plan.code;
  else if (plan.kind != kPlanNone)
    out.cells[cell] = way_of({.fallback = plan});
}

}  // namespace cursiv::engine::gen
