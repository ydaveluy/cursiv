// A search for the reading of a document the grammar prefers: the walk's
// decisions, tried in the grammar's order until they spell the same tokens.
#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "cursiv/DecisionSource.hpp"
#include "cursiv/ElementKind.hpp"
#include "cursiv/FixedSource.hpp"
#include "cursiv/GrammarActions.hpp"
#include "cursiv/GrammarDerivation.hpp"
#include "cursiv/GrammarLexicon.hpp"
#include "cursiv/GrammarModel.hpp"

namespace cursiv::fuzzer::detail {

// Option 0 of a decision is the preferred one.
class GrammarReading final : public DecisionSource {
 public:
  GrammarReading(const GrammarModel& g, const GrammarLexicon& lex,
                 const GrammarActions& act,
                 std::span<const GrammarToken> tokens)
      : tokens(tokens), _g(g), _lex(lex), _act(act) {}

  const std::span<const GrammarToken> tokens;
  std::size_t decisions = 0;

  unsigned choose(DecisionKind, unsigned n) override {
    if (_next == _path.size()) _path.push_back({0, n});
    ++decisions;
    return _path[_next++].taken;
  }

  // Moves to the next untried decisions; false once none is left.
  [[nodiscard]] bool advance() {
    while (!_path.empty() && _path.back().taken + 1 == _path.back().count)
      _path.pop_back();
    if (_path.empty()) return false;
    ++_path.back().taken;
    _next = 0;
    return true;
  }

  // What the token at `at` holds for `e`: its text, or nothing where `e` does
  // not spell it.
  [[nodiscard]] std::string offered(ElementId e, std::size_t at) const {
    if (at == tokens.size()) return {};
    const GrammarToken& t = tokens[at];
    if (t.elem == e ||
        (!_g.nameOf(e).empty() && _g.nameOf(e) == _g.nameOf(t.elem)))
      return t.text;
    if (_g.kindOf(e) != ElementKind::literal) return {};
    FixedSource first;
    Veto after;
    return _lex.spell(e, SpellStyle::shortest, first, after) == t.text ? t.text
                                                                       : "";
  }

  // Whether `e` can read the tokens from `at`: false only where no walk can.
  [[nodiscard]] bool opens(ElementId e, std::size_t at) {
    return !ends(e, at).empty();
  }
  // Whether round `i` of a repetition can start at `at`, reading a token where
  // `reads` asks for it.
  [[nodiscard]] bool opens(std::span<const ElementId> repetition, unsigned i,
                           std::size_t at, bool reads) {
    const Ends after = round(repetition, i, {at});
    return !after.empty() && (!reads || after.back() > at);
  }

 private:
  // Token positions, sorted.
  using Ends = std::vector<std::size_t>;
  struct Decision {
    unsigned taken, count;
  };

  static void merge(Ends& into, const Ends& from) {
    for (const std::size_t at : from) {
      const auto here = std::ranges::lower_bound(into, at);
      if (here == into.end() || *here != at) into.insert(here, at);
    }
  }

  // Where reading `e` from `at` can stop. A superset: an element met again at
  // the position it started from may stop anywhere.
  [[nodiscard]] Ends ends(ElementId e, std::size_t at) {
    const auto [entry, fresh] = _ends.try_emplace({e, at});
    if (!fresh) {
      if (entry->second.first) return entry->second.second;
      Ends anywhere;
      for (std::size_t i = at; i <= tokens.size(); ++i) anywhere.push_back(i);
      return anywhere;
    }
    Ends found = read(e, at);
    entry->second = {true, found};
    return found;
  }

  [[nodiscard]] Ends after(ElementId e, const Ends& from) {
    Ends found;
    for (const std::size_t at : from) merge(found, ends(e, at));
    return found;
  }

  [[nodiscard]] Ends round(std::span<const ElementId> repetition, unsigned i,
                           const Ends& from) {
    return after(repetition[0], i != 0 && repetition.size() > 1
                                    ? after(repetition[1], from)
                                    : from);
  }

  // The ends of `from` closed under `step`.
  template <class Step>
  static Ends closure(Ends reached, Step&& step) {
    for (Ends last = reached; !last.empty();) {
      Ends next;
      for (const std::size_t at : step(last))
        if (!std::ranges::binary_search(reached, at)) next.push_back(at);
      merge(reached, next);
      last = std::move(next);
    }
    return reached;
  }

  [[nodiscard]] Ends read(ElementId e, std::size_t at) {
    const std::span<const ElementId> children = _g.childrenOf(e);
    switch (_g.kindOf(e)) {
      case ElementKind::literal:
      case ElementKind::character_range:
      case ElementKind::any_character:
      case ElementKind::terminal_rule:
      case ElementKind::through:
        return offered(e, at).empty() ? Ends{} : Ends{at + 1};
      case ElementKind::ordered_choice:
      case ElementKind::unordered_choice: {
        if (children.empty()) return {at};
        Ends found;
        for (const ElementId c : children) merge(found, ends(c, at));
        return found;
      }
      case ElementKind::repetition: {
        if (children.empty()) return {at};
        Ends least{at};
        const unsigned lo = _g.minOf(e);
        for (unsigned i = 0; i < lo; ++i) least = round(children, i, least);
        Ends more = round(children, lo, least);
        more = closure(std::move(more), [&](const Ends& last) {
          return round(children, 1, last);
        });
        merge(more, least);
        return more;
      }
      case ElementKind::infix_rule: {
        const ElementId primary = _act.primary(e);
        if (primary == kNoElement) return {};
        return closure(ends(primary, at), [&](const Ends& last) {
          Ends found;
          for (const InfixOp& o : _act.operators(e))
            merge(found, after(primary, after(o.element, last)));
          return found;
        });
      }
      case ElementKind::empty_gap:
        return {at};
      case ElementKind::not_predicate:
        return children.empty() ? Ends{at} : Ends{};
      case ElementKind::parser_rule:
      case ElementKind::data_type_rule:
        if (children.empty()) return {};
        [[fallthrough]];
      case ElementKind::assignment:
      case ElementKind::flag:
      case ElementKind::create:
      case ElementKind::nest:
      case ElementKind::skip_region:
      case ElementKind::group:
      case ElementKind::unordered_group: {
        Ends found{at};
        for (const ElementId c : children) found = after(c, found);
        return found;
      }
      default:
        return {};
    }
  }

  const GrammarModel& _g;
  const GrammarLexicon& _lex;
  const GrammarActions& _act;
  std::vector<Decision> _path;
  std::size_t _next = 0;
  // Per element and position: whether its ends are known, and them.
  std::map<std::pair<ElementId, std::size_t>, std::pair<bool, Ends>> _ends;
};

}  // namespace cursiv::fuzzer::detail
