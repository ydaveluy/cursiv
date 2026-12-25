// The steps of a language's states over its tables. What a state does with
// a token is a cell of its row, and where a reduction leads a cell of its
// gotos; the lexers and the tests are the language's own code.
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <type_traits>

#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Repairer.hpp"

// The steps hand the token on by value: no address of theirs outlives a
// tail call, which GCC cannot tell unoptimised.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-musttail-local-addr"
#endif

namespace cursiv::engine {

// The steps over the tables of language `L`.
template <class L>
struct Drive {
  // The cell the row at `base` acts on `terminal` with, and row `row`: a row
  // names a block of cells for each `kRowBlock` terminals, unless whole.
  CURSIV_ALWAYS_INLINE static std::uint32_t cell_at(std::uint32_t base,
                                                    std::uint16_t terminal) {
    if constexpr (L::wholeRows) return L::blocks[base + terminal];
    const std::uint32_t block = L::blockOf[base + terminal / kRowBlock];
    return L::blocks[block * kRowBlock + terminal % kRowBlock];
  }
  CURSIV_ALWAYS_INLINE static std::uint32_t cell(std::uint32_t row,
                                                 std::uint16_t terminal) {
    return cell_at(L::rows[row], terminal);
  }
  // The step of cell `at`. A machine that steps has one for all the cells from
  // `L::lone` on.
  template <class M>
  CURSIV_ALWAYS_INLINE static State<M>* step(std::uint32_t at) {
    if constexpr (M::kSteps && L::lone != L::cellCount)
      at = std::min(at, L::lone);
    return L::template steps<M>.of[L::entries + at];
  }
  template <class M, std::size_t Count>
  struct Steps {
    State<M>* of[Count];
  };
  // `lone`, the steps up to cell `L::lone`, then those of the other cells:
  // `Shared` lists each and the number that ends its cells.
  template <class M, auto... Shared, std::size_t Count>
  static constexpr auto all_steps(const Steps<M, Count>& lone) {
    if constexpr (sizeof...(Shared) == 0) {
      return lone;
    } else if constexpr (M::kSteps) {
      Steps<M, Count + 1> all{};
      *std::ranges::copy(lone.of, all.of).out = &by_number<M, Shared...>;
      return all;
    } else {
      Steps<M, L::entries + L::cellCount> all{};
      std::ranges::copy(lone.of, all.of);
      fill<M, Shared...>(all.of + L::entries, L::lone);
      return all;
    }
  }
  template <class M, auto Step, std::uint32_t End, auto... Rest>
  static constexpr void fill(State<M>** steps, std::uint32_t at) {
    std::fill(steps + at, steps + End, Step);
    if constexpr (sizeof...(Rest) != 0) fill<M, Rest...>(steps, End);
  }
  // The step of a cell that shares it: `Step` below the number `End`, else one
  // of the `Rest`.
  template <class M, auto Step, std::uint32_t End, auto... Rest>
  CURSIV_PRESERVE_NONE static Exit by_number(M& m, const char* p, NodeCount at,
                                             const char* tokenEnd,
                                             std::uint64_t tokenHead) {
    if constexpr (sizeof...(Rest) == 0) {
      CURSIV_MUSTTAIL return Step(m, p, at, tokenEnd, tokenHead);
    } else {
      if (at < End) CURSIV_MUSTTAIL return Step(m, p, at, tokenEnd, tokenHead);
      CURSIV_MUSTTAIL return by_number<M, Rest...>(m, p, at, tokenEnd,
                                                   tokenHead);
    }
  }
  // A mode that reads nothing at the first byte leaves a nonempty held token
  // intact.
  CURSIV_NOINLINE static bool condition(Machine& m, std::uint32_t state,
                                        const char* p, Token tok,
                                        Indented indent) {
    const std::uint32_t next = cell(state, tok.terminal());
    if (next <= L::lastAccept) {
      const auto mode = m.t.stateMode[state];
      const char* const begin = m.src + tok.begin();
      if (mode == kNoToken || (begin < tok.end && begin < m.mark &&
                               !L::starts(mode, byte_at(begin)))) {
        throwIfCancelled(m.stop);
        m.observed(tok);
        return next != 0;
      }
    }
    return m.reads(state, p, tok, indent);
  }
  // `tok` where the text before it reads as the gap of cell `at`; else the
  // first token the gap reads there, text no terminal reads where it has no
  // trivia. A line end that a bracket mutes is a blank.
  template <class M>
  CURSIV_ALWAYS_INLINE static Token gapped(M& m, const char* p,
                                           std::uint32_t at, Token tok) {
    Machine& x = m.lexing();
    const std::uint16_t gap = L::cells[at].extra();
    if constexpr (L::mutedLines) p = m.at;
    if (gap == kAnyGap || p == x.src + tok.begin()) return tok;
    if (gap == kNoGap)
      return token(static_cast<TextOffset>(p - x.src), p, x.t.terminalCount);
    if (Memo* const memo = memo_of(m)) memo->lose();
    const Token read = L::mutedLines
                           ? x.next_token(p, gap, m.indented, tok.begin())
                           : x.t.modes[gap].read(x, p, gap);
    return read.begin() == tok.begin() ? tok : read;
  }

