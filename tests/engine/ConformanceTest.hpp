#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <source_location>
#include <string>
#include <string_view>

#include "conformancelr/generated/Suite/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "support/Checks.hpp"

namespace conformance_test {

using ::clean;

// Prefixes select entries of the generated language. Its parser is reused
// across cases, as a language service does across documents.
inline const cursiv::Parser& parser() {
  static const auto instance = tconformance::generated::Suite::createParser();
  return *instance;
}

struct Entry {
  std::string_view prefix;

  std::string source(std::string_view text) const {
    return std::string(prefix) + std::string(text);
  }
};

// What a repair did, its place in the text behind the prefix, and the token it
// inserted where a case names it.
struct Edit {
  cursiv::DiagnosticKind kind;
  std::size_t begin;
  std::size_t end;
  std::string_view token = {};
};

// Shows a failed case: the row that wrote it, its text and what was read, each
// diagnostic placed from the end of the prefix.
inline void show(const Entry& entry, std::string_view text,
                 const cursiv::ParseResult& r, const std::source_location& at) {
  std::printf("%s:%u: [%s] accepted=%d value=%d\n", at.file_name(), at.line(),
              entry.source(text.substr(0, 80)).c_str(), int(r.accepted),
              int(r.value != nullptr));
  const int prefix = static_cast<int>(entry.prefix.size());
  for (const auto& d : r.diagnostics)
    std::printf("    kind=%d [%d,%d) %s\n", int(d.kind), int(d.begin) - prefix,
                int(d.end) - prefix, d.message.c_str());
}

// Whether `text` reads whole.
inline void expect(const Entry& entry, std::string_view text, bool want,
                   std::source_location at = std::source_location::current()) {
  const std::string source = entry.source(text);
  const auto r = parser().parse(source, cursiv::kNoCancel);
  const bool ok = want ? clean(r) : !r.accepted || !r.diagnostics.empty();
  if (!ok) show(entry, text, r, at);
  CHECK(ok);
}

template <class T>
bool any(const T&) {
  return true;
}

// `text` takes these edits and no other, and reads as exactly a `T` that
// `check` accepts.
template <class T, class Check = bool (*)(const T&)>
void repaired(const Entry& entry, std::string_view text,
              std::initializer_list<Edit> edits, Check check = any<T>,
              std::source_location at = std::source_location::current()) {
  const std::string source = entry.source(text);
  const auto r = parser().parse(source, cursiv::kNoCancel);
  const auto made = [&](const cursiv::ParseDiagnostic& d, const Edit& e) {
    return d.kind == e.kind && d.begin == entry.prefix.size() + e.begin &&
           d.end == entry.prefix.size() + e.end &&
           (e.token.empty() ||
            std::ranges::equal(parser().getGrammar().terminalSpellings(
                                   static_cast<std::uint16_t>(d.element)),
                               std::initializer_list{e.token}));
  };
  const auto* node = exactly<T>(r);
  const bool ok = r.accepted &&
                  std::ranges::equal(r.diagnostics, edits, made) &&
                  node != nullptr && check(*node);
  if (!ok) show(entry, text, r, at);
  CHECK(ok);
}

// `text` reads whole, as exactly a `T` that `check` accepts.
template <class T, class Check = bool (*)(const T&)>
void tree(const Entry& entry, std::string_view text, Check check = any<T>,
          std::source_location at = std::source_location::current()) {
  repaired<T>(entry, text, {}, check, at);
}

}  // namespace conformance_test
