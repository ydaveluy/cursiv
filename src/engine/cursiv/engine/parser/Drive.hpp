// The steps of a language's states over its tables. What a state does with
// a token is a cell of its row, and where a reduction leads a cell of its
// gotos; the lexers and the tests are the language's own code.
#pragma once

#include <algorithm>
#include <cstdint>
#include <type_traits>
#include <utility>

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

// The steps over the tables of language `L`. Its first `kAsks` steps, in
// order, are `newline`, `dedent_at_end` and `tie`, or `refuse` where no cell
// names them.
template <class L>
struct Drive {
  // The cell row `row` acts on `terminal` with; `act` gives its step too. The
  // rows lie over a comb: the cell after the terminal's place from the row's
  // base where that cell names the terminal, else the one at the base.
  struct Act {
    std::uint32_t at;
    std::uint16_t step;
  };
  CURSIV_ALWAYS_INLINE static Act act_at(std::uint32_t base,
                                         std::uint16_t terminal) {
    const std::uint32_t at = base + 1 + terminal;
    const ActionCell named = L::cells[at];
    if (named.terminal == terminal) [[likely]]
      return {at, named.step};
    return {base, L::cells[base].step};
  }
  CURSIV_ALWAYS_INLINE static Act act(std::uint32_t row,
                                      std::uint16_t terminal) {
    return act_at(L::rows[row], terminal);
  }
  // A mode that reads nothing at the first byte leaves a nonempty held token
  // intact.
  CURSIV_NOINLINE static bool condition(Machine& m, std::uint32_t state,
                                        const char* p, Token tok,
                                        Indented indent) {
    const auto step = act(state, tok.terminal()).step;
    if (step == kRefuse || step == kAccepted) {
      const auto mode = m.t.readMode(state, L::mutedModes && indent.muted());
      const char* const begin = m.src + tok.begin(m);
      if (mode == kNoToken || (begin < tok.end && begin < m.mark &&
                               !L::starts(mode, byte_at(begin)))) {
        throwIfCancelled(m.stop);
        m.observed(tok);
        return step == kAccepted;
      }
    }
    return m.reads(state, p, tok, indent);
  }
  CURSIV_ALWAYS_INLINE static std::uint32_t cell(std::uint32_t row,
                                                 std::uint16_t terminal) {
    return act(row, terminal).at;
  }
  // Whether state `state` has an action on `terminal`.
  CURSIV_ALWAYS_INLINE static bool follows(std::uint32_t state,
                                           std::uint16_t terminal) {
    const std::uint64_t* const set =
        L::terminalSets + std::size_t{L::followOf[state]} * L::followWords;
    return terminal < L::terminals &&
           ((set[terminal / 64] >> (terminal % 64)) & 1) != 0;
  }
  // The operands of a cell past its `value`: its element or count, then its
  // gap or what it reads again; or both as one.
  CURSIV_ALWAYS_INLINE static std::uint16_t element(std::uint32_t at) {
    return static_cast<std::uint16_t>(L::operands[at]);
  }
  CURSIV_ALWAYS_INLINE static std::uint16_t extra(std::uint32_t at) {
    return static_cast<std::uint16_t>(L::operands[at] >> 16);
  }

  // `tok` where the text from `p` to it reads as the gap of cell `at`; else
  // the first token the gap reads there, text no terminal reads where it has
  // no trivia.
  template <class M>
  CURSIV_ALWAYS_INLINE static Token gapped(M& m, const char* p,
                                           std::uint32_t at, Token tok) {
    Machine& x = m.lexing();
    const std::uint16_t gap = extra(at);
    if (gap == kAnyGap || p == x.src + tok.begin(x)) return tok;
    if (gap == kNoGap)
      return token(static_cast<TextOffset>(p - x.src), p, x.t.terminalCount);
    const Token read = x.t.modes[gap].read(x, p, gap);
    return read.begin(x) == tok.begin(x) ? tok : read;
  }