  // The end of the text accepted where an end test settled the text before
  // it, or that text reads as the cell's gap. Elsewhere what the gap reads
  // first is refused, for a repair to drop as a lexer's fault.
  template <class M>
  CURSIV_COLD CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit accepted(
      M& m, const char* p, NodeCount at, const char* tokenEnd,
      std::uint64_t tokenHead) {
    if ((tokenHead & kTold) == 0)
      if (const Token read = gapped(m, p, at, {tokenEnd, tokenHead});
          read.head != tokenHead)
        CURSIV_MUSTTAIL return refuse<M>(m, p, at, read.end, read.head);
    m.accept();
    return Exit::accepted;
  }
  // A condition read whole, accepted with no token read.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit accepted_whole(M& m, const char*, NodeCount,
                                                  const char*, std::uint64_t) {
    m.accept();
    return Exit::accepted;
  }
  // Resume at p, or at the end of the last shift when p crossed a muted
  // newline.
  template <class M>
  CURSIV_COLD CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit refuse(
      M& m, const char* p, NodeCount, const char* tokenEnd,
      std::uint64_t tokenHead) {
    if constexpr (!L::mutedLines) m.at = p;
    return refused(m, {tokenEnd, tokenHead});
  }
  // Room made for a step's writes, the hidden trivia written first with
  // `Flush`; then the step is taken again.
  template <class M, bool Flush, auto Step>
  CURSIV_COLD CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit room_then(
      M& m, const char* p, NodeCount at, const char* tokenEnd,
      std::uint64_t tokenHead) {
    if constexpr (Flush) m.settle();
    m.make_room();
    CURSIV_MUSTTAIL return Step(m, p, at, tokenEnd, tokenHead);
  }

  // What keeps the exploration machine `m` takes part in, if any does.
  template <class M>
  CURSIV_ALWAYS_INLINE static Memo* memo_of(M& m) {
    if constexpr (std::is_same_v<M, Explorer> && L::splits)
      return m.stacks.memo;
    else
      return nullptr;
  }
  // The answer of `Asks` for the token in hand, which an exploration that is
  // kept is told.
  template <auto Asks, class M>
  CURSIV_ALWAYS_INLINE static bool ask(M& m, const char* p, Token tok,
                                       std::uint32_t operand = 0) {
    const bool told = Asks(m, p, tok, operand);
    if constexpr (std::is_same_v<M, Explorer> && L::splits)
      if (Memo* const memo = memo_of(m)) memo->asked(Asks, operand, tok, told);
    return told;
  }

  // The token at `p` as `mode` reads it: by the reader that keeps what it
  // reads over the machine, by the mode's own over one that steps.
  template <class M>
  CURSIV_ALWAYS_INLINE static Token lexed(M& m, const char* p,
                                          std::uint16_t mode) {
    if constexpr (M::kSteps) {
      Machine& x = m.lexing();
      const Token tok = x.t.modes[mode].read(x, p, mode);
      if (Memo* const memo = memo_of(m)) memo->lexed(x, p, mode, tok);
      return tok;
    } else {
      return L::keep(m.lexing(), p, mode);
    }
  }

  // Finish the token of state `state` and apply its row.
  template <class M>
  CURSIV_COLD CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit read_slow(
      M& m, const char* p, NodeCount state, const char* tokenEnd,
      std::uint64_t tokenHead) {
    const Token tok = m.read_slow({tokenEnd, tokenHead}, m.t.stateMode[state],
                                  true, L::template lexMode<>);
    const std::uint32_t next = cell(state, tok.terminal());
    CURSIV_MUSTTAIL return step<M>(next)(m, p, next, tok.end, tok.head);
  }

