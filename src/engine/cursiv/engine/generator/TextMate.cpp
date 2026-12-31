#include "cursiv/engine/generator/TextMate.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/engine/generator/GrammarPrinter.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/parser/Pack.hpp"
#include "cursiv/grammar/word_final_in.hpp"
#include "cursiv/text/ClassRanges.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeRange.hpp"
#include "cursiv/text/unicode/UnicodeRanges.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/Utf8.hpp"

namespace cursiv::engine::gen {

namespace {

std::size_t keyword_length(std::string_view text) {
  std::size_t length = 0;
  bool letter = false;
  while (!text.empty()) {
    std::size_t width = 0;
    const char32_t cp = scalarAt(text.data(), text.size(), width);
    letter = letter || unicode::within(unicode::kL, std::size(unicode::kL), cp);
    ++length;
    text.remove_prefix(width ? width : 1);
  }
  return letter ? length : 0;
}

// One Oniguruma character class for the grammar's word continuations.
std::string word_class(const ImageClassDesc& bound) {
  std::string out = bound.complement ? "[^" : "[";
  for (unsigned i = 0; i < std::size(unicode::detail::kNames); ++i)
    if ((bound.props >> i) & 1) {
      out += "\\p{";
      out += unicode::detail::kNames[i];
      out += '}';
    }
  append_class_ranges(out, detail::ClassRanges::of(bound.scalars).r,
                      R"([]\-^&)");
  if (out == "[") return {};
  if (out == "[^") return R"([\s\S])";
  return out + ']';
}

constexpr unsigned char ascii_lower(char c) {
  const auto b = static_cast<unsigned char>(c);
  return b >= 'A' && b <= 'Z' ? static_cast<unsigned char>(b - 'A' + 'a') : b;
}

// Dictionary order of the bytes: letter case only decides between words that
// are otherwise equal, the lowercase one first.
bool dictionary_before(std::string_view a, std::string_view b) {
  const auto order = std::lexicographical_compare_three_way(
      a.begin(), a.end(), b.begin(), b.end(),
      [](char x, char y) { return ascii_lower(x) <=> ascii_lower(y); });
  return order == 0 ? b < a : order < 0;
}

// Each folded scalar matches exactly the cases admitted by the lexer.
void append_word(std::string& out, GrammarWord word) {
  constexpr std::string_view kSpecial = R"(.*+?^${}()|[]\)";
  while (!word.text.empty()) {
    std::size_t width;
    const char32_t cp = scalarAt(word.text.data(), word.text.size(), width);
    const auto unit = word.text.substr(0, width ? width : 1);
    if (word.folded && cp != kNoScalar && detail::has_other_case(cp)) {
      out += '[';
      out += unit;
      detail::for_each_other_case(
          cp, [&](char32_t other) { appendScalar(out, other); });
      out += ']';
    } else {
      if (kSpecial.find(unit.front()) != std::string_view::npos) out += '\\';
      out += unit;
    }
    word.text.remove_prefix(unit.size());
  }
}

// The path keys contain only ASCII letters, written directly or as Unicode
// escapes.
bool key_names(std::string_view key, std::string_view word) {
  for (const char wanted : word) {
    if (key.starts_with("\\u")) {
      if (key.size() < 6) return false;
      unsigned value;
      const char* end = key.data() + 6;
      const auto [at, ec] = std::from_chars(key.data() + 2, end, value, 16);
      if (ec != std::errc{} || at != end ||
          value != static_cast<unsigned char>(wanted))
        return false;
      key.remove_prefix(6);
    } else {
      if (key.empty() || key.front() != wanted) return false;
      key.remove_prefix(1);
    }
  }
  return key.empty();
}

}  // namespace

std::vector<GrammarWord> textmate_keywords(const Cfg& cfg,
                                           const Packed& packed) {
  std::vector<bool> shifted(cfg.terminals.size());
  for (const PackedState& state : packed.stacked())
    for (const PackedAction& action : state.actions)
      if (action.kind == PackedAction::Kind::shift)
        shifted[action.terminal] = true;
  std::vector<GrammarWord> out;
  for (std::size_t t = 0; t < cfg.terminals.size(); ++t) {
    const Terminal& terminal = cfg.terminals[t];
    if (shifted[t] && terminal.trivia == Trivia::none)
      terminal.each_word([&](const GrammarWord& word) { out.push_back(word); });
  }
  return out;
}

std::string textmate_keyword_match(std::vector<GrammarWord> words,
                                   const ImageClassDesc& bound) {
  std::vector<std::pair<std::size_t, GrammarWord>> ranked;
  ranked.reserve(words.size());
  for (const auto& word : words)
    if (auto length = keyword_length(word.text))
      ranked.emplace_back(length, word);
  std::ranges::sort(ranked, [](const auto& a, const auto& b) {
    return a.first != b.first ? a.first > b.first
                              : dictionary_before(a.second.text, b.second.text);
  });
  // Equal spellings share the broadest case setting.
  words.clear();
  for (const auto& [length, word] : ranked) {
    if (!words.empty() && words.back().text == word.text)
      words.back().folded |= word.folded;
    else
      words.push_back(word);
  }
  // An empty pattern would stop the colouring of every line.
  if (words.empty()) return "(?!)";
  const std::string chars = word_class(bound);
  std::string match = chars.empty() ? "" : "(?<!" + chars + ")";
  match += '(';
  const auto guarded = [&](const GrammarWord& w) {
    return detail::word_final_in(w.text, bound.props, bound.complement,
                                 bound.scalars, w.folded);
  };
  const std::string right = "(?!" + chars + ")";
  for (auto at = words.begin(); at != words.end();) {
    if (at != words.begin()) match += '|';
    const bool guard = guarded(*at);
    const auto next = std::find_if(at + 1, words.end(), [&](const auto& w) {
      return guarded(w) != guard;
    });
    const bool whole = at == words.begin() && next == words.end();
    const bool group = guard && !whole && next - at > 1;
    if (group) match += "(?:";
    for (;;) {
      append_word(match, *at++);
      if (at == next) break;
      match += '|';
    }
    if (group) match += ')';
    if (whole) return guard ? match + ')' + right : match + ')';
    if (guard) match += right;
  }
  return match + ')';
}

std::optional<std::string> with_keyword_match(std::string_view json,
                                              std::string_view match) {
  constexpr std::array<std::string_view, 3> kPath = {"repository", "keywords",
                                                     "match"};
  if (!detail::utf8_well_formed(json, kNoCancel)) return std::nullopt;
  std::size_t at = 0;
  // The end of the string that begins at `at`, past its closing quote.
  const auto string_end = [&]() -> std::optional<std::size_t> {
    for (std::size_t end = at + 1; end < json.size(); ++end) {
      const auto c = static_cast<unsigned char>(json[end]);
      if (c == '"') return end + 1;
      if (c < 0x20) return std::nullopt;
      if (c != '\\' || ++end == json.size()) continue;
      if (json[end] != 'u') {
        if (std::string_view(R"("\/bfnrt)").find(json[end]) ==
            std::string_view::npos)
          return std::nullopt;
      } else if (json.size() - end < 5 ||
                 !std::ranges::all_of(
                     json.substr(end + 1, 4),
                     [](char x) {
                       return std::isxdigit(static_cast<unsigned char>(x)) != 0;
                     })) {
        return std::nullopt;
      } else {
        end += 4;
      }
    }
    return std::nullopt;
  };
  // The end of the number or word that begins at `at`.
  const auto scalar_end = [&]() -> std::optional<std::size_t> {
    for (const std::string_view word : {"true", "false", "null"})
      if (json.substr(at).starts_with(word)) return at + word.size();
    std::size_t end = at + (json[at] == '-' ? 1 : 0);
    const auto digits = [&] {
      const std::size_t from = end;
      while (end < json.size() && json[end] >= '0' && json[end] <= '9') ++end;
      return end != from;
    };
    if (end < json.size() && json[end] == '0')
      ++end;
    else if (!digits())
      return std::nullopt;
    if (end < json.size() && json[end] == '.' && (++end, !digits()))
      return std::nullopt;
    if (end < json.size() && (json[end] == 'e' || json[end] == 'E')) {
      if (++end < json.size() && (json[end] == '+' || json[end] == '-')) ++end;
      if (!digits()) return std::nullopt;
    }
    return end;
  };
  // Each object or array still open: its closing byte, and whether it lies on
  // `kPath`. `key` names the member being read, `want` what comes next; right
  // after an opening byte, its closing one.
  std::vector<std::pair<char, bool>> open;
  std::string_view key;
  std::optional<std::pair<std::size_t, std::size_t>> found;
  enum class Want : std::uint8_t { value, key, colon, next } want = Want::value;
  bool opened = false;
  while ((at = json.find_first_not_of(" \t\n\r", at)) !=
         std::string_view::npos) {
    const char c = json[at];
    const bool first = std::exchange(opened, false);
    if (want == Want::colon) {
      if (c != ':') return std::nullopt;
      want = Want::value;
      ++at;
    } else if (want == Want::next || (first && c == open.back().first)) {
      if (open.empty()) return std::nullopt;
      if (c == ',' && !first) {
        want = open.back().first == '}' ? Want::key : Want::value;
      } else if (c == open.back().first) {
        open.pop_back();
        want = Want::next;
      } else {
        return std::nullopt;
      }
      ++at;
    } else if (want == Want::key) {
      const auto end = c == '"' ? string_end() : std::nullopt;
      if (!end.has_value()) return std::nullopt;
      key = json.substr(at + 1, *end - at - 2);
      // A key that repeats on the path hides what the earlier one held.
      if (open.size() <= kPath.size() && open.back().second &&
          key_names(key, kPath[open.size() - 1]))
        found.reset();
      want = Want::colon;
      at = *end;
    } else if (c == '{' || c == '[') {
      open.emplace_back(
          c == '{' ? '}' : ']',
          c == '{' && (open.empty() ||
                       (open.size() < kPath.size() && open.back().second &&
                        key_names(key, kPath[open.size() - 1]))));
      want = c == '{' ? Want::key : Want::value;
      opened = true;
      ++at;
    } else {
      const auto end = c == '"' ? string_end() : scalar_end();
      if (!end.has_value()) return std::nullopt;
      if (c == '"' && open.size() == kPath.size() && open.back().second &&
          key_names(key, kPath.back()))
        found = {at, *end};
      want = Want::next;
      at = *end;
    }
  }
  if (!open.empty() || want != Want::next || !found) return std::nullopt;
  std::string out(json.substr(0, found->first));
  out += JsonValue(match).toJsonString();
  out += json.substr(found->second);
  return out;
}

}  // namespace cursiv::engine::gen
