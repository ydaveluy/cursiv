#include "cursiv/engine/generator/GrammarPrinter.hpp"

#include <algorithm>
#include <utility>

#include "cursiv/engine/grammar/RowDesc.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/text/ClassRanges.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeProperty.hpp"
#include "cursiv/utils/TypeName.hpp"

namespace cursiv::engine::gen {
namespace {

// Past the escape at `i`: `\u{...}` reads to its brace, any other is two bytes.
std::size_t escape_end(std::string_view line, std::size_t i) {
  if (!line.substr(i).starts_with("\\u{")) return i + 2;
  const std::size_t close = line.find('}', i + 3);
  return close == std::string_view::npos ? line.size() : close + 1;
}

// Keep the prose inside its comment and on the rule's source line.
void one_line(std::string& out, std::string_view text) {
  for (const char ch : text) {
    if (ch == '\n')
      out += "\\n";
    else if (ch == '\r')
      out += "\\r";
    else {
      if (ch == '/' && out.back() == '*') out += '\\';
      out += ch;
    }
  }
}

// The canonical spelling of `\s`.
const std::string& white_space_spelling() {
  static const std::string spelled = [] {
    std::string s;
    detail::ClassRanges::of(R"(\s)").spell([&s](char c) { s += c; });
    return s;
  }();
  return spelled;
}

// A scalar class in its ASCII, shorthand or Unicode-property form.
std::string class_text(const ImageClassDesc& cls) {
  const std::uint64_t props = cls.props;
  const bool complement = cls.complement;
  const std::string_view scalars = cls.scalars;
  if (props == 0 && complement && scalars.empty()) return ".";
  if (props == 0 && !complement && !scalars.empty()) {
    const detail::ClassRanges set = detail::ClassRanges::of(scalars);
    if (set.r.empty() || set.r.back().hi < 0x80) {
      std::string out = "[";
      append_class_ranges(out, set.r, R"(]\-^)");
      return out + ']';
    }
  }
  if (props == 0 && scalars == white_space_spelling())
    return complement ? "\\S" : "\\s";
  std::string out = "\\p{";
  if (complement) out += '^';
  bool first = true;
  for (unsigned i = 0; i < static_cast<unsigned>(unicode::Property::Count); ++i)
    if ((props >> i) & 1) {
      if (!first) out += '|';
      first = false;
      out += unicode::detail::kNames[i];
    }
  for (std::size_t i = 0; i < scalars.size();) {
    const char c = scalars[i];
    if (c == '{' || c == '}' || c == '|') out += '\\';
    const auto end = c == '\\' ? escape_end(scalars, i) : i + 1;
    out += scalars.substr(i, end - i);
    i = end;
  }
  return out + '}';
}

}  // namespace

void append_class_ranges(std::string& out,
                         std::span<const unicode::Range> ranges,
                         std::string_view escaped) {
  const auto put = [&](char32_t cp) {
    if (cp >= U'\t' && cp <= U'\r') {
      out += {'\\', "tnvfr"[cp - U'\t']};
    } else if (cp < 32 || cp == 127) {
      constexpr char hex[] = "0123456789abcdef";
      out += {'\\', 'x', hex[cp >> 4], hex[cp & 15]};
    } else {
      if (cp < 128 &&
          escaped.find(static_cast<char>(cp)) != std::string_view::npos)
        out += '\\';
      appendScalar(out, cp);
    }
  };
  for (const auto [lo, hi] : ranges) {
    put(lo);
    if (lo == hi) continue;
    if (hi > lo + 1) out += '-';
    put(hi);
  }
}

// Prints a text that stays on its line.
void GrammarPrinter::hold(std::string& out, std::string_view text) {
  for (const char c : text) {
    if (c == ' ') _held.push_back(out.size());
    out += c;
  }
}

// A name with template arguments may break between them, not in a literal.
void GrammarPrinter::refer(std::string& out, std::uint32_t rule) {
  std::string_view name = reference_name(rule);
  while (!name.empty()) {
    const std::size_t literal = detail::cpp_literal_end(name, 0);
    hold(out, name.substr(0, literal));
    if (literal == 0) out += name.front();
    name.remove_prefix(std::max<std::size_t>(literal, 1));
  }
}

// Adds a printed line. One longer than `width` breaks before each top-level
// alternative and, to fill the width, at the spaces of its body not held.
void GrammarPrinter::fold(std::string& out, std::string_view line,
                          std::size_t width) const {
  std::size_t start = out.size();
  std::size_t word = 0;
  auto held = _held.begin();
  for (std::size_t i = line.size() > width ? _head : line.size();
       i <= line.size(); ++i) {
    if (i < line.size() && line[i] != ' ') continue;
    if (held != _held.end() && *held == i) {
      ++held;
      continue;
    }
    const auto text = line.substr(word, i - word);
    word = i + 1;
    if (text.empty()) continue;
    const bool first = out.size() == start;
    // Only the bar of a top-level alternative holds the space after it.
    const bool alternative = text.starts_with("| ");
    if (alternative ||
        (!first && out.size() - start + 1 + text.size() > width)) {
      out += '\n';
      start = out.size();
      out += alternative ? "    " : "      ";
    } else if (!first) {
      out += ' ';
    }
    out += text;
  }
  out += '\n';
}

std::size_t GrammarPrinter::index_for(std::uint32_t rule) {
  if (rule >= _visits.size()) _visits.resize(_image.rules.size());
  auto& visit = _visits[rule];
  if (visit.entry != kNoImage) return visit.entry;
  const ImageRuleDesc& r = *_image.rules[rule];
  std::string name;
  if (r.anonymous) {
    name = "$" + std::to_string(_synth++);
  } else {
    name = std::string(r.name);
    if (_names.contains(name)) name = std::string(r.qualified);
    if (_names.contains(name)) name = "::" + std::string(r.qualified);
  }
  // A numbered suffix belongs only to the generated name of a repeated rule.
  if (const auto [at, fresh] = _names.try_emplace(name, 1); !fresh)
    name += "#" + std::to_string(++at->second);
  visit.entry = static_cast<std::uint32_t>(_entries.size());
  _entries.push_back(
      {.imageRule = rule, .name = std::move(name), .dependencies = {}});
  return visit.entry;
}

const std::string& GrammarPrinter::reference_name(std::uint32_t rule) {
  const auto target = index_for(rule);
  auto& caller = _visits[rule].caller;
  if (_current != kNoImage && caller != _current) {
    caller = _current;
    _entries[_current].dependencies.push_back(target);
  }
  return _entries[target].name;
}

void GrammarPrinter::name_list(std::string& out, ImageRules rules) {
  for (std::size_t i = 0; i < rules.size(); ++i) {
    if (i != 0) out += ", ";
    refer(out, _image.rule(*rules[i]));
  }
}

void GrammarPrinter::trivia(std::string& out, const ImageTrivia& scope) {
  if (!scope.ignored.empty()) {
    out += " skip ";
    name_list(out, scope.ignored);
  }
  if (!scope.hidden.empty()) {
    out += " hidden ";
    name_list(out, scope.hidden);
  }
}

GrammarPrinter::Prec GrammarPrinter::prec(ImageId id) const {
  for (;;) {
    const ImageNode& n = _image.nodes[id];
    switch (n.kind) {
      case ImageKind::seq:
        return Prec::Sequence;
      case ImageKind::choice:
        return n.count == 2 && printed_by_next(n, 0) ? Prec::Item
                                                     : Prec::Choice;
      case ImageKind::notOf:
      case ImageKind::andOf:
      case ImageKind::create:
      case ImageKind::nest:
      case ImageKind::assign:
      case ImageKind::append:
      case ImageKind::flag:
        return Prec::Prefix;
      case ImageKind::doc:
      case ImageKind::trigger:
        id = _image.children[n.first];
        break;
      default:
        return Prec::Item;
    }
  }
}

detail::Descent<void> GrammarPrinter::item(std::string& out, ImageId id,
                                           Prec here) {
  const bool need = prec(id) < here;
  if (need) out += '(';
  co_await emit(out, id);
  if (need) out += ')';
}

bool GrammarPrinter::printed_by_next(const ImageNode& n,
                                     std::uint32_t arm) const {
  if (arm + 1 >= n.count) return false;
  const ImageNode& next = _image.nodes[_image.children[n.first + arm + 1]];
  return next.kind == ImageKind::implied &&
         _image.children[next.first] == _image.children[n.first + arm];
}

detail::Descent<void> GrammarPrinter::emit_lit(std::string& out,
                                               const ImageNode& n) {
  const bool expression = n.count != 0;
  const bool guarded = expression || _image.wordGuarded(n);
  hold(out, cursiv::quote(n.text, guarded ? '"' : '\''));
  if (n.flags & kLitFolded) out += '~';
  if (!expression) co_return;

  const auto id = _image.children[n.first];
  const auto& guard = _image.nodes[id];
  if (guard.kind != ImageKind::notOf ||
      _image.nodes[_image.children[guard.first]].kind != ImageKind::cpset) {
    out += "\\b(";
    co_await emit(out, id);
    out += ')';
    co_return;
  }
  const auto bound =
      _image.nodes[_image.children[guard.first]].characterClass();
  if (bound != _image.bound) {
    out += "\\b";
    hold(out, class_text(bound));
  }
}

detail::Descent<void> GrammarPrinter::emit_choice(std::string& out,
                                                  const ImageNode& n,
                                                  bool top) {
  bool first = true;
  for (std::uint32_t arm = 0; arm < n.count; ++arm) {
    if (printed_by_next(n, arm)) continue;
    if (!first) {
      out += " | ";
      if (top) _held.push_back(out.size() - 1);
    }
    first = false;
    co_await item(out, _image.children[n.first + arm], Prec::Sequence);
  }
}

detail::Descent<void> GrammarPrinter::emit_repeat(std::string& out,
                                                  const ImageNode& n) {
  if (const ImageId child = _image.children[n.first];
      _image.nodes[child].kind == ImageKind::repeat) {
    out += '(';
    co_await emit(out, child);
    out += ')';
  } else {
    co_await item(out, child, Prec::Item);
  }
  if (n.m == 0 && n.n == detail::kUnbounded)
    out += '*';
  else if (n.m == 1 && n.n == detail::kUnbounded)
    out += '+';
  else if (n.m == 0 && n.n == 1)
    out += '?';
  else {
    out += '{';
    out += std::to_string(n.m);
    if (n.m != n.n) {
      out += ',';
      if (n.n != detail::kUnbounded) out += std::to_string(n.n);
    }
    out += '}';
  }
}

detail::Descent<void> GrammarPrinter::emit_write(std::string& out,
                                                 const ImageNode& n,
                                                 std::string_view op) {
  out += n.text;
  if (!n.text2.empty()) {
    out += '[';
    out += n.text2;
    out += ']';
  }
  out += op;
  const ImageId child = _image.children[n.first];
  // A created payload brackets as a whole -- `m=({T} a b)` -- because the
  // create would otherwise read as absorbing past the assignment.
  co_await item(out, child,
                _image.nodes[child].kind == ImageKind::create ? Prec::Item
                                                              : Prec::Prefix);
}

detail::Descent<void> GrammarPrinter::emit(std::string& out, ImageId id,
                                           bool top) {
  const ImageNode n = _image.nodes[id];
  const auto child = [&](std::uint32_t i) {
    return _image.children[n.first + i];
  };
  switch (n.kind) {
    case ImageKind::epsilon:
    case ImageKind::commit:
      co_return;
    case ImageKind::lit:
      co_await emit_lit(out, n);
      co_return;
    case ImageKind::doc:
      out += "/** ";
      one_line(out, n.text);
      out += " */ ";
      co_await emit(out, child(0), top);
      co_return;
    case ImageKind::cpset:
      hold(out, class_text(n.characterClass()));
      co_return;
    case ImageKind::byte:
      out += "\\C";
      co_return;
    case ImageKind::eof:
      out += "!.";
      co_return;
    case ImageKind::indent:
      out += "indent";
      co_return;
    case ImageKind::dedent:
      out += "dedent";
      co_return;
    case ImageKind::gapHas:
      if (n.flags & kGapLine) {
        out += "gap::line";
        co_return;
      }
      out += "gap::has(";
      break;
    case ImageKind::gapIs:
      if (_image.nodes[child(0)].kind == ImageKind::epsilon) {
        out += "gap::none";
        co_return;
      }
      out += "gap::is(";
      break;
    case ImageKind::implied:
    case ImageKind::through:
      out += n.kind == ImageKind::implied ? "implied(" : "through(";
      break;
    case ImageKind::mark:
      out += "mark<";
      out += n.text;
      out += ">(";
      break;
    case ImageKind::scan:
    case ImageKind::same:
      out += n.kind == ImageKind::scan ? "scan<" : "same<";
      out += n.text;
      out += '>';
      co_return;
    case ImageKind::seq:
      // A create takes the rest of its sequence, so `{T} a b` needs no
      // brackets; one in mid-sequence is bracketed whole: `x ({T} a b) c`.
      for (std::uint32_t i = 0; i < n.count; ++i) {
        if (i != 0) out += ' ';
        co_await item(
            out, child(i),
            _image.nodes[child(i)].kind == ImageKind::create && i + 1 != n.count
                ? Prec::Item
                : Prec::Sequence);
      }
      co_return;
    case ImageKind::choice:
      co_await emit_choice(out, n, top);
      co_return;
    case ImageKind::unordered:
      out += "unordered(";
      break;
    case ImageKind::repeat:
      co_await emit_repeat(out, n);
      co_return;
    case ImageKind::notOf:
    case ImageKind::andOf:
      out += n.kind == ImageKind::notOf ? '!' : '&';
      co_await item(out, child(0), Prec::Prefix);
      co_return;
    case ImageKind::trigger:
      co_await emit(out, child(0), top);
      co_return;
    case ImageKind::ref:
      refer(out, n.a);
      co_return;
    case ImageKind::create:
      out += '{';
      out += n.text;
      out += "} ";
      co_await item(out, child(0), Prec::Sequence);
      co_return;
    case ImageKind::nest:
      out += '{';
      out += n.text;
      out += '.';
      out += n.text2;
      out += "=} ";
      co_await item(out, child(0), Prec::Item);
      co_return;
    case ImageKind::assign:
      co_await emit_write(out, n, "=");
      co_return;
    case ImageKind::append:
      co_await emit_write(out, n, "+=");
      co_return;
    case ImageKind::flag:
      co_await emit_write(out, n, "?=");
      co_return;
    case ImageKind::skip:
      if (n.trivia->ignored.empty() && n.trivia->hidden.empty()) {
        out += "tight(";
      } else {
        // `ignore` and `hide` are variable templates: the chevron form is
        // the one that re-reads as the grammar that produced it.
        out += "skip(ignore<";
        name_list(out, n.trivia->ignored);
        out += ">, hide<";
        name_list(out, n.trivia->hidden);
        out += ">, ";
      }
      break;
  }
  for (std::uint32_t i = 0; i < n.count; ++i) {
    if (i) out += ", ";
    co_await emit(out, child(i));
  }
  out += ')';
}

std::string GrammarPrinter::spell(ImageId node) {
  std::string out;
  descend(emit(out, node));
  return out;
}

// An infix rule prints its node and the three members it writes: nothing else
// in the dump says what it builds.
void GrammarPrinter::infix_line(std::string& out, std::uint32_t rule) {
  const ImageStageDesc& stage = _image.stage(rule);
  out += "infix ";
  out += _entries[index_for(rule)].name;
  out += " returns ";
  out += stage.returns;
  out += '(';
  out += stage.leftRow->member->name;
  out += ", ";
  out += stage.op;
  out += ", ";
  out += stage.rightRow->member->name;
  out += ") on ";
  out += reference_name(_image.rule(*stage.primary));
  out += ": ";
  _head = out.size();
  // A single level prints without `levels(...)`, as it is written.
  if (stage.levels.size() > 1) out += "levels(";
  for (std::uint32_t i = 0; i < stage.levels.size(); ++i) {
    if (i != 0) out += ", ";
    const ImageStageLevelDesc& level = stage.levels[i];
    switch (level.group) {
      case Association::Right:
        out += "right(";
        break;
      case Association::Non:
        out += "nonassoc(";
        break;
      case Association::Prefix:
      case Association::Postfix: {
        // A postfix level names its operand first, as the text reads.
        const bool prefix = level.group == Association::Prefix;
        const std::string_view op = level.ops.front().row->member->name;
        const std::string_view operand = level.operandRow->member->name;
        out += prefix ? "prefix " : "postfix ";
        out += level.climbRow->name;
        out += '(';
        out += prefix ? op : operand;
        out += ", ";
        out += prefix ? operand : op;
        out += ")(";
        break;
      }
      default:
        out += "left(";
    }
    for (std::uint32_t op = 0; op < level.ops.size(); ++op) {
      if (op != 0) out += " | ";
      const ImageId id = _image.node(*level.ops[op].op);
      descend(item(out, id, Prec::Sequence));
    }
    out += ')';
  }
  if (stage.levels.size() > 1) out += ')';
  out += ';';
}

void GrammarPrinter::line(std::string& out, std::uint32_t rule) {
  const ImageStageDesc& stage = _image.stage(rule);
  if (stage.kind == ImageRuleKind::infix) {
    infix_line(out, rule);
    return;
  }
  if (stage.kind == ImageRuleKind::terminal)
    out += "terminal ";
  else if (stage.kind == ImageRuleKind::data)
    out += "data ";
  out += _entries[index_for(rule)].name;
  if (!stage.returns.empty()) {
    out += " returns ";
    out += stage.returns;
  }
  out += ": ";
  _head = out.size();
  descend(emit(out, _image.node(*stage.body), true));
  out += ';';
}

GrammarDump GrammarPrinter::dump(std::size_t width) && {
  index_for(0);
  std::string text;
  std::string printed = "grammar ";
  printed += _image.name;
  trivia(printed, _image.trivia);
  printed += " word ";
  hold(printed, class_text(_image.bound));
  printed += ';';
  fold(text, printed, width);
  for (std::uint32_t i = 0; i < _entries.size(); ++i) {
    printed = i == 0 ? "entry " : "";
    _held.clear();
    _current = i;
    line(printed, _entries[i].imageRule);
    _entries[i].begin = text.size();
    fold(text, printed, width);
    _entries[i].size = text.size() - 1 - _entries[i].begin;
  }
  return {std::move(text), std::move(_entries)};
}

}  // namespace cursiv::engine::gen
