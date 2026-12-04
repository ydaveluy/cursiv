#pragma once

#include <algorithm>
#include <array>
#include <string_view>
#include <type_traits>
#include <utility>

namespace cursiv::type_name_detail {
// A separate scope keeps GCC from abbreviating nested cursiv::detail names.
template <class T>
constexpr std::string_view signature() {
#if defined(__clang__) || defined(__GNUC__)
  return __PRETTY_FUNCTION__;
#else
  return "?";
#endif
}
}  // namespace cursiv::type_name_detail

// How a thing with no identifier of its own is named: from reflection where
// there is one, else from the compiler's signature, cut to its last component.

namespace cursiv::detail {

// Compiler-rendered C++ literals may contain delimiters that belong to the
// value, not the surrounding type. MSVC also quotes unnamed scopes between
// a backtick and an apostrophe.
constexpr std::size_t cpp_literal_end(std::string_view s, std::size_t at) {
  if (at >= s.size() || (s[at] != '\'' && s[at] != '"' && s[at] != '`')) return at;
  const char quote = s[at] == '`' ? '\'' : s[at];
  ++at;
  while (at < s.size()) {
    const char ch = s[at++];
    if (ch == quote) break;
    if (ch == '\\' && at < s.size()) ++at;
  }
  return at;
}

// None has an identifier to reflect on and the two compilers disagree on the
// pretty form, so the portable spelling is written out. Anything not listed
// answers empty and falls through to the pretty split.
template <class T>
consteval std::string_view fundamental_name() {
  using U = std::remove_cv_t<T>;
  if constexpr (std::is_same_v<U, void>)
    return "void";
  else if constexpr (std::is_same_v<U, bool>)
    return "bool";
  else if constexpr (std::is_same_v<U, char>)
    return "char";
  else if constexpr (std::is_same_v<U, signed char>)
    return "signed char";
  else if constexpr (std::is_same_v<U, unsigned char>)
    return "unsigned char";
  else if constexpr (std::is_same_v<U, char8_t>)
    return "char8_t";
  else if constexpr (std::is_same_v<U, char16_t>)
    return "char16_t";
  else if constexpr (std::is_same_v<U, char32_t>)
    return "char32_t";
  else if constexpr (std::is_same_v<U, wchar_t>)
    return "wchar_t";
  else if constexpr (std::is_same_v<U, short>)
    return "short";
  else if constexpr (std::is_same_v<U, unsigned short>)
    return "unsigned short";
  else if constexpr (std::is_same_v<U, int>)
    return "int";
  else if constexpr (std::is_same_v<U, unsigned int>)
    return "unsigned int";
  else if constexpr (std::is_same_v<U, long>)
    return "long";
  else if constexpr (std::is_same_v<U, unsigned long>)
    return "unsigned long";
  else if constexpr (std::is_same_v<U, long long>)
    return "long long";
  else if constexpr (std::is_same_v<U, unsigned long long>)
    return "unsigned long long";
  else if constexpr (std::is_same_v<U, float>)
    return "float";
  else if constexpr (std::is_same_v<U, double>)
    return "double";
  else if constexpr (std::is_same_v<U, long double>)
    return "long double";
  else if constexpr (std::is_same_v<U, std::nullptr_t>)
    return "nullptr_t";
  else
    return {};
}

// What follows `prefix` in the compiler's rendering, up to the `;` before the
// next template parameter or, when there is none, the closing `]`. One function
// for both compilers and for both a type and a member: only the prefix differs.
constexpr std::string_view after(std::string_view pretty,
                                 std::string_view prefix) {
  // Manual loops on purpose: g++ at -O3 constant-folds `string_view::find` over
  // `__PRETTY_FUNCTION__` to npos even when the character is present.
  std::size_t at = std::string_view::npos;
  for (std::size_t i = 0; i + prefix.size() <= pretty.size(); ++i) {
    std::size_t j = 0;
    while (j < prefix.size() && pretty[i + j] == prefix[j]) ++j;
    if (j == prefix.size()) {
      at = i;
      break;
    }
  }
  if (at == std::string_view::npos) return pretty;
  const std::string_view rest = pretty.substr(at + prefix.size());
  std::size_t end = rest.size();
  for (std::size_t i = 0; i < rest.size(); ++i) {
    if (const auto quoted = cpp_literal_end(rest, i); quoted != i) {
      i = quoted - 1;
      continue;
    }
    if (rest[i] == ';') {
      end = i;
      break;
    }
  }
  if (end == rest.size() && end > 0) end = rest.size() - 1;  // the closing ']'
  return rest.substr(0, end);
}

#if defined(_MSC_VER) && !defined(__clang__)
// __FUNCSIG__ spells the specialization as function<argument>(void), even
// when the argument or the return type contains other template arguments.
constexpr std::string_view msvc_template_argument(std::string_view sig,
                                                  std::string_view function) {
  auto rest = sig.substr(sig.find(function));
  rest.remove_prefix(function.size());
  return rest.substr(0, rest.rfind(">(void)"));
}
#endif

template <class T>
constexpr std::string_view raw_type_name() {
#if defined(__clang__)
  return after(type_name_detail::signature<T>(), "[T = ");
#elif defined(__GNUC__)
  return after(type_name_detail::signature<T>(), "[with T = ");
#elif defined(_MSC_VER)
  auto name = msvc_template_argument(__FUNCSIG__, "raw_type_name<");
  constexpr std::string_view tags[] = {"class ", "struct ", "enum ", "union "};
  for (const auto tag : tags) {
    if (name.starts_with(tag)) return name.substr(tag.size());
  }
  return name;
#else
  return "?";
#endif
}

template <auto P>
constexpr std::string_view raw_member_name() {
#if defined(__clang__)
  return after(__PRETTY_FUNCTION__, "[P = ");
#elif defined(__GNUC__)
  return after(__PRETTY_FUNCTION__, "[with auto P = ");
#elif defined(_MSC_VER)
  return msvc_template_argument(__FUNCSIG__, "raw_member_name<");
#else
  return "?";
#endif
}

template <auto E>
constexpr std::string_view raw_enum_name() {
#if defined(__clang__)
  return after(__PRETTY_FUNCTION__, "[E = ");
#elif defined(__GNUC__)
  return after(__PRETTY_FUNCTION__, "[with auto E = ");
#elif defined(_MSC_VER)
  return msvc_template_argument(__FUNCSIG__, "raw_enum_name<");
#else
  return "?";
#endif
}

// A byte past ASCII belongs to a letter of the name, as `Été` spells one.
constexpr bool is_identifier(std::string_view s) {
  const auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           static_cast<unsigned char>(c) >= 0x80;
  };
  if (s.empty() || !letter(s[0])) return false;
  return std::ranges::all_of(
      s, [&](char c) { return letter(c) || (c >= '0' && c <= '9'); });
}

