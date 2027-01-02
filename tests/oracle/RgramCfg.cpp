#include "oracle/RgramCfg.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cursiv {
namespace {

using Sym = RgramCfg::Sym;

Sym term(char t) { return {.kind = Sym::Kind::term, .tok = t}; }
Sym call(unsigned nt) { return {.kind = Sym::Kind::nt, .nt = nt}; }

constexpr std::string_view kBlanks = " \n";

// An item of the chart: a production read up to `dot` since the set `from`.
struct Item {
  unsigned k = 0, dot = 0, from = 0;
};

// What is asked about the next token at a place: nothing yet, its conditions,
// then the stops too, from the tokens read under the conditions.
enum class Stage : std::uint8_t { open, asked, settled };

// The items at one place of the text whose next token reads `begin` to `end`,
// after the gap that starts at `gap`. That token is empty at the text's end.
struct Set {
  std::size_t gap = 0, begin = 0, end = 0;
  std::vector<Item> items{};
  // Those that may read a token past the gap: inside a region, only those a
  // region that begins here leads to.
  std::vector<Item> live{};
  std::unordered_set<std::uint64_t> seen{};
  // The tokens an item reads there.
  std::string read{};
  Stage stage = Stage::open;

  bool reads(char tok) const { return read.find(tok) != std::string::npos; }
  bool add(const Item& it) {
    const std::uint64_t key =
        (std::uint64_t{it.k} << 40) | (std::uint64_t{it.dot} << 20) | it.from;
    if (!seen.insert(key).second) return false;
    items.push_back(it);
    return true;
  }
};

// Whether a condition or a stop holds at `at`. A condition asks the whole next
// token; a stop, the token each reading takes, or the longest alone.
bool holds(const Sym& s, bool tight, const RgramGrammar& g,
           std::string_view text, const Set& at, bool longest) {
  if (s.kind == Sym::Kind::stop)
    return at.stage != Stage::settled || !at.reads(s.tok) ||
           (!longest && at.read.size() > 1);
  const auto token = [&](bool wanted) {
    const std::size_t end = g.words.at(s.tok).end(text, at.begin);
    return at.stage == Stage::open ||
           (end > at.begin && end >= at.end) == wanted;
  };
  const std::string_view gap = text.substr(at.gap, at.begin - at.gap);
  const bool end = at.begin == text.size() && (!tight || gap.empty());
  const bool line = gap.find('\n') != std::string_view::npos;
  switch (s.cond) {
    case RgramCond::notTok:
      return token(false);
    case RgramCond::andTok:
      return token(true);
    case RgramCond::line:
      return line;
    case RgramCond::noLine:
      return !line;
    case RgramCond::lineOrTok:
      return line || token(true);
    case RgramCond::none:
      return gap.empty();
    case RgramCond::notNone:
      return !gap.empty();
    case RgramCond::lineOrEof:
      return line || end;
    case RgramCond::eof:
      return end;
  }
  return false;
}

// An Earley chart of the text. With `longest`, only the longest token an item
// reads goes on from a place, a fixed one before a pattern; without it, every
// token does.
std::vector<Set> chart(const RgramCfg& cfg, const RgramGrammar& g,
                       std::string_view text, bool longest) {
  std::vector<Set> sets;
  std::map<std::size_t, std::vector<Item>> next{{0, {}}};
  for (; !next.empty(); next.erase(next.begin())) {
    const auto& [gap, read] = *next.begin();
    const std::size_t begin =
        std::min(text.find_first_not_of(kBlanks, gap), text.size());
    std::set<std::size_t, std::greater<>> ends;
    for (const auto& [x, word] : g.words) ends.insert(word.end(text, begin));
    if (begin != text.size()) ends.erase(begin);
    for (const std::size_t end : ends) {
      const auto i = static_cast<unsigned>(sets.size());
      Set& here =
          sets.emplace_back(Set{.gap = gap, .begin = begin, .end = end});
      const auto fill = [&] {
        here.items.clear();
        here.seen.clear();
        for (const Item& it : read) here.add(it);
        if (gap == 0)
          for (const unsigned k : cfg.of[0]) here.add({k, 0, i});
        for (bool changed = true; changed;) {
          changed = false;
          for (std::size_t q = 0; q < here.items.size(); ++q) {
            const Item it = here.items[q];
            const RgramCfg::Prod& p = cfg.prods[it.k];
            if (it.dot == p.rhs.size()) {
              const Set& from = sets[it.from];
              const auto& callers = it.from == i ? from.items : from.live;
              for (std::size_t c = 0; c < callers.size(); ++c) {
                const Item up = callers[c];
                const RgramCfg::Prod& u = cfg.prods[up.k];
                if (up.dot < u.rhs.size() &&
                    u.rhs[up.dot].kind == Sym::Kind::nt &&
                    u.rhs[up.dot].nt == p.lhs)
                  changed = here.add({up.k, up.dot + 1, up.from}) || changed;
              }
              continue;
            }
            const Sym& s = p.rhs[it.dot];
            if (s.kind == Sym::Kind::nt) {
              for (const unsigned k : cfg.of[s.nt])
                changed = here.add({k, 0, i}) || changed;
              // What derives nothing here was completed before this item came.
              for (std::size_t c = 0; c < here.items.size(); ++c) {
                const Item e = here.items[c];
                if (e.from == i && cfg.prods[e.k].lhs == s.nt &&
                    e.dot == cfg.prods[e.k].rhs.size())
                  changed = here.add({it.k, it.dot + 1, it.from}) || changed;
              }
            } else if (s.kind != Sym::Kind::term &&
                       holds(s, p.tight, g, text, here, longest)) {
              changed = here.add({it.k, it.dot + 1, it.from}) || changed;
            }
          }
        }
      };
      const auto cross = [&] {
        here.live.clear();
        std::set<unsigned> called;
        std::vector<char> in(here.items.size());
        for (bool changed = true; std::exchange(changed, false);)
          for (std::size_t q = 0; q < here.items.size(); ++q) {
            const Item& it = here.items[q];
            const RgramCfg::Prod& p = cfg.prods[it.k];
            if (in[q] != 0 || (p.tight && gap != begin &&
                               !(it.from == i && called.contains(p.lhs))))
              continue;
            in[q] = changed = true;
            here.live.push_back(it);
            if (it.dot < p.rhs.size() && p.rhs[it.dot].kind == Sym::Kind::nt)
              called.insert(p.rhs[it.dot].nt);
          }
      };
      const auto waits = [&](const Item& it) {
        const std::vector<Sym>& rhs = cfg.prods[it.k].rhs;
        return begin < end && it.dot < rhs.size() &&
                       rhs[it.dot].kind == Sym::Kind::term &&
                       g.words.at(rhs[it.dot].tok).end(text, begin) == end
                   ? rhs[it.dot].tok
                   : '\0';
      };
      const auto fixed = [&](char x) {
        return g.words.at(x).kind != RgramWord::Kind::run;
      };
      const auto choose = [&] {
        here.read.clear();
        cross();
        for (const Item& it : here.live)
          if (const char x = waits(it); x != 0 && !here.reads(x))
            here.read += x;
        if (longest && std::ranges::any_of(here.read, fixed))
          std::erase_if(here.read, [&](char x) { return !fixed(x); });
      };
      for (const Stage stage : {Stage::open, Stage::asked, Stage::settled}) {
        here.stage = stage;
        fill();
        choose();
        if (stage == Stage::open && here.read.empty() && begin < end) break;
      }
      if (here.stage == Stage::open) {
        sets.pop_back();
        continue;
      }
      for (const Item& it : here.live)
        if (const char x = waits(it); x != 0 && here.reads(x))
          next[end].push_back({it.k, it.dot + 1, it.from});
      if (longest) break;
    }
  }
  return sets;
}

// Whether the chart ends on the whole entry.
bool complete(const RgramCfg& cfg, std::string_view text,
              const std::vector<Set>& sets) {
  return std::ranges::any_of(sets, [&](const Set& s) {
    return s.begin == text.size() &&
           std::ranges::any_of(s.items, [&](const Item& it) {
             const RgramCfg::Prod& p = cfg.prods[it.k];
             return p.lhs == 0 && it.dot == p.rhs.size() &&
                    sets[it.from].gap == 0;
           });
  });
}

}  // namespace