  // A step as the language writes it, with all it knows of its state: the
  // machine takes it so, a machine that steps the one for its form alone.
  template <class M, bool Indents, std::uint32_t... Written>
  static constexpr State<M>* read_step() {
    if constexpr (M::kSteps)
      return &read<M, Indents>;
    else
      return &read<M, Indents, Written...>;
  }
  template <class M, bool Gapped, Nesting Nest, std::uint32_t... Written>
  static constexpr State<M>* shift_step() {
    if constexpr (M::kSteps)
      return &shift<M, Gapped, Nest>;
    else
      return &shift<M, Gapped, Nest, Written...>;
  }
  template <class M, bool Held, unsigned Form, unsigned Shapes, auto Holds,
            std::uint32_t R>
  static constexpr State<M>* reduce_step() {
    if constexpr (std::is_same_v<M, Explorer>)
      return &reduce<M, Held,
                     Form & ~unsigned{kStays | kMayStay | kTakes | kMayReread |
                                      kThenReduces},
                     0, Holds>;
    else if constexpr (M::kSteps)
      return &reduce<M, Held, Form & ~unsigned{kStays | kMayStay | kMayReread},
                     Shapes, Holds>;
    else
      return &reduce<M, Held, Form, Shapes, Holds, R>;
  }

  // State `state`, on top, entered with no token acts on the token its mode
  // reads, or on a change of indentation. Instantiated per `Mode`, per `Base`
  // of a state's row, and for a row of few its `Cells`.
  template <class M, bool Indents, std::uint32_t Mode = kNoStack,
            std::uint32_t Base = kNoStack, std::uint32_t... Cells>
  CURSIV_PRESERVE_NONE static Exit read(M& m, const char* p, NodeCount state,
                                        const char* tokenEnd,
                                        std::uint64_t tokenHead) {
    if constexpr (std::is_same_v<M, Explorer>)
      if (m.reader == kNoStack) m.reader = m.node;
    // The token is read into the registers it is handed on in.
    Token tok{tokenEnd, tokenHead};
    bool indented = false;
    if constexpr (Indents) {
      if (m.indented.bracket == 0 && m.lexing().line_start(p)) [[unlikely]] {
        const Token made = m.lexing().indentation(p, m.indented);
        indented = made.end != nullptr && !m.lexing().first_ends_line(
                                              p, m.lexing().t.stateMode[state]);
        if (indented) tok = made;
      }
    }
    if constexpr (!M::kSteps && !Indents && !L::linesIn && Mode != kNoStack) {
      tok = L::template lexMode<Mode>(m, p, Mode);
      if (tok.terminal() >= kLexTrivia) [[unlikely]]
        CURSIV_MUSTTAIL return read_slow<M>(m, p, state, tok.end, tok.head);
    } else if (!indented) {
      tok = lexed(m, p,
                  Mode == kNoStack ? m.lexing().t.stateMode[state]
                                   : static_cast<std::uint16_t>(Mode));
    }
    if constexpr (L::linesIn) {
      if (!indented && !m.indented.muted() && m.lexing().src + tok.begin() != p)
        tok = m.lexing().line_in_trivia(p, tok, state, m.indented);
    }
    if constexpr (sizeof...(Cells) != 0) {
      CURSIV_MUSTTAIL return among<M, Cells...>(m, p, 0, tok.end, tok.head);
    } else {
      const std::uint32_t next = Base == kNoStack
                                     ? cell(state, tok.terminal())
                                     : cell_at(Base, tok.terminal());
      CURSIV_MUSTTAIL return step<M>(next)(m, p, next, tok.end, tok.head);
    }
  }

  // A row acts on the token in hand: by the cell of its terminal among
  // `Cells`, each a terminal then its cell, else it is refused.
  template <class M, std::uint32_t Terminal = kNoToken, std::uint32_t At = 0,
            std::uint32_t... Cells>
  CURSIV_PRESERVE_NONE static Exit among(M& m, const char* p, NodeCount,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    if constexpr (Terminal == kNoToken) {
      CURSIV_MUSTTAIL return refuse<M>(m, p, 0, tokenEnd, tokenHead);
    } else {
      if (Token{tokenEnd, tokenHead}.terminal() == Terminal)
        CURSIV_MUSTTAIL return step<M>(At)(m, p, At, tokenEnd, tokenHead);
      CURSIV_MUSTTAIL return among<M, Cells...>(m, p, 0, tokenEnd, tokenHead);
    }
  }