// The values probed for an enumerator's name: a few negatives, and enough
// positives for the single-bit flags. Of two enumerators with one value, only
// the first is named.
#ifndef CURSIV_ENUM_PROBE_MIN
#define CURSIV_ENUM_PROBE_MIN (-64)
#endif
#ifndef CURSIV_ENUM_PROBE_MAX
#define CURSIV_ENUM_PROBE_MAX 512
#endif
inline constexpr int kEnumProbeMin = CURSIV_ENUM_PROBE_MIN;
inline constexpr int kEnumProbeMax = CURSIV_ENUM_PROBE_MAX;
static_assert(kEnumProbeMin <= 0 && kEnumProbeMax > 0,
              "the enum probe window spans zero");
using enum_probes =
    std::make_integer_sequence<int, kEnumProbeMax - kEnumProbeMin>;

// The last `::`-separated component, ignoring anything inside <> so a template
// argument's own qualification cannot confuse the split.
constexpr std::string_view last_component(std::string_view full) {
  int depth = 0;
  std::size_t last = 0;
  for (std::size_t i = 0; i + 1 < full.size(); ++i) {
    if (const auto quoted = cpp_literal_end(full, i); quoted != i) {
      i = quoted - 1;
      continue;
    }
    if (full[i] == '<')
      ++depth;
    else if (full[i] == '>')
      --depth;
    else if (depth == 0 && full[i] == ':' && full[i + 1] == ':')
      last = i + 2;
  }
  return full.substr(last);
}

// The identifier alone. A specialisation answers its template's name, the two
// compilers spelling an argument list differently, and g++ can append an
// `@`-suffixed attachment that is not part of the name.
constexpr std::string_view without_decorations(std::string_view name) {
  for (std::size_t i = 0; i < name.size(); ++i)
    if (name[i] == '<' || name[i] == '@') return name.substr(0, i);
  return name;
}

// An enumerator renders as its name, a value without one as a cast --
// `(Mode)7`, or `((anonymous namespace)::Mode)7`. Only a plain identifier is a
// name.
template <auto E>
constexpr bool is_enumerator() {
  return is_identifier(without_decorations(last_component(raw_enum_name<E>())));
}

// The identifier copied into storage of its own length: a view into the
// pretty string would keep the whole of it alive in the binary.
template <const std::string_view& V>
struct name_store {
  static constexpr auto chars = [] {
    std::array<char, V.size()> a{};
    for (std::size_t i = 0; i < V.size(); ++i) a[i] = V[i];
    return a;
  }();
  static constexpr std::string_view view{chars.data(), chars.size()};
};

template <class T>
consteval std::string_view type_name_view() {
  if constexpr (!fundamental_name<T>().empty())
    return fundamental_name<T>();
  else
    return without_decorations(last_component(raw_type_name<T>()));
}
template <class T>
inline constexpr std::string_view kTypeNameView = type_name_view<T>();

// The one accessor: a fundamental type is spelled by hand, the compilers
// agreeing on the rest.
template <class T>
constexpr std::string_view type_name() {
  return name_store<kTypeNameView<T>>::view;
}

// The name of one probed value, empty when it is not an enumerator.
template <auto E>
constexpr std::string_view enumerator_name() {
  if constexpr (is_enumerator<E>())
    return without_decorations(last_component(raw_enum_name<E>()));
  else
    return {};
}

// The name of the value probed at `I`, empty when it names no enumerator. An
// enumeration with no fixed underlying type holds only the values its
// enumerators span: the others are not probed.
template <class M, int I>
constexpr std::string_view probed_name() {
  if constexpr (
      requires { M{0}; } ||
      requires {
        typename std::integral_constant<M, static_cast<M>(I + kEnumProbeMin)>;
      })
    return enumerator_name<static_cast<M>(I + kEnumProbeMin)>();
  else
    return {};
}

// The enumerator whose name is `text`, or that `same` holds equal to it;
// nothing where none is, or two of different values are. Probing one value
// per index keeps every comparison against a literal.
template <class M, int... I>
constexpr bool find_enumerator(std::string_view text, M& out,
                               std::integer_sequence<int, I...>,
                               bool (*same)(std::string_view, std::string_view) = nullptr) {
  bool found = false;
  bool twice = false;
  const auto take = [&](int value, std::string_view name) {
    if (name.empty() || !(same == nullptr ? name == text : same(name, text))) return;
    twice = twice || (found && static_cast<M>(value) != out);
    out = static_cast<M>(value);
    found = true;
  };
  (take(I + kEnumProbeMin, probed_name<M, I>()), ...);
  return found && !twice;
}
}  // namespace cursiv::detail