RgramCfg::RgramCfg(const RgramGrammar& g) : _g(&g) {
  const auto k = static_cast<unsigned>(g.rules.size());
  _tightOf.assign(k, 0);
  _tokOf.assign(256, 0);
  for (unsigned i = 0; i < k; ++i) fresh("N" + std::to_string(i));
  for (unsigned i = 0; i < k; ++i) add(i, g.rules[i], false);
}

unsigned RgramCfg::fresh(std::string name, bool isRegion) {
  of.emplace_back();
  node.push_back(std::move(name));
  region.push_back(isRegion ? 1 : 0);
  return static_cast<unsigned>(of.size() - 1);
}

void RgramCfg::push(unsigned lhs, std::vector<Sym> rhs, bool tight) {
  of[lhs].push_back(static_cast<unsigned>(prods.size()));
  prods.push_back({lhs, std::move(rhs), tight});
}

void RgramCfg::add(unsigned lhs, const RgramExpr& e, bool tight) {
  if (e.kind == RgramKind::alt) {
    for (const RgramExpr& x : e.children) push(lhs, syms(x, tight), tight);
  } else {
    push(lhs, syms(e, tight), tight);
  }
}

std::vector<Sym> RgramCfg::syms(const RgramExpr& e, bool tight) {
  switch (e.kind) {
    case RgramKind::seq: {
      std::vector<Sym> out;
      for (const RgramExpr& x : e.children) {
        std::vector<Sym> part = syms(x, tight);
        out.insert(out.end(), part.begin(), part.end());
      }
      return out;
    }
    case RgramKind::skip: {
      const unsigned x = fresh({}, true);
      push(x, syms(e.children[0], true), true);
      return {call(x)};
    }
    case RgramKind::ref:
      if (!tight) return {call(e.ref)};
      // A rule a region reaches is read a second time, tight.
      if (_tightOf[e.ref] == 0) {
        const unsigned c = fresh("N" + std::to_string(e.ref));
        _tightOf[e.ref] = c + 1;
        add(c, _g->rules[e.ref], true);
      }
      return {call(_tightOf[e.ref] - 1)};
    case RgramKind::cond:
      return {Sym{.kind = Sym::Kind::cond, .tok = e.tok, .cond = e.cond}};
    case RgramKind::tok:
      return {term(e.tok)};
    case RgramKind::tokNode: {
      unsigned& t = _tokOf[static_cast<unsigned char>(e.tok)];
      if (t == 0) {
        t = fresh(std::string("T") + e.tok) + 1;
        push(t - 1, {term(e.tok)}, true);
      }
      return {call(t - 1)};
    }
    default:
      break;
  }
  const unsigned x = fresh();
  if (e.kind == RgramKind::alt) {
    for (const RgramExpr& a : e.children) push(x, syms(a, tight), tight);
    return {call(x)};
  }
  const std::vector<Sym> body = syms(e.children[0], tight);
  const Sym stop{.kind = Sym::Kind::stop,
                 .tok = e.committed ? e.children[0].children[0].tok : '\0'};
  const auto self_then_body = [&](unsigned self) {
    std::vector<Sym> out{call(self)};
    out.insert(out.end(), body.begin(), body.end());
    return out;
  };
  switch (e.kind) {
    case RgramKind::opt:
      push(x, e.committed ? std::vector<Sym>{stop} : std::vector<Sym>{}, tight);
      push(x, body, tight);
      break;
    case RgramKind::many:
      push(x, {}, tight);
      push(x, self_then_body(x), tight);
      break;
    case RgramKind::some:
      push(x, body, tight);
      push(x, self_then_body(x), tight);
      break;
    case RgramKind::sep: {
      const unsigned y = fresh();
      push(y, body, tight);
      std::vector<Sym> more{call(y), term(',')};
      more.insert(more.end(), body.begin(), body.end());
      push(y, std::move(more), tight);
      push(x, {}, tight);
      push(x, {call(y)}, tight);
      break;
    }
    case RgramKind::rep:
      for (unsigned n = e.lo; n <= e.hi; ++n) {
        std::vector<Sym> turns;
        for (unsigned t = 0; t < n; ++t)
          turns.insert(turns.end(), body.begin(), body.end());
        push(x, std::move(turns), tight);
      }
      break;
    default:
      break;
  }
  if (e.committed && (e.kind == RgramKind::many || e.kind == RgramKind::some))
    return {call(x), stop};
  return {call(x)};
}