  // The end of the text accepted where an end test settled the text before
  // it, or that text reads as the cell's gap. Elsewhere what the gap reads
  // first is refused, for a repair to drop as a lexer's fault.
  template <class M>
  [[gnu::cold]] CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit accepted(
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
  [[gnu::cold]] CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit refuse(
      M& m, const char* p, NodeCount, const char* tokenEnd,
      std::uint64_t tokenHead) {
    if constexpr (!L::mutedLines) m.at = p;
    return refused(m, {tokenEnd, tokenHead});
  }
  // Room made for a step's writes, the hidden trivia written first with
  // `Flush`; then the step is taken again.
  template <class M, bool Flush, auto Step>
  [[gnu::cold]] CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit room_then(
      M& m, const char* p, NodeCount at, const char* tokenEnd,
      std::uint64_t tokenHead) {
    if constexpr (Flush) m.settle();
    m.make_room();
    CURSIV_MUSTTAIL return Step(m, p, at, tokenEnd, tokenHead);
  }

  // The token at `p` as `mode` reads it: by the reader that keeps what it
  // reads over the machine, by the mode's own over one that steps.
  template <std::uint32_t Mode = kNoStack, class M>
  CURSIV_ALWAYS_INLINE static Token lexed(M& m, const char* p,
                                          std::uint16_t mode) {
    if constexpr (std::is_same_v<M, Explorer> && L::splits)
      if (m.lexing().lookahead && m.stacks.branched())
        return m.lexing().lookahead_token(p, mode);
    if constexpr (M::kSteps)
      return m.lexing().t.modes[mode].read(m.lexing(), p, mode);
    else if constexpr (Mode != kNoStack &&
                       requires { L::template keepMode<Mode>; })
      return L::template keepMode<Mode>(m.lexing(), p, mode);
    else
      return L::keep(m.lexing(), p, mode);
  }

  // Finish a mode's token and apply the calling state's row.
  template <class M, std::uint32_t Mode>
  [[gnu::cold]] CURSIV_NOINLINE CURSIV_PRESERVE_NONE static Exit read_slow(
      M& m, const char* p, NodeCount base, const char* tokenEnd,
      std::uint64_t tokenHead) {
    const Token tok =
        m.read_slow({tokenEnd, tokenHead}, Mode, true, L::template lexMode<>);
    const Act next = act_at(base, tok.terminal());
    CURSIV_MUSTTAIL return L::template steps<M>[next.step](m, p, next.at,
                                                           tok.end, tok.head);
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
            const Reduction* R, int... Prefix>
  static constexpr State<M>* reduce_step() {
    if constexpr (std::is_same_v<M, Explorer>)
      return &reduce<M, Held, Form & ~unsigned{kStays | kMayStay | kTakes}, 0,
                     Holds>;
    else if constexpr (M::kSteps)
      return &reduce<M, Held, Form & ~unsigned{kStays | kMayStay}, Shapes,
                     Holds, nullptr, Prefix...>;
    else
      return &reduce<M, Held, Form, Shapes, Holds, R, Prefix...>;
  }

  // The state on top entered with no token: it acts on the token its mode
  // reads, or on the indentation of a line that does not keep its level.
  // Written for a `Mode`, the `Base` of a state's row and the `Cells` of a
  // row of few.
  template <class M, bool Indents, std::uint32_t Mode = kNoStack,
            std::uint32_t Base = kNoStack, std::uint32_t... Cells>
  CURSIV_PRESERVE_NONE static Exit read(M& m, const char* p, NodeCount at,
                                        const char* tokenEnd,
                                        std::uint64_t tokenHead) {
    const std::uint32_t state = M::kSteps ? at : m.under();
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
    } else if constexpr (L::mutedModes) {
      if (m.indented.muted()) {
        const auto& layout = m.lexing().t.lineLayout[state];
        if (layout.mutedMode != kNoToken) {
          tok = lexed(m, p, layout.mutedMode);
          const Act next = act(layout.row, tok.terminal());
          CURSIV_MUSTTAIL return L::template steps<M>[next.step](
              m, p, next.at, tok.end, tok.head);
        }
      }
    }
    if constexpr (!M::kSteps && !Indents && !L::linesIn && Mode != kNoStack &&
                  requires { L::template lexMode<Mode>; }) {
      tok = L::template lexMode<Mode>(m, p, Mode);
      if (tok.terminal() >= kLexTrivia) [[unlikely]] {
        const auto base = Base == kNoStack ? L::rows[state] : Base;
        CURSIV_MUSTTAIL return read_slow<M, Mode>(m, p, base, tok.end,
                                                  tok.head);
      }
    } else if (!indented) {
      tok = lexed<Mode>(m, p,
                        Mode == kNoStack ? m.lexing().t.stateMode[state]
                                         : static_cast<std::uint16_t>(Mode));
    }
    if constexpr (L::linesIn) {
      if (!indented && !m.indented.muted() &&
          m.lexing().src + tok.begin(m.lexing()) != p)
        tok = m.lexing().line_in_trivia(p, tok, state, m.indented);
    }
    if constexpr (sizeof...(Cells) != 0) {
      CURSIV_MUSTTAIL return among<M, Base, Cells...>(m, p, 0, tok.end,
                                                      tok.head);
    } else {
      const Act next = Base == kNoStack ? act(state, tok.terminal())
                                        : act_at(Base, tok.terminal());
      CURSIV_MUSTTAIL return L::template steps<M>[next.step](m, p, next.at,
                                                             tok.end, tok.head);
    }
  }

  // The row at `Base` acts on the token in hand: by the cell of its terminal
  // among `Cells`, each a terminal then its step, else by `Otherwise`.
  template <class M, std::uint32_t Base, std::uint32_t Otherwise,
            std::uint32_t Terminal = kNoToken, std::uint32_t Step = 0,
            std::uint32_t... Cells>
  CURSIV_PRESERVE_NONE static Exit among(M& m, const char* p, NodeCount,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    if constexpr (Terminal == kNoToken) {
      CURSIV_MUSTTAIL return L::template steps<M>[Otherwise](
          m, p, Base, tokenEnd, tokenHead);
    } else {
      if (Token{tokenEnd, tokenHead}.terminal() == Terminal)
        CURSIV_MUSTTAIL return L::template steps<M>[Step](
            m, p, Base + 1 + Terminal, tokenEnd, tokenHead);
      CURSIV_MUSTTAIL return among<M, Base, Otherwise, Cells...>(
          m, p, 0, tokenEnd, tokenHead);
    }
  }

  // State `state` acts on the token in hand.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit held(M& m, const char* p, NodeCount state,
                                        const char* tokenEnd,
                                        std::uint64_t tokenHead) {
    const Act next = act(state, Token{tokenEnd, tokenHead}.terminal());
    CURSIV_MUSTTAIL return L::template steps<M>[next.step](m, p, next.at,
                                                           tokenEnd, tokenHead);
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
    const std::uint32_t entry = Element == kNoStack ? element(at) : Element;
    if constexpr (To == kInPlace) {
      m.template leaf<L::matching>(entry, tok);
      m.top -= Drops;
    } else {
      const std::uint32_t state = To == kNoStack ? L::cells[at].value : To;
      if constexpr (M::kSteps)
        m.shift(state, entry, tok);
      else
        m.template shift<L::matching>(state, entry, tok);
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
      CURSIV_MUSTTAIL return L::template steps<M>[Enter](m, tok.end, at,
                                                         tok.end, tok.head);
  }

  // The step of cell `at`, taken again.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit retake(M& m, const char* p, NodeCount at,
                                          const char* tokenEnd,
                                          std::uint64_t tokenHead) {
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[at].step](
        m, p, at, tokenEnd, tokenHead);
  }

  // A row's reduction on the tokens it has no cell for: `Next` where the
  // state acts on the token in hand.
  template <class M, auto Next>
  CURSIV_PRESERVE_NONE static Exit followed(M& m, const char* p, NodeCount at,
                                            const char* tokenEnd,
                                            std::uint64_t tokenHead) {
    if (follows(m.under(), Token{tokenEnd, tokenHead}.terminal()))
      CURSIV_MUSTTAIL return Next(m, p, at, tokenEnd, tokenHead);
    CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
  }

  // An action beside implied tokens: `Next` where the text before the token
  // in hand reads as the cell's gap, else cell `Otherwise`, which takes them.
  template <class M, auto Next, std::uint32_t Otherwise>
  CURSIV_PRESERVE_NONE static Exit implied(M& m, const char* p, NodeCount at,
                                           const char* tokenEnd,
                                           std::uint64_t tokenHead) {
    if (gapped(m, p, at, {tokenEnd, tokenHead}).head == tokenHead)
      CURSIV_MUSTTAIL return Next(m, p, at, tokenEnd, tokenHead);
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[Otherwise].step](
        m, p, Otherwise, tokenEnd, tokenHead);
  }

  // A token the state has several actions for: the run stops, and goes on
  // from the arm chosen.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit split(M& m, const char* p, NodeCount at,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    if constexpr (!L::mutedLines) m.at = p;
    return split_on(m, {tokenEnd, tokenHead}, L::cells[at].value, element(at),
                    extra(at));
  }

  // Where a bracket mutes line ends, the end of a line written in the text is
  // a blank: the state reads the next token.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit newline(M& m, const char* p, NodeCount at,
                                           const char* tokenEnd,
                                           std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    if (m.indented.muted() && tok.end != m.lexing().src + tok.begin(m.lexing()))
        [[unlikely]] {
      const auto state = m.under();
      CURSIV_MUSTTAIL return L::template steps<M>[L::enters[state]](
          m, tok.end, state, tokenEnd, tokenHead);
    }
    const std::uint32_t next = L::cells[at].value;
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[next].step](
        m, p, next, tokenEnd, tokenHead);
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
      tok = token(tok.begin(m.lexing()), tok.end, L::dedent);
      next = cell(L::operands[at], L::dedent);
    }
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[next].step](
        m, p, next, tok.end, tok.head);
  }

  // Whether the token in hand is one several terminals of the state read, as
  // `check` tells it.
  template <class M>
  CURSIV_ALWAYS_INLINE static bool ties(M& m, Token tok,
                                        const TieCheck& check) {
    switch (check.kind) {
      case TieCheck::row:
        return m.lexing().tied(tok, check.test);
      case TieCheck::alike:
        if ((tok.head & kTold) != 0) return false;
        for (std::uint32_t k = check.test; k != check.test + check.n; ++k) {
          const std::uint16_t word = m.lexing().t.tiedWords[k];
          if (m.lexing().reads_as(tok, m.lexing().t.tied[word].solo, word,
                                  m.under()))
            return true;
        }
        return false;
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
    const TieCheck& check = L::ties[L::operands[at]];
    if (ties(m, tok, check)) {
      if constexpr (!L::mutedLines) m.at = p;
      return split_on(m, tok, check.first, check.count, check.rereads);
    }
    const std::uint32_t next = L::cells[at].value;
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[next].step](
        m, p, next, tokenEnd, tokenHead);
  }

  // A token another lexer read where this state reads a trivia's text: the
  // text is read again here. A token with no width is never read again.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit pass(M& m, const char* p, NodeCount at,
                                        const char* tokenEnd,
                                        std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    if (tok.end != m.lexing().src + tok.begin(m.lexing())) {
      m.forget(p);
      const auto state = m.under();
      CURSIV_MUSTTAIL return L::template steps<M>[L::enters[state]](
          m, p, state, tokenEnd, tokenHead);
    }
    const std::uint32_t next = L::cells[at].value;
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[next].step](
        m, p, next, tokenEnd, tokenHead);
  }

  // The text of the token in hand read again from `p` in `mode`, and row
  // `row` acting on the token read.
  template <class M>
  CURSIV_ALWAYS_INLINE static std::uint32_t read_again(M& m, const char* p,
                                                       std::uint16_t mode,
                                                       std::uint32_t row,
                                                       Token& tok) {
    m.forget(p);
    tok = lexed(m, p, mode);
    return cell(row, tok.terminal());
  }

  // An arm that reads the token's text again: in the mode its first operand
  // names, for row `value`.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit reread(M& m, const char* p, NodeCount at,
                                          const char* tokenEnd,
                                          std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    if (tok.end == m.lexing().src + tok.begin(m.lexing()))
      CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
    const std::uint32_t next =
        read_again(m, p, element(at), L::cells[at].value, tok);
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[next].step](
        m, p, next, tok.end, tok.head);
  }

  // Retry row `value` with the held terminal, past the cells that first test
  // the token.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit retry_tie(M& m, const char* p, NodeCount at,
                                             const char* tokenEnd,
                                             std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    tok = m.lexing().as_tied(tok, tok.terminal(),
                             (tok.head & kLiteralBranch) != 0);
    std::uint32_t next = cell(L::cells[at].value, tok.terminal());
    while (L::cells[next].step < kAsks) next = L::cells[next].value;
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[next].step](
        m, p, next, tok.end, tok.head);
  }

  // Choose the first matching terminal with a lexical fallback, then retry its
  // row.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit select_tied(M& m, const char* p,
                                               NodeCount at,
                                               const char* tokenEnd,
                                               std::uint64_t tokenHead) {
    const Token tok{tokenEnd, tokenHead};
    for (const auto t : std::span{m.lexing().t.tiedWords + L::operands[at],
                                  L::cells[at].terminal}) {
      if (!m.lexing().takes_tied(tok, t, m.under())) continue;
      const Token picked =
          m.lexing().as_tied(tok, t, m.lexing().t.tied[t].mixed);
      CURSIV_MUSTTAIL return retry_tie<M>(m, p, at, picked.end, picked.head);
    }
    CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
  }

  // An arm of tied terminals: the token read as the cell's terminal where
  // its text reads so, then cell `value` acts.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit tied_arm(M& m, const char* p, NodeCount at,
                                            const char* tokenEnd,
                                            std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    const ActionCell c = L::cells[at];
    if (!m.lexing().takes_tied(tok, c.terminal, m.under()))
      CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
    tok = m.lexing().as_tied(tok, c.terminal,
                             m.lexing().t.tied[c.terminal].mixed);
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[c.value].step](
        m, p, c.value, tok.end, tok.head);
  }

  // An arm of a terminal the fallback lexer left out: the text read again in
  // the terminal's own mode, then cell `value` acts.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit rival_arm(M& m, const char* p, NodeCount at,
                                             const char* tokenEnd,
                                             std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    const ActionCell c = L::cells[at];
    const std::uint16_t solo = m.lexing().t.tied[c.terminal].solo;
    const auto scope = m.lexing().t.sectionOf(m.under());
    if (scope.mode != kNoToken || (tok.head & (Token::kCR | Token::kLF)))
      tok = m.lexing().solo_token(tok, solo, scope);
    else
      tok = m.lexing().t.modes[solo].read(
          m.lexing(), m.lexing().src + tok.begin(m.lexing()), solo);
    if (tok.terminal() != c.terminal)
      CURSIV_MUSTTAIL return refuse<M>(m, p, at, tokenEnd, tokenHead);
    CURSIV_MUSTTAIL return L::template steps<M>[L::cells[c.value].step](
        m, p, c.value, tok.end, tok.head);
  }

  // Where the tests of a reduction refuse the token in hand, the state on top
  // reads its text again without the terminals it reads only for such
  // reductions; elsewhere, or for a token with no width, what the cell's gap
  // reads first is refused.
  template <class M>
  CURSIV_PRESERVE_NONE static Exit again(M& m, const char* p, NodeCount at,
                                         const char* tokenEnd,
                                         std::uint64_t tokenHead) {
    Token tok{tokenEnd, tokenHead};
    if (tok.end != m.lexing().src + tok.begin(m.lexing())) {
      const std::uint32_t state = m.under();
      const ReadAgain* const end = L::agains + L::againCount;
      const ReadAgain* const reads = std::lower_bound(
          L::agains, end, state,
          [](const ReadAgain& r, std::uint32_t s) { return r.state < s; });
      const std::uint16_t* const words = m.lexing().t.tiedWords;
      if (reads != end && reads->state == state &&
          std::find(words + reads->tested, words + reads->tested + reads->n,
                    tok.terminal()) != words + reads->tested + reads->n) {
        const std::uint32_t next =
            read_again(m, p, reads->mode, reads->row, tok);
        CURSIV_MUSTTAIL return L::template steps<M>[L::cells[next].step](
            m, p, next, tok.end, tok.head);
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

  // The records reduction `r` gives an entry to, each among its first `K`.
  template <class M, std::size_t... K>
  CURSIV_ALWAYS_INLINE static void takes(M& m, const Reduction& r,
                                         std::index_sequence<K...>) {
    ((K < r.taken ? m.take(r.takes[K].at, r.size, fused(r.takes[K].row))
                  : void()),
     ...);
  }

  // Reduce the production given by a cell or, with no token, a state.
  // The step knows its `Form`, the `Shapes` of its record and its tests
  // `Holds`.
  template <class M, bool Held, unsigned Form, unsigned Shapes,
            auto Holds = nullptr, const Reduction* R = nullptr, int... Prefix>
  CURSIV_PRESERVE_NONE static Exit reduce(M& m, const char* p, NodeCount at,
                                          const char* tokenEnd,
                                          std::uint64_t tokenHead) {
    constexpr bool nothing = (Form & kReadsNothing) != 0;
    // The machine stays in the state of a list where a turn of it ends: it
    // never enters the state its goto reaches.
    constexpr bool stays = !M::kSteps && (Form & kStays) != 0;
    Token tok = Held ? Token{tokenEnd, tokenHead} : Token{nullptr, 0};
    // The main machine knows R. The machines that stop at each shift share a
    // step per form.
    const Reduction& r =
        R != nullptr
            ? *R
            : L::reductions[Held ? L::cells[at].value
                                 : L::reductionOf[M::kSteps ? at : m.under()]];
    // A reading with no forest ends at an empty reduction it took before from
    // the same node, place and token.
    if constexpr (std::is_same_v<M, Explorer> && nothing)
      if (m.options.closure && m.visited(r.production, p, tok))
        return Exit::joined;
    if constexpr (!std::is_null_pointer_v<decltype(Holds)>)
      if (!Holds(m, p, tok)) {
        // Its tests may hold down another way.
        if constexpr (std::is_same_v<M, Explorer> && L::splits) {
          if (m.stacks.parts()) [[unlikely]] {
            if (m.parted(&reduce<M, Held, Form, Shapes, Holds, R, Prefix...>, p,
                         at, tokenEnd, tokenHead))
              return Exit::joined;
          }
        }
        CURSIV_MUSTTAIL return again<M>(m, p, at, tokenEnd, tokenHead);
      }
    if constexpr ((Form & kSettlesEnd) != 0)
      if (tok.terminal() == kEndOfInput) tok.head |= kTold;
    if (!m.roomy(nothing, (Shapes & (kRecordEmpty | kRecordSeveral)) != 0))
        [[unlikely]]
      CURSIV_MUSTTAIL return room_then<
          M, false, &reduce<M, Held, Form, Shapes, Holds, R, Prefix...>>(
          m, p, at, tokenEnd, tokenHead);
    NodeCount open =
        nothing ? m.here(r.production) : m.pop(r.size, r.production);
    if constexpr ((Form & kTakes) != 0)
      takes(m, r, std::make_index_sequence<kMostTakes>{});
    if constexpr (sizeof...(Prefix) != 0) {
      if constexpr (((Prefix < 0) || ...))
        m.lexing().capture_prefix(open);
      else
        (m.lexing().recall_prefix(open, Prefix), ...);
    }
    GotoCell to = [&] {
      if constexpr ((Form & kOneSite) != 0) return r.to;
      if constexpr (!M::kSteps && R != nullptr &&
                    requires { L::template gotoWord<R->column>(m.under()); }) {
        const std::uint32_t word = L::template gotoWord<R->column>(m.under());
        return GotoCell{word & 0xFFu,
                        static_cast<std::uint16_t>((word >> 8) & 0xFFu), 0,
                        word >> 16};
      }
      return L::gotos[L::gotoBase[m.under()] + r.column];
    }();
    // A machine that steps ends a turn of a list by the state that reduces it.
    if constexpr (M::kSteps) {
      if (to.tail != 0)
        to = {to.tail, L::enters[to.tail],
              static_cast<std::uint16_t>(to.site & ~GotoCell::kRereads),
              L::rows[to.tail]};
    }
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
            nothing && Held ? m.lexing().src + tok.begin(m.lexing()) : p;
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
    const bool gives =
        !Held ||
        ((!M::kSteps || (tok.head & kReplaced) == 0) &&
         ((Form & kGivesBack) != 0 || ((to.site & GotoCell::kRereads) != 0 &&
                                       tok.terminal() != kEndOfInput)));
    if constexpr (stays) {
      m.top -= to.back - 1;
      if (to.target == kNoStack) {
        to.enter = L::enters[m.under()];
        to.row = L::rows[m.under()];
      }
    } else {
      m.push(to.target, open, gives || !L::splits ? Token{nullptr, 0} : tok);
      if constexpr (!M::kSteps && (Form & kMayStay) != 0) m.top -= to.back;
    }
    // The node it made is read on from already, or it went down where nodes
    // stand for others: the other ways down take the reduction again.
    if constexpr (std::is_same_v<M, Explorer> && L::splits) {
      if (m.events != 0) [[unlikely]] {
        if (m.parted(&reduce<M, Held, Form, Shapes, Holds, R, Prefix...>, p, at,
                     tokenEnd, tokenHead))
          return Exit::joined;
      }
    }
    if (gives) {
      if constexpr (Held) m.forget(p);
      CURSIV_MUSTTAIL return L::template steps<M>[to.enter](
          m, p, M::kSteps ? to.target : open, tok.end, tok.head);
    }
    if constexpr ((Form & kThenReduces) != 0 && !stays)
      CURSIV_MUSTTAIL return L::template steps<M>[r.then](m, p, r.next, tok.end,
                                                          tok.head);
    const Act next = act_at(to.row, tok.terminal());
    CURSIV_MUSTTAIL return L::template steps<M>[next.step](m, p, next.at,
                                                           tok.end, tok.head);
  }

  // A run goes on from where the machine stopped: an arm, a state with the
  // token in hand, or a state that reads its token.
  template <class M>
  CURSIV_ALWAYS_INLINE static Exit run(M& m) {
    const std::uint32_t resume = m.resume;
    const Token tok = m.tok;
    if constexpr (L::splits) {
      if (resume >= 2 * L::states) {
        const std::uint32_t at = L::arms + (resume - 2 * L::states);
        return L::template steps<M>[L::cells[at].step](m, m.at, at, tok.end,
                                                       tok.head);
      }
    }
    const std::uint32_t state = resume >> 1;
    if ((resume & 1) != 0) return held<M>(m, m.at, state, tok.end, tok.head);
    return L::template steps<M>[L::enters[state]](
        m, m.at, M::kSteps ? state : 0, tok.end, tok.head);
  }
};

}  // namespace cursiv::engine

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