  // The token in hand shifted as the cell's element into the cell's state,
  // which step `Enter` then enters. `Gapped` reads the cell's gap; `To` and
  // `Element` stand for the cell's. `kInPlace`: `Drops` frames go instead.
  template <class M, bool Gapped, Nesting Nest, std::uint32_t Enter = kNoStack,
            std::uint32_t To = kNoStack, std::uint32_t Element = kNoStack,
            std::uint32_t Drops = 0>
  CURSIV_PRESERVE_NONE static Exit shift(M& m, const char* p, NodeCount at,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    if constexpr (Gapped)
      if (const Token read = gapped(m, p, at, tok); read.head != tokenHead)
        CURSIV_MUSTTAIL return refuse<M>(m, p, at, read.end, read.head);
    if (!m.roomy(To != kInPlace, true) || (L::hides && !m.flushed()))
        [[unlikely]]
      CURSIV_MUSTTAIL return room_then<M, L::hides, &retake<M>>(
          m, p, at, tokenEnd, tokenHead);
    const std::uint32_t entry =
        Element == kNoStack ? L::cells[at].element() : Element;
    std::uint32_t state = To;
    if constexpr (To == kInPlace) {
      m.leaf(entry, tok);
      m.top -= Drops;
      state = m.under();
    } else {
      if constexpr (To == kNoStack) state = L::cells[at].value;
      m.shift(state, entry, tok);
    }
    // A muted newline advances the lexer alone. Its gap still begins after this
    // shift.
    if constexpr (L::mutedLines && !M::kSteps) m.at = tok.end;
    if constexpr (Nest == Nesting::indent) m.lexing().indent(m.indented, tok);
    if constexpr (Nest == Nesting::dedent) m.lexing().dedent(m.indented);
    if constexpr (Nest == Nesting::open || Nest == Nesting::block)
      m.lexing().open_bracket(m.indented, Nest == Nesting::open);
    if constexpr (Nest == Nesting::close) m.lexing().close_bracket(m.indented);
    if constexpr (M::kSteps)
      return m.shifted();
    else
      CURSIV_MUSTTAIL return L::template steps<M>.of[Enter](m, tok.end, state,
                                                            tok.end, tok.head);
  }