// `regionGap` marks a token inside a region past its first: the gap before it
// is the region's, and a drawn document mostly leaves it empty.
bool RgramCfg::derive(RgramRandom& r, unsigned nt, unsigned depth,
                      bool inRegion, std::vector<char>& toks,
                      std::vector<char>& regionGap) const {
  if (toks.size() > 14 || depth > 256) return false;
  const std::vector<unsigned>& ps = of[nt];
  unsigned k = ps[0];
  if (depth > 7) {
    for (const unsigned q : ps)
      if (prods[q].rhs.size() < prods[k].rhs.size()) k = q;
  } else {
    k = ps[r.below(static_cast<unsigned>(ps.size()))];
  }
  const std::size_t first = toks.size();
  const bool inner = inRegion || region[nt] != 0;
  for (const Sym& s : prods[k].rhs) {
    const bool past = inner && (inRegion || toks.size() > first);
    if (s.kind == Sym::Kind::term) {
      regionGap.push_back(past ? 1 : 0);
      toks.push_back(s.tok);
    } else if (s.kind == Sym::Kind::nt &&
               !derive(r, s.nt, depth + 1, past, toks, regionGap)) {
      return false;
    }
  }
  return true;
}

std::vector<std::string> RgramCfg::documents(std::uint64_t seed,
                                             unsigned count) const {
  constexpr char kAny[] = {'a', 'b', 'c', 'd', ','};
  const char* const kGaps[] = {"", " ", " ", "\n", "  \n "};
  const char* const kEdges[] = {"", "", "\n"};
  RgramRandom r{.state = seed};
  std::vector<std::string> out;
  std::set<std::string> seen;
  for (unsigned tries = 0; out.size() < count && tries < count * 20; ++tries) {
    std::vector<char> toks, regionGap;
    if (!derive(r, 0, 0, false, toks, regionGap)) continue;
    // Some texts are damaged by one token: inserted, dropped or replaced.
    if (r.unit() < 0.4 && !toks.empty()) {
      const unsigned m = r.below(3);
      const unsigned j = r.below(static_cast<unsigned>(toks.size()) + 1);
      if (m == 0) {
        toks.insert(toks.begin() + j, kAny[r.below(5)]);
        regionGap.insert(regionGap.begin() + j, 0);
      } else if (m == 1 && j < toks.size()) {
        toks.erase(toks.begin() + j);
        regionGap.erase(regionGap.begin() + j);
      } else if (j < toks.size()) {
        toks[j] = kAny[r.below(5)];
      }
    }
    std::vector<std::string> gaps(toks.size() + 1);
    for (std::string& g : gaps) g = kGaps[r.below(5)];
    for (std::size_t q = 0; q < toks.size(); ++q)
      if (regionGap[q] != 0 && r.unit() < 0.9) gaps[q].clear();
    gaps.front() = kEdges[r.below(3)];
    gaps.back() = kEdges[r.below(3)];
    std::string text = gaps[0];
    for (std::size_t q = 0; q < toks.size(); ++q) {
      const RgramWord& word = _g->words.at(toks[q]);
      if (word.kind != RgramWord::Kind::run)
        text += word.chars;
      else
        for (unsigned n = r.range(1, 3); n > 0; --n)
          text += word.chars[r.below(static_cast<unsigned>(word.chars.size()))];
      text += gaps[q + 1];
    }
    if (seen.insert(text).second) out.push_back(std::move(text));
  }
  return out;
}

