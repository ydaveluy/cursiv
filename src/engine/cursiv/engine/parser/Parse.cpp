#include "cursiv/engine/parser/Parse.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <stdexcept>
#include <utility>

#include "cursiv/engine/parser/Repairer.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/engine/recovery/Repair.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/text/scalar_at.hpp"

namespace cursiv::engine {

NodeCount Machine::flush() {
  const NodeCount before = tape.records();
  for (const Hidden& x : pending) {
    auto begin = x.begin;
    // A replay can read trivia already written, including a prefix of a longer
    // token.
    if (begin != x.end) {
      if (x.end <= triviaEnd) continue;
      begin = std::max(begin, triviaEnd);
      triviaEnd = x.end;
    }
    before_leaf(begin);
    if (x.entry == kSkippedElement) [[unlikely]]
      tape.repairedLeaf(begin, x.end, x.entry);
    else
      tape.hidden(begin, x.end, x.entry);
  }
  pending.clear();
  keptPending = 0;
  const NodeCount after = tape.records();
  if (after != before)
    for (Frame* f = top; f != frames && f[-1].open == before; --f)
      f[-1].open = after;
  return after;
}

void Machine::place_records() {
  if (!disordered) return;
  const auto n = tape.records();
  unsigned work = 0;
  const auto watch = [&] {
    if ((++work & 4095u) == 0) throwIfCancelled(stop);
  };
  // Empty leaves stand between the preceding and following source bytes.
  auto next = static_cast<TextOffset>(end - src);
  for (NodeCount i = n; i-- > 0;) {
    watch();
    auto& node = tape.at(i);
    if (node.subtreeSize != 1) continue;
    if (node.begin == node.end)
      node.begin = node.end = std::min(node.begin, next);
    next = node.begin;
  }
  TextOffset previous = 0;
  for (NodeCount i = 0; i < n; ++i) {
    watch();
    auto& node = tape.at(i);
    if (node.subtreeSize > 1) {
      node.begin = tape.at(i + 1 - node.subtreeSize).begin;
      node.end = tape.at(i - 1).end;
    } else if (node.begin == node.end && node.begin < previous) {
      node.begin = node.end = previous;
    }
    previous = node.end;
  }
}

void Machine::accept() {
  root = tape.records() - 1;
  settle();
  place_records();
  const auto skipped = [&](NodeCount id) {
    return tape.at(id).element() == kSkippedElement;
  };
  const auto apart = [&](NodeCount id) {
    return tape.at(id).isHidden() || skipped(id);
  };
  CstNode whole = tape.at(root);
  // A root that is one token, read or invented, stays that leaf.
  const bool token = whole.subtreeSize == 1 &&
                     (whole.begin != whole.end || whole.isRecovered());
  // Adopt skipped text on either side, including the trivia between it and the
  // root.
  const NodeCount start = root + 1 - whole.subtreeSize;
  NodeCount first = start;
  for (NodeCount id = first; id != 0 && apart(id - 1); --id)
    if (skipped(id - 1)) first = id - 1;
  NodeCount last = root;
  for (NodeCount id = root + 1; id != tape.records(); ++id)
    if (skipped(id)) last = id;
  if (last != root) whole.end = tape.at(last).end;
  if (token && (first != root || last != root)) {
    // Preserve the token as a child of an actionless wrapper.
    tape.leaf(0, 0, kNoElement);
    for (NodeCount id = tape.records() - 1; id != last + 1; --id)
      tape.at(id) = tape.at(id - 1);
    whole.setElement(kNoElement);
    ++last;
  } else {
    if (first == start && last == root) {
      if (whole.subtreeSize != 1 || whole.begin != whole.end) return;
      first = last = tape.records() - 1;
      whole.begin = whole.end = static_cast<TextOffset>(end - src);
    }
    for (NodeCount id = root; id != last; ++id) tape.at(id) = tape.at(id + 1);
  }
  whole.subtreeSize = last - first + 1;
  if (first != last) whole.begin = tape.at(first).begin;
  tape.at(last) = whole;
  root = last;
}

void Machine::grow() {
  const std::size_t used = static_cast<std::size_t>(top - frames);
  const std::size_t room = used * 2;
  if (room > (std::size_t{1} << 28))
    throw std::length_error("cursiv: the parse stack is too deep");
  std::unique_ptr<Frame[]> wider(new Frame[room]);
  std::memcpy(wider.get(), frames, used * sizeof(Frame));
  wide = std::move(wider);
  frames = wide.get();
  top = frames + used;
  limit = frames + room;
}

void Machine::copy_pending(std::vector<Hidden>& into,
                           const std::vector<Hidden>& from) {
  const auto kept =
      std::min<std::size_t>({keptPending, into.size(), from.size()});
  into.resize(kept);
  into.insert(into.end(), from.begin() + kept, from.end());
  keptPending = static_cast<NodeCount>(from.size());
}

std::size_t Machine::kept(NodeCount records) const {
  // Only frames below the one spanning the first changed record survive.
  const Frame* stand = top;
  while (stand != frames && stand[-1].open >= records) --stand;
  return stand != frames ? stand - frames - 1 : 0;
}

void Machine::checkpoint(Checkpoint& made) {
  const auto kept = std::min(this->kept(made.records), made.frames.size());
  const NodeCount from =
      kept != made.frames.size() ? made.frames[kept].open : made.records;
  while (!made.words.empty() && made.words.back().first >= from)
    made.words.pop_back();
  made.frames.resize(kept);
  made.frames.insert(made.frames.end(), frames + kept, top);
  for (const Frame* f = frames + kept; f != top; ++f) lone_word(f, made.words);
  copy_pending(made.pending, pending);
  made.plan.assign(plan.begin() + planned, plan.end());
  made.records = tape.records();
  made.at = static_cast<TextOffset>(at - src);
  made.triviaEnd = triviaEnd;
  made.tok = tok;
  made.resume = resume;
  made.indented = indented;
}

void Machine::rewind(const Checkpoint& to) {
  std::ranges::copy(to.frames, frames);
  top = frames + to.frames.size();
  tape.truncate(to.records);
  for (const auto& [id, word] : to.words) tape.at(id).setEngine(word);
  copy_pending(pending, to.pending);
  plan = to.plan;
  planned = 0;
  at = src + to.at;
  triviaEnd = to.triviaEnd;
  tok = to.tok;
  resume = to.resume;
  indented = to.indented;
}

void Machine::stood(std::vector<std::uint32_t>& stands, std::size_t kept,
                    TextOffset fault) const {
  for (const Frame* f = frames + kept; f != top; ++f) {
    const NodeCount id = records_of(f);
    stands.push_back(f->state);
    stands.push_back(id == f->open ? kNoRecord
                     : id - tape.at(id - 1).subtreeSize == f->open
                         ? tape.at(id - 1).engine()
                         : kRecords);
  }
  const auto words = std::bit_cast<std::array<std::uint32_t, 6>>(
      Stood{static_cast<std::uint32_t>(kept),
            static_cast<std::uint32_t>(top - frames - kept),
            static_cast<TextOffset>(at - src), fault, indented});
  stands.insert(stands.end(), words.begin(), words.end());
}

void Machine::stood_in(std::vector<std::uint32_t>& stands) const {
  for (const Level& l : levels.opened)
    stands.insert(stands.end(), {l.begin, l.length, l.outer, l.muted});
  for (const Levels::Bracket& b : levels.brackets) stands.push_back(b.outer);
  stands.push_back(static_cast<std::uint32_t>(levels.opened.size()));
  stands.push_back(static_cast<std::uint32_t>(levels.brackets.size()));
}

bool Machine::stand(std::span<const std::uint32_t> stands, TextOffset to,
                    TextOffset forced) {
  if (stands.empty()) return false;
  const auto taken = [&](std::size_t words) {
    const auto last = stands.last(words);
    stands = stands.first(stands.size() - words);
    return last;
  };
  const auto counts = taken(2);
  const auto brackets = taken(counts[1]), opened = taken(4 * counts[0]);
  Stood last;
  const auto read = [&] {
    std::array<std::uint32_t, 6> words;
    std::ranges::copy(taken(words.size()), words.begin());
    last = std::bit_cast<Stood>(words);
  };
  for (read(); last.at > to || last.fault >= forced; read()) {
    taken(2 * last.size);
    if (stands.empty()) return false;
  }
  at = src + last.at;
  indented = last.indented;
  for (std::size_t k = 0; k != opened.size(); k += 4)
    levels.opened.push_back(
        {opened[k], opened[k + 1], opened[k + 2], opened[k + 3] != 0});
  for (const std::uint32_t outer : brackets)
    levels.brackets.push_back({outer, {}});
  std::size_t missing = last.kept + last.size;
  while (static_cast<std::size_t>(limit - frames) <= missing) {
    top = limit;
    grow();
  }
  top = frames + missing;
  // The frames a stand kept are those of the stand before it.
  for (;;) {
    const auto stack = taken(2 * last.size);
    for (std::size_t i = last.kept; i < missing; ++i)
      frames[i] = {stack[2 * (i - last.kept)], stack[2 * (i - last.kept) + 1]};
    missing = std::min<std::size_t>(missing, last.kept);
    if (missing == 0) break;
    read();
  }
  // Each has the records that the reductions to come take.
  for (Frame* f = frames; f != top; ++f) {
    const auto word = std::exchange(f->open, tape.records());
    if (word == kNoRecord) continue;
    tape.leaf(0, 0, kNoElement);
    if (word == kRecords)
      tape.leaf(0, 0, kNoElement);
    else
      tape.at(f->open).setEngine(word);
  }
  resume = 2 * under();
  return true;
}

std::size_t Tables::wide_word_width(const char* p, const char* limit) const {
  std::size_t length = 0;
  const char32_t scalar =
      scalarAt(p, static_cast<std::size_t>(limit - p), length);
  if (scalar == kNoScalar) return wordBytes[0xFF] != 0;
  return unicode::within(wordRanges, wordRangeCount, scalar) ? length : 0;
}

void Machine::indent(Indented& at, Token tok, bool muted) {
  TextOffset begin = tok.begin();
  TextOffset length = static_cast<TextOffset>(tok.end - src) - begin;
  if (length == 0 && at.level != 0) {
    const auto& outer = levels[at.level];
    begin = outer.begin;
    length = outer.length;
  }
  const Level opening{begin, length, at.level, muted};
  const auto key = opening.key();
  for (const Levels* known = levels.base ? levels.base : &levels;;
       known = &levels) {
    const auto ordered = std::span(known->opened).first(known->ordered);
    const bool follows = ordered.empty() || ordered.back().key() < key;
    if (!follows) {
      const auto it = std::ranges::lower_bound(ordered, key, {}, &Level::key);
      if (it->key() == key) {
        at.level = static_cast<std::uint32_t>(known->inherited() +
                                              (it - ordered.begin()) + 1);
        return;
      }
    }
    if (known == &levels) {
      const auto made = static_cast<std::uint32_t>(levels.inherited() +
                                                   levels.opened.size() + 1);
      if (follows && levels.ordered == levels.opened.size()) {
        levels.opened.push_back(opening);
        ++levels.ordered;
      } else {
        const auto [it, fresh] = levels.rest.try_emplace(key, made);
        if (!fresh) {
          at.level = it->second;
          return;
        }
        try {
          levels.opened.push_back(opening);
        } catch (...) {
          levels.rest.erase(it);
          throw;
        }
      }
      at.level = made;
      return;
    }
    if (const auto it = known->rest.find(key); it != known->rest.end()) {
      at.level = it->second;
      return;
    }
  }
}

std::uint32_t Machine::Levels::opening(std::uint32_t bracket, bool mutes) {
  const std::size_t b = bracket >> 1, n = base ? base->brackets.size() : 0;
  if (n == 0 && brackets.empty()) brackets.emplace_back();
  if (b < n && base->brackets[b].inner[mutes] != 0)
    return base->brackets[b].inner[mutes];
  auto* inherited =
      b < n ? &innerOfBase[std::uint64_t{bracket} << 1 | mutes] : nullptr;
  const auto slot = [&]() -> std::uint32_t& {
    return inherited ? *inherited : brackets[b - n].inner[mutes];
  };
  if (const auto known = slot()) return known;
  const auto made =
      static_cast<std::uint32_t>((n + brackets.size()) << 1 | mutes);
  brackets.push_back({bracket, {}});
  return slot() = made;
}

Token Machine::line_in_trivia(const char* p, Token tok, std::uint32_t state,
                              Indented at) {
  const char* const next = src + tok.begin();
  // A line end that is the token in hand is read already.
  if (next != end && is_line_end(*next)) return tok;
  if (!line_between(p, next, at)) return tok;
  const std::uint16_t mode = t.stateMode[state];
  std::uint32_t tried = 0;
  for (const char* q = p; q < next;) {
    const Token x = walk(q, mode, 1, q);
    if (x.end <= q) break;
    if (t.inSet(t.newlineIn, x.terminal())) {
      const char* from = q;
      while (const char* br = line_between(from, x.end, at)) {
        const bool cr = *br == '\r';
        from = br + 1;
        const bool lf = !cr || (from < x.end && *from == '\n');
        if (cr && lf) ++from;
        const auto form = 1u << (unsigned(cr) + 2 * unsigned(lf));
        if (tried & form) continue;
        tried |= form;
        const auto bytes = (cr ? Token::kCR : 0) | (lf ? Token::kLF : 0);
        const Token line = line_at(next, mode, bytes);
        if (line.end == next && line.terminal() < t.terminalCount &&
            t.inSet(t.lines, line.terminal()) &&
            t.inSet(t.followOf[state], line.terminal())) {
          auto carried = token(tok.begin(), next, line.terminal());
          carried.head |= bytes;
          return carried;
        }
      }
    }
    q = x.end;
  }
  return tok;
}

Token Machine::next_token(const char* p, std::uint16_t mode, Indented at,
                          TextOffset to) {
  Token tok = t.modes[mode].read(*this, p, mode);
  while (at.muted() && tok.begin() < to && is_line_end(src[tok.begin()]))
    tok = t.modes[mode].read(*this, std::max(tok.end, src + tok.begin() + 1),
                             mode);
  return tok;
}

Token Machine::indentation(const char* p, Indented& at) {
  if (p != blankLine) {
    const char* run = p;
    const char* q = p;
    while (q != end) {
      const char* const edge = watched(q, end);
      // Most lines are indented by spaces, four at a time.
      while (edge - q >= 4 && std::memcmp(q, "    ", 4) == 0) q += 4;
      while (q != edge && indent_blank(*q)) {
        if (*q == '\f') run = q + 1;
        ++q;
      }
      if (q != edge) break;
    }
    lineBlanks = {run, static_cast<std::size_t>(q - run)};
    blankLine = p;
  }
  const auto blanks = lineBlanks;
  const char* q = blanks.data() + blanks.size();
  if (observe_end(q == end) ? ended == kEndOfInput : is_line_end(*q))
    return Token{nullptr, 0};
  const auto spelled = [&](std::uint32_t l) {
    return l == 0 ? std::string_view{}
                  : std::string_view(src + levels[l].begin, levels[l].length);
  };
  const auto from = static_cast<TextOffset>(blanks.data() - src);
  const auto line = std::uint64_t{from} << 32 | blanks.size();
  const auto closing =
      t.dedentTerminal
          ? token(static_cast<TextOffset>(p - src), p, t.dedentTerminal)
          : Token{nullptr, 0};
  for (;;) {
    if (at.level && levels.closes(at.level, line) && !levels[at.level].muted)
      return closing;
    const std::string_view top = spelled(at.level);
    if (blanks == top) return Token{nullptr, 0};
    if (blanks.size() > top.size() && blanks.starts_with(top))
      return t.indentTerminal != 0 && blanks.data() < cut
                 ? token(from, q, t.indentTerminal)
                 : Token{nullptr, 0};
    if (at.level == 0 || !levels[at.level].muted) break;
    at.level = levels[at.level].outer;
  }
  for (auto l = at.level; l;) {
    const auto outer = levels[l].outer;
    if (spelled(outer) == blanks || levels.closes(l, line)) {
      for (auto k = at.level; k != outer; k = levels[k].outer)
        levels.close(k, line);
      return closing;
    }
    l = outer;
  }
  Token fault = token(from, q, t.terminalCount);
  if (!spelled(at.level).starts_with(blanks)) fault.head |= kMixedIndent;
  return fault;
}

bool Machine::walks_to_line(const char* p, std::uint16_t mode) {
  for (const char* q = p;;) {
    // The end of the text ends the line as its terminal does.
    if (observe_end(q == end)) return ended == kEndOfInput;
    const Token x = walk(q, mode, 1, q);
    if (x.end <= q || x.terminal() >= t.terminalCount) return false;
    if (t.terminalTrivia[x.terminal()] == Trivia::none)
      return t.inSet(t.lines, x.terminal());
    q = x.end;
  }
}

bool Machine::gap_reads(std::uint32_t monitor, const char* from, const char* to,
                        bool whole) const {
  // One pass: the monitor of a part reads on from wherever a part begins, and
  // a part may end before the gap's last byte; the whole ends with the gap's
  // last character, as at the end of input.
  const TextMonitor& m = t.monitors[monitor];
  std::uint32_t state = 1;
  while (from != to) {
    const char* const edge = watched(from, to);
    for (; from != edge; ++from) {
      if (!whole && (m.flags[state] & 1) != 0) return true;
      state = m.next[state * m.classes + m.byteClass[byte_at(from)]];
      if (state == 0) return false;
    }
  }
  return (m.flags[state] & (whole ? 4 : 2)) != 0;
}

std::uint32_t Machine::ending(Token tok) {
  if (endingEnd == tok.end && endingBegin == tok.begin()) return endingState;
  std::uint32_t state = 1;
  const char* p = src + tok.begin();
  while (p != tok.end && state != 0) {
    const char* const edge = watched(p, tok.end);
    while (p != edge && state != 0) {
      state = t.transition(state, t.byteClass[byte_at(p++)]);
      if (const std::uint8_t run = t.lexRun[state]; run != 0)
        p = t.runScanners[run - 1u](t.runSets + (run - 1u) * 256u, p, edge);
    }
  }
  endingBegin = tok.begin();
  endingEnd = tok.end;
  return endingState = state;
}

std::uint8_t Machine::reads_as(Token tok, std::uint16_t terminal) {
  if (tok.end > end) return kUnread;
  const TerminalForm& form = t.forms[terminal];
  const char* const begin = src + tok.begin();
  const auto line = tok.head & (Token::kCR | Token::kLF);
  std::uint8_t best = kUnread;
  for (std::size_t branch = 0; !line && branch < form.matched.size();
       ++branch) {
    const std::uint16_t entry = form.matched[branch];
    if (entry == 0) continue;
    const char* const far = furthest(terminal, entry, begin);
    if (far == tok.end || (far != nullptr && far > tok.end &&
                           match(entry, begin, tok.end) != nullptr))
      best = std::min(best, rank(terminal, branch != 0));
  }
  if (!form.walked) return best;
  std::uint32_t state = line ? line_state(line) : ending(tok);
  const char* const last =
      tok.end + std::min<std::ptrdiff_t>(end - tok.end, form.late);
  for (const char* q = tok.end;; ++q) {
    if (q >= watchedTo) watch(q);
    const LexState& s = t.lexStates[state];
    if (!t.inSet(s.reach, terminal)) return best;
    const auto ends = t.endings(s.accept);
    for (auto a =
             std::ranges::lower_bound(ends, terminal, {}, &LexAccept::term);
         a != ends.end() && a->term == terminal; ++a)
      if (a->guard != LexTest::match && q - tok.end == a->back &&
          allows(a->guard, a->back, a->entry, q))
        best = std::min(best, rank(terminal, a->literal));
    if (q == last) return best;
    state = t.transition(state, t.byteClass[byte_at(q)]);
  }
}

bool Machine::reads_as_any(Token tok, const std::uint64_t* terminals) {
  const auto line = tok.head & (Token::kCR | Token::kLF);
  if (line == 0 && tok.end == src + tok.begin()) return false;
  // The automaton is where the token ends: the others it reads end there or on.
  const std::uint32_t state = line != 0 ? line_state(line) : ending(tok);
  const std::uint64_t* const onward = t.setOf(t.lexStates[state].reach);
  const std::uint64_t* const matched = terminals + t.followWords;
  for (std::uint32_t w = 0; w < t.followWords; ++w)
    for (auto left = (onward[w] & terminals[w]) | matched[w]; left != 0;
         left &= left - 1)
      if (takes(tok,
                static_cast<std::uint16_t>(w * 64 + std::countr_zero(left))))
        return true;
  return false;
}

Token Machine::read_slow(Token x, unsigned mode, bool keep, Reader lex) {
  do {
    const char* p = x.end;
    if (x.terminal() == kLexTrivia) {
      const auto terminal = static_cast<std::uint16_t>(x.head >> 16);
      if (keep && t.terminalTrivia[terminal] == Trivia::hidden)
        hide(static_cast<TextOffset>(x.head >> 32), p,
             t.terminalEntry[terminal]);
    } else if (x.terminal() == kLexStop) {
      watch(p);
      if (p >= mark) {
        p = std::min(p, end);
        return token(static_cast<TextOffset>(p - src), p, ended);
      }
    } else {
      // The bytes the reader dropped are walked up to their end, each token
      // once.
      const char* const dropped = p + (x.head >> 32);
      do {
        x = walk(p, mode, 1, p);
        const auto trivia = t.terminalTrivia[x.terminal()];
        if (trivia == Trivia::none) return x;
        if (keep && trivia == Trivia::hidden)
          hide(x.begin(), x.end, t.terminalEntry[x.terminal()]);
        p = x.end;
      } while (p < dropped);
    }
    x = lex(*this, p, mode);
  } while (x.terminal() >= kLexTrivia);
  return x;
}

void Machine::watch(const char* at) {
  throwIfCancelled(stop);
  watchedTo = watched(at, end);
  mark = std::min(watchedTo, cut);
  observe_end(at == end);
}

const char* Machine::run_on(std::uint32_t run, const char* p) {
  std::uint64_t place =
      stretch_place(kNoToken, run, static_cast<TextOffset>(p - src));
  auto it = stretches.upper_bound(place);
  if (it != stretches.begin() &&
      (std::prev(it)->first >> 32) == (place >> 32) &&
      std::prev(it)->second >= static_cast<TextOffset>(place))
    place = (--it)->first;
  for (;;) {
    if (p >= watchedTo) watch(p);
    const bool known =
        it != stretches.end() && (it->first >> 32) == (place >> 32);
    if (!known) it = stretches.end();
    const char* const next =
        known ? src + static_cast<TextOffset>(it->first) : end;
    if (known && next <= p) {
      p = std::max(p, std::min(end, src + it->second));
      it = it->first == place ? std::next(it) : stretches.erase(it);
      continue;
    }
    const char* const until = std::min(watchedTo, next);
    p = t.runScanners[run](t.runSets + run * 256u, p, until);
    if (p < until || observe_end(p == end)) {
      if (p - src - static_cast<TextOffset>(place) >= kQuietSpan)
        stretches.insert_or_assign(place, static_cast<TextOffset>(p - src));
      return p;
    }
  }
}

Token Machine::walk(const char* begin, std::uint32_t mode, std::uint32_t state,
                    const char* q, const char* last, std::uint16_t terminal) {
  Walked& kept = walked[mode % walked.size()];
  const bool ahead = lookahead != nullptr || conditions != nullptr;
  if (ahead && kept.at == begin && kept.mode == mode) {
    observe_end(kept.atCut);
    scanReach = std::max(scanReach, kept.reach);
    return kept.token;
  }
  const auto endsBefore = endReads;
  const auto reachBefore = ahead ? std::exchange(scanReach, 0) : 0;
  if (!last) {
    last = begin;
    terminal = t.terminalCount;
  }
  Held held{last, terminal, last, last, false, false};
  const LexBlocks win = t.modes[mode].win;
  const std::uint8_t* const onward = t.modes[mode].onward;
  const bool vain = failed(begin);
  for (const Matched& read : matchedHere) matchedOf[read.terminal] = {};
  matchedHere.clear();
  matchedFrom = begin;
  const char* entered = q;
  // Even a state with no continuation can accept the current prefix.
  bool more = lex_continues(onward, state);
  for (;;) {
    // A matched terminal can read on from the prefix the automaton recognized.
    const auto word = win.at(0, t.lexStates[state].accept);
    if (word < kWinNone) {
      // Nothing read past its end: it ends further than any end before it.
      held.offered = held.quietSince = q;
      if (!held.keyword || t.terminalTrivia[word] == Trivia::none) [[likely]] {
        held.terminal = word;
        held.last = q;
        held.named = held.literal = false;
      }
    } else if (word != kWinNone) {
      LexResolution r = reading(word, q);
      while (r.test == LexTest::match) {
        // A walk matches each branch once, wherever its lead ends.
        held.offered = held.quietSince = q;
        if (matchedOf.empty()) [[unlikely]]
          matchedOf.resize(t.terminalCount);
        auto& at =
            *std::ranges::find_if(matchedOf[r.token], [&](std::uint32_t i) {
              return i == 0 || matchedHere[i - 1].entry == r.entry;
            });
        if (at == 0) {
          matchedHere.push_back({r.token, r.entry, r.named, r.keyword,
                                 r.literal, match(r.entry, begin), begin});
          at = static_cast<std::uint32_t>(matchedHere.size());
        }
        if (Matched& read = matchedHere[at - 1]; read.end == nullptr)
          read.unclosed = q;
        r = reading(r.otherwise, q);
      }
      offer(held, r, q);
    }
    if (!more) break;
    if (q - held.quietSince >= kQuietSpan) [[unlikely]] {
      trail.push_back({state, static_cast<TextOffset>(entered - src),
                       static_cast<TextOffset>(q - src)});
      held.quietSince = q;
    }
    if (q >= watchedTo) {
      watch(q);
      if (q == end) break;
    }
    state = t.transition(state, t.byteClass[byte_at(q)]);
    if (state == 0) break;
    ++q;
    entered = q;
    // An earlier walk went on from here and found nothing.
    if (vain) [[unlikely]] {
      const auto offset = static_cast<TextOffset>(q - src);
      const std::uint64_t place = stretch_place(mode, state, offset);
      if (auto it = stretches.upper_bound(place);
          it != stretches.begin() && (--it)->first >> 32 == place >> 32 &&
          offset <= it->second) {
        observe_end(ended != kEndOfInput);
        break;
      }
    }
    more = lex_continues(onward, state);
    if (!more) continue;
    if (const std::uint8_t run = t.lexRun[state]; run != 0) {
      // A short run is read here, a long one by its scanner.
      const std::uint8_t* const in = t.runSets + (run - 1u) * 256u;
      const char* const near = end - q > kShortRun ? q + kShortRun : end;
      while (q != near && in[byte_at(q)] != 0) ++q;
      if (q == near && q != end) q = run_on(run - 1u, q);
    }
  }
  // The stretches after the last end offered gave nothing.
  if (!trail.empty()) [[unlikely]] {
    const auto from = static_cast<TextOffset>(held.offered - src);
    for (const Quiet& stretch : trail)
      if (stretch.lo > from) {
        stretches.try_emplace(stretch_place(mode, stretch.state, stretch.lo),
                              stretch.hi);
        failedTo = std::max(failedTo, stretch.hi);
      }
    trail.clear();
  }
  // Only complete matches compete by length and rank. If none succeeded,
  // the longest failed prefix supplies the span for recovery.
  if (!matchedHere.empty()) {
    const std::uint16_t walked = held.terminal;
    const char* const walkedEnd = held.last;
    const bool walkedLiteral = held.literal;
    const char* unclosed = begin;
    for (const Matched& read : matchedHere) {
      if (held.keyword && t.terminalTrivia[read.terminal] != Trivia::none)
        continue;
      if (read.end == nullptr) {
        unclosed = std::max(unclosed, read.unclosed);
        continue;
      }
      if (read.end == begin ||
          (read.terminal == walked && read.end == walkedEnd &&
           read.literal == walkedLiteral))
        continue;
      offer(held,
            {.token = read.terminal,
             .keyword = read.keyword,
             .named = read.named,
             .literal = read.literal},
            read.end);
    }
    if (held.terminal == t.terminalCount)
      held.last = std::max(held.last, unclosed);
  }
  Token result =
      token(static_cast<TextOffset>(begin - src), held.last, held.terminal);
  if (held.literal) result.head |= kLiteralBranch;
  if (ahead) {
    kept = {begin, result, scanReach, static_cast<std::uint16_t>(mode),
            endReads != endsBefore};
    scanReach = std::max(reachBefore, scanReach);
  }
  return result;
}

// Sample the record density and leave room for rules that outnumber bytes.
void reserve_for(CstRun& tape, std::size_t bytes) {
  tape.reserveRecords(std::min<std::size_t>(bytes / 2 + 64, 8192),
                      bytes + 1024);
}

bool parse(const Language& language, std::string_view text, Cst& cst,
           const CancellationToken& cancelToken) try {
  throwIfCancelled(cancelToken);
  cst.reset(text);
  text = cst.text();
  CstBuilder builder(cst);
  reserve_for(builder.stream(), text.size());
  CstRun::Watch watch(builder.stream(), cancelToken);
  Repairer machine(language.tables, text, builder.stream(), cancelToken);
  const bool accepted = run(machine, true) == Exit::accepted ||
                        repair(machine, builder, language);
  if (!accepted) machine.place_records();
  builder.finish(accepted ? machine.root : kNoNode, accepted);
  return accepted;
} catch (...) {
  cst.reset({});
  throw;
}

}  // namespace cursiv::engine