  // Cell `at` acts on the token in hand.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit retake(M& m, const char* p, NodeCount at,
                                          const char* tokenEnd,
                                          std::uint64_t tokenHead) {
    CURSIV_MUSTTAIL return step<M>(at)(m, p, at, tokenEnd, tokenHead);
  }

  // An action one test alone may refuse: `Next` where `Holds`, or else the
  // cell's gap, lets the token in hand through, else cell `Otherwise`.
  template <class M, auto Next, std::uint32_t Otherwise, auto Holds>
  CURSIV_PRESERVE_NONE static Exit guarded(M& m, const char* p, NodeCount at,
                                           const char* tokenEnd,
                                           std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    bool held = false;
    if constexpr (std::is_null_pointer_v<decltype(Holds)>)
      held = gapped(m, p, at, tok).head == tokenHead;
    else
      held = ask<&holds<M, Holds>>(m, p, tok);
    if (held) CURSIV_MUSTTAIL return Next(m, p, at, tokenEnd, tokenHead);
    CURSIV_MUSTTAIL return retake<M>(m, p, Otherwise, tokenEnd, tokenHead);
  }

  // A token the state has several actions for: the run stops, and goes on
  // from the arm chosen.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit split(M& m, const char* p, NodeCount at,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    if constexpr (!L::mutedLines) m.at = p;
    const ActionCell arms = L::cells[at];
    return split_on(m, {tokenEnd, tokenHead}, arms.value, arms.element(),
                    arms.extra());
  }

  // Whether the text of the token in hand, read again as cell `at` tells, is a
  // token the state acts on.
  template <class M>
  static bool reads_other(M& m, const char*, Token tok, std::uint32_t at) {
    Machine& x = m.lexing();
    const char* const begin = x.src + tok.begin();
    if (tok.end == begin) return false;
    const ActionCell c = L::cells[at];
    const Token read = x.t.modes[c.element()].read(x, begin, c.element());
    return read.begin() != tok.begin() || cell(c.value, read.terminal()) != 0;
  }

  // A token the stack may refuse after the one action the state has for it: the
  // run stops as at a split where its text may be read otherwise, else that
  // action goes on.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit doubt(M& m, const char* p, NodeCount at,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    const auto* const arms = L::arms + (L::cells[at].value - 2 * L::states);
    if (ask<&reads_other<M>>(m, p, {tokenEnd, tokenHead}, arms[1]))
      CURSIV_MUSTTAIL return split<M>(m, p, at, tokenEnd, tokenHead);
    CURSIV_MUSTTAIL return retake<M>(m, p, arms[0], tokenEnd, tokenHead);
  }

  // Where a bracket mutes line ends, the end of a line written in the text is
  // a blank: the state reads the next token.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit newline(M& m, const char* p, NodeCount at,
                                           const char* tokenEnd,
                                           std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    if (m.indented.muted() && tok.end != m.lexing().src + tok.begin())
        [[unlikely]] {
      const auto state = m.under();
      CURSIV_MUSTTAIL return L::template steps<M>.of[L::enters[state]](
          m, tok.end, state, tokenEnd, tokenHead);
    }
    const std::uint32_t next = L::cells[at].value;
    CURSIV_MUSTTAIL return retake<M>(m, p, next, tokenEnd, tokenHead);
  }

  // The end of the text closes the levels still open: the row the cell's
  // operands name acts on a dedent.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit dedent_at_end(M& m, const char* p,
                                                 NodeCount at,
                                                 const char* tokenEnd,
                                                 std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    std::uint32_t next = L::cells[at].value;
    if (m.indented.level != 0) {
      tok = token(tok.begin(), tok.end, L::dedent);
      next = cell(L::cells[at].operands, L::dedent);
    }
    CURSIV_MUSTTAIL return retake<M>(m, p, next, tok.end, tok.head);
  }

  // Whether the token in hand is one several terminals of the state read, as
  // check `at` tells it.
  template <class M>
  static bool ties(M& m, const char*, Token tok, std::uint32_t at) {
    const TieCheck& check = L::ties[at];
    switch (check.kind) {
      case TieCheck::row:
        return m.lexing().tied(tok, check.test);
      case TieCheck::alike:
        return (tok.head & kTold) == 0 &&
               m.lexing().reads_as(
                   tok, {m.lexing().t.tiedWords + check.test, check.n});
      case TieCheck::grouped:
        return tok.hasGroup();
      case TieCheck::ranked:
        return tok.hasGroup() && m.lexing().rank(tok) == check.test;
    }
    return false;
  }

  // A token several terminals of the state read: the run stops, and goes on
  // from an action of any.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit tie(M& m, const char* p, NodeCount at,
                                       const char* tokenEnd,
                                       std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    const TieCheck& check = L::ties[L::cells[at].operands];
    if (ask<&ties<M>>(m, p, tok, L::cells[at].operands)) {
      if constexpr (!L::mutedLines) m.at = p;
      return split_on(m, tok, check.first, check.count, check.rereads);
    }
    const std::uint32_t next = L::cells[at].value;
    CURSIV_MUSTTAIL return retake<M>(m, p, next, tokenEnd, tokenHead);
  }

  // The token in hand goes back to the text with the trivia before it: state
  // `state`, on top, reads from `p` again.
  template <class M>
  CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit give_back(
      M& m, const char* p, NodeCount state, const char* tokenEnd,
      std::uint64_t tokenHead) {
    m.forget(p);
    CURSIV_MUSTTAIL return L::template steps<M>.of[L::enters[state]](
        m, p, state, tokenEnd, tokenHead);
  }

  // A token another lexer read where this state reads a trivia's text: the
  // text is read again here. A token with no width is never read again.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit pass(M& m, const char* p, NodeCount at,
                                        const char* tokenEnd,
                                        std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    if (tok.end != m.lexing().src + tok.begin())
      CURSIV_MUSTTAIL return give_back<M>(m, p, m.under(), tokenEnd, tokenHead);
    CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
  }

  // Reads the text of the token in hand again in `mode` and lets row `row` act
  // on it. Past a trivia that reads the whole text, the state on top reads on
  // as its own.
  template <class M>
  CURSIV_ALWAYS_INLINE static std::uint32_t read_again(M& m, std::uint16_t mode,
                                                       std::uint32_t row,
                                                       Token& tok) {
    const auto refused = tok.begin();
    const char* const p = m.lexing().src + refused;
    m.forget(p);
    tok = lexed(m, p, mode);
    if (const auto begin = tok.begin(); begin != refused) {
      row = m.under();
      tok = lexed(m, m.lexing().src + begin, m.lexing().t.stateMode[row]);
    }
    return cell(row, tok.terminal());
  }

  // An arm that reads the token's text again: in the mode its first operand
  // names, for row `value`.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit reread(M& m, const char* p, NodeCount at,
                                          const char* tokenEnd,
                                          std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    if (tok.end == m.lexing().src + tok.begin())
      CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
    const std::uint32_t next =
        read_again(m, L::cells[at].element(), L::cells[at].value, tok);
    CURSIV_MUSTTAIL return retake<M>(m, p, next, tok.end, tok.head);
  }

  // Retry the row with the held terminal or the first matching fallback
  // in the cell's list. Skip the tests that selected this arm.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit retry_tie(M& m, const char* p, NodeCount at,
                                             const char* tokenEnd,
                                             std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    const ActionCell c = L::cells[at];
    auto terminal = tok.terminal();
    bool mixed = (tok.head & kLiteralBranch) != 0;
    if (c.operands != 0) {
      const std::uint16_t* const words = m.lexing().t.tiedWords + c.operands;
      const auto list = std::span{words, words[-1]};
      const auto pick = std::ranges::find_if(
          list, [&](auto t) { return ask<&takes_tied<M>>(m, p, tok, t); });
      if (pick == list.end())
        CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
      terminal = *pick;
      mixed = m.lexing().t.tied[terminal].mixed;
    }
    tok = m.lexing().as_tied(tok, terminal, mixed);
    std::uint32_t next = cell(c.value, terminal);
    while (next - L::lone < L::asks) next = L::cells[next].value;
    CURSIV_MUSTTAIL return retake<M>(m, p, next, tok.end, tok.head);
  }

  template <class M>
  static bool takes_tied(M& m, const char*, Token tok, std::uint32_t terminal) {
    return m.lexing().takes_tied(tok, static_cast<std::uint16_t>(terminal));
  }

  // An arm of tied terminals: the token read as the cell's terminal where
  // its text reads so, then cell `value` acts.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit tied_arm(M& m, const char* p, NodeCount at,
                                            const char* tokenEnd,
                                            std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    const ActionCell c = L::cells[at];
    if (!ask<&takes_tied<M>>(m, p, tok, c.operands))
      CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
    tok = m.lexing().as_tied(tok, c.element(),
                             m.lexing().t.tied[c.element()].mixed);
    CURSIV_MUSTTAIL return retake<M>(m, p, c.value, tok.end, tok.head);
  }

  // An arm of a terminal the fallback lexer left out: the text read again in
  // the terminal's own mode, then cell `value` acts.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit rival_arm(M& m, const char* p, NodeCount at,
                                             const char* tokenEnd,
                                             std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    const ActionCell c = L::cells[at];
    const std::uint16_t solo = m.lexing().t.tied[c.element()].solo;
    if (Memo* const memo = memo_of(m)) memo->lose();
    if (tok.head & (Token::kCR | Token::kLF))
      tok = m.lexing().solo_token(tok, solo);
    else
      tok = m.lexing().t.modes[solo].read(m.lexing(),
                                          m.lexing().src + tok.begin(), solo);
    if (tok.terminal() != c.element())
      CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
    CURSIV_MUSTTAIL return retake<M>(m, p, c.value, tok.end, tok.head);
  }

  // Where a reduction's tests refuse the token in hand, the state on top reads
  // its text again without the terminals it reads only for them. Else, or for
  // a token of no width, what the cell's gap reads first is refused.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit again(M& m, const char* p, NodeCount at,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    if (tok.end != m.lexing().src + tok.begin()) {
      const std::uint32_t state = m.under();
      const ReadAgain* const end = L::agains + L::againCount;
      const ReadAgain* const reads = std::lower_bound(
          L::agains, end, state,
          [](const ReadAgain& r, std::uint32_t s) { return r.state < s; });
      const std::uint16_t* const words = m.lexing().t.tiedWords;
      if (reads != end && reads->state == state &&
          std::find(words + reads->tested, words + reads->tested + reads->n,
                    tok.terminal()) != words + reads->tested + reads->n) {
        const std::uint32_t next = read_again(m, reads->mode, reads->row, tok);
        CURSIV_MUSTTAIL return retake<M>(m, p, next, tok.end, tok.head);
      }
    }
    const Token read = gapped(m, p, at, tok);
    CURSIV_MUSTTAIL return refuse<M>(m, p, at, read.end, read.head);
  }

  // What the entry of a lone record becomes under the fuse of row `row`: the
  // row holds it one column past `inner`, `kNoElement` wrapping to the first.
  // The map holds the column of every record that stands alone there.
  CURSIV_ALWAYS_INLINE static auto fused(std::uint32_t row) {
    return [row](std::uint32_t inner) {
      const std::uint32_t at = row + static_cast<std::uint16_t>(inner + 1);
      if (at >= L::fuseSlots) __builtin_unreachable();
      return L::fuseMap[at];
    };
  }

  template <class M, auto Holds>
  static bool holds(M& m, const char* p, Token tok, std::uint32_t) {
    return Holds(m, p, tok);
  }

  // Reduce the production given by a cell or, with no token, a state.
  // The step knows its `Form`, the `Shapes` of its record and its tests
  // `Holds`.
  template <class M, bool Held, unsigned Form, unsigned Shapes,
            auto Holds = nullptr, std::uint32_t R = 0>
  CURSIV_PRESERVE_NONE static Exit reduce(M& m, const char* p, NodeCount at,
                                          const char* tokenEnd,
                                          std::uint64_t tokenHead) {
    constexpr bool nothing = (Form & kReadsNothing) != 0;
    // The machine stays in the state of a list where a turn of it ends: it
    // never enters the state its goto reaches.
    constexpr bool stays = (Form & kStays) != 0;
    Token tok = Held ? Token{tokenEnd, tokenHead} : Token{nullptr, 0};
    // The main machine knows R. The machines that stop at each shift share a
    // step per form.
    const Reduction& r = L::reductions[!M::kSteps ? R
                                       : Held     ? L::cells[at].value
                                                  : L::reductionOf[at]];
    // A reading with no forest ends at an empty reduction it took before from
    // the same node, place and token.
    if constexpr (std::is_same_v<M, Explorer> && nothing)
      if (m.options.closure && m.visited(r.production, p, tok))
        return Exit::joined;
    if constexpr (!std::is_null_pointer_v<decltype(Holds)>)
      if (!ask<&holds<M, Holds>>(m, p, tok))
        CURSIV_MUSTTAIL return again<M>(m, p, at, tokenEnd, tokenHead);
    if constexpr ((Form & kSettlesEnd) != 0)
      if (tok.terminal() == kEndOfInput) tok.head |= kTold;
    if (!m.roomy(nothing, (Shapes & (kRecordEmpty | kRecordSeveral)) != 0))
        [[unlikely]]
      CURSIV_MUSTTAIL return room_then<
          M, false, &reduce<M, Held, Form, Shapes, Holds, R>>(
          m, p, at, tokenEnd, tokenHead);
    NodeCount open =
        nothing ? m.here(r.production) : m.pop(r.size, r.production);
    if constexpr ((Form & kTakes) != 0) {
#pragma GCC unroll 4
      for (auto k = r.first; k != r.last; ++k) {
        const Take take = L::takes[k];
        m.take(take.at, r.size, fused(take.row));
      }
    }
    const auto goto_of = [&](bool oneSite, const Reduction& by) {
      GotoCell to =
          oneSite ? by.to
                  : L::gotos[L::gotoOf[L::gotoBase[m.under()] + by.column]];
      // A machine that steps ends a turn of a list by the state that reduces
      // it.
      if constexpr (M::kSteps) {
        if (to.tail != 0)
          to = {to.tail, L::enters[to.tail],
                static_cast<std::uint16_t>(to.site & ~GotoCell::kRereads),
                L::rows[to.tail]};
      }
      return to;
    };
    GotoCell to = goto_of((Form & kOneSite) != 0, r);
    if constexpr (!std::is_same_v<M, Explorer>) {
      // Its record as the call site below reads it, if any, and the row of
      // the fuses under it.
      std::uint32_t record = r.records;
      std::uint32_t fuse = r.fuse;
      if (r.bySite) {
        const std::uint64_t read =
            L::records[r.records + (to.site & ~GotoCell::kRereads)];
        record = static_cast<std::uint32_t>(read);
        fuse = static_cast<std::uint32_t>(read >> 32);
      }
      if (static_cast<ElementId>(record) != kNoElement) {
        const char* const where =
            nothing && Held ? m.lexing().src + tok.begin() : p;
        if constexpr ((Shapes & kRecordLone) != 0)
          open = m.template close<Shapes>(open, static_cast<ElementId>(record),
                                          where, fused(fuse));
        else
          open = m.template close<Shapes>(open, static_cast<ElementId>(record),
                                          where);
      }
    }
    // A token its tests name, or one the state reached reads again, goes
    // back to the text with the trivia before it; a repaired one does not.
    const auto gives_back = [&] {
      return !Held || ((!M::kSteps || (tok.head & kReplaced) == 0) &&
                       ((Form & kGivesBack) != 0 ||
                        ((M::kSteps || (Form & kMayReread) != 0) &&
                         (to.site & GotoCell::kRereads) != 0 &&
                         tok.terminal() != kEndOfInput)));
    };
    bool gives = gives_back();
    // An exploration makes no node for a symbol that the next reduction takes
    // alone.
    std::uint32_t next = kNoStack;
    if constexpr (std::is_same_v<M, Explorer>) {
      if (!m.stacks.parts()) {
        while (!gives) {
          next = cell_at(to.row, tok.terminal());
          if (L::cells[next].extra() != kUnitGap) break;
          const Reduction& unit = L::reductions[L::cells[next].value];
          m.climb(unit.production);
          to = goto_of(unit.to.target != 0, unit);
          gives = gives_back();
        }
      }
    }
    if constexpr (stays) {
      m.top -= to.back - 1;
      if (to.target == kNoStack) {
        to.target = m.under();
        to.enter = L::enters[to.target];
        to.row = L::rows[to.target];
      }
    } else {
      // The frame popped last still holds where its records begin.
      if constexpr (!M::kSteps && !nothing && (Shapes & kRecordEmpty) == 0)
        (m.top++)->state = to.target;
      else
        m.push(to.target, open, gives || !L::splits ? Token{nullptr, 0} : tok);
      if constexpr ((Form & kMayStay) != 0) m.top -= to.back;
    }
    // The node it made is read on from already, or it went down where nodes
    // stand for others: the other ways down take the reduction again.
    if constexpr (std::is_same_v<M, Explorer> && L::splits) {
      if (m.events != 0) [[unlikely]] {
        if (m.parted(&reduce<M, Held, Form, Shapes, Holds, R>, p, at, tokenEnd,
                     tokenHead)) {
          m.tok = {tokenEnd, tokenHead};
          return Exit::joined;
        }
      }
    }
    if (gives) {
      if constexpr (Held)
        CURSIV_MUSTTAIL return give_back<M>(m, p, to.target, tok.end, tok.head);
      else
        CURSIV_MUSTTAIL return L::template steps<M>.of[to.enter](
            m, p, to.target, tok.end, tok.head);
    }
    if (next == kNoStack)
      next = (Form & kThenReduces) != 0 && !stays
                 ? r.next
                 : cell_at(to.row, tok.terminal());
    CURSIV_MUSTTAIL return step<M>(next)(m, p, next, tok.end, tok.head);
  }

  // A run goes on from where the machine stopped: an arm, a state with the
  // token in hand, or a state that reads its token.
  template <class M>
  CURSIV_ALWAYS_INLINE static Exit run(M& m) {
    const std::uint32_t resume = m.resume;
    const Token tok = m.tok;
    if constexpr (L::splits) {
      if (resume >= 2 * L::states)
        return retake<M>(m, m.at, L::arms[resume - 2 * L::states], tok.end,
                         tok.head);
    }
    const std::uint32_t state = resume >> 1;
    if ((resume & 1) != 0) {
      const std::uint32_t next = cell(state, tok.terminal());
      return step<M>(next)(m, m.at, next, tok.end, tok.head);
    }
    return L::template steps<M>.of[L::enters[state]](m, m.at, state, tok.end,
                                                     tok.head);
  }
};

}  // namespace cursiv::engine

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