RgramVerdict RgramCfg::read(std::string_view text, bool tree) const {
  const std::vector<Set> sets = chart(*this, *_g, text, true);
  RgramVerdict v;
  v.accepted = complete(*this, text, sets);
  v.derived =
      v.accepted || complete(*this, text, chart(*this, *_g, text, false));
  // Where another pattern reads a commit's prefix, the tree is not told.
  const auto open = [&](const Set& s) {
    return s.read.size() > 1 &&
           std::ranges::any_of(s.items, [&](const Item& it) {
             const std::vector<Sym>& rhs = prods[it.k].rhs;
             return it.dot < rhs.size() &&
                    rhs[it.dot].kind == Sym::Kind::stop &&
                    s.reads(rhs[it.dot].tok);
           });
  };
  if (!tree || !v.accepted || std::ranges::any_of(sets, open)) return v;

  // Every tree over a span, up to a few: more, or a cycle, is no answer.
  constexpr std::size_t kCap = 8;
  using Key = std::tuple<unsigned, unsigned, unsigned>;
  using Children = std::vector<std::string>;
  using Vals = std::set<Children>;
  std::map<Key, std::vector<unsigned>> done;
  const auto n = static_cast<unsigned>(sets.size() - 1);
  for (unsigned j = 0; j <= n; ++j)
    for (const Item& it : sets[j].items)
      if (it.dot == prods[it.k].rhs.size())
        done[{prods[it.k].lhs, it.from, j}].push_back(it.k);
  std::map<Key, Vals> memo;
  std::set<Key> busy;
  bool over = false;
  std::function<Vals(unsigned, unsigned, unsigned, unsigned)> run;
  const std::function<Vals(unsigned, unsigned, unsigned)> span =
      [&](unsigned a, unsigned i, unsigned j) -> Vals {
    const Key key{a, i, j};
    if (const auto m = memo.find(key); m != memo.end()) return m->second;
    if (busy.contains(key)) {
      over = true;
      return {};
    }
    busy.insert(key);
    Vals out;
    if (const auto at = done.find(key); at != done.end())
      for (const unsigned k : at->second)
        for (const Children& children : run(k, 0, i, j)) {
          out.insert(children);
          if (out.size() > kCap) {
            over = true;
            break;
          }
        }
    if (!node[a].empty()) {
      Vals named;
      for (const Children& children : out) {
        std::string s = node[a] + "{";
        for (std::size_t q = 0; q < children.size(); ++q)
          s += "children" + std::to_string(q) + "=" + children[q] + " ";
        named.insert(Children{s + "}"});
      }
      out = std::move(named);
    }
    busy.erase(key);
    memo[key] = out;
    return out;
  };
  run = [&](unsigned k, unsigned dot, unsigned i, unsigned j) -> Vals {
    const Prod& p = prods[k];
    if (dot == p.rhs.size()) return i == j ? Vals{Children{}} : Vals{};
    const Sym& s = p.rhs[dot];
    if (s.kind == Sym::Kind::term)
      return i < j && sets[i].reads(s.tok) ? run(k, dot + 1, i + 1, j) : Vals{};
    if (s.kind != Sym::Kind::nt)
      return holds(s, p.tight, *_g, text, sets[i], true) ? run(k, dot + 1, i, j)
                                                         : Vals{};
    Vals out;
    for (unsigned m = i; m <= j; ++m) {
      if (!done.contains({s.nt, i, m})) continue;
      // A turn that leaves nothing to the rest is no cycle.
      const Vals rests = run(k, dot + 1, m, j);
      if (rests.empty()) continue;
      const Vals heads = span(s.nt, i, m);
      for (const Children& h : heads)
        for (const Children& rest : rests) {
          Children both = h;
          both.insert(both.end(), rest.begin(), rest.end());
          out.insert(std::move(both));
          if (out.size() > kCap) {
            over = true;
            return out;
          }
        }
    }
    return out;
  };
  const Vals trees = span(0, 0, n);
  if (!over && trees.size() == 1 && trees.begin()->size() == 1)
    v.tree = trees.begin()->front();
  return v;
}

}  // namespace cursiv
