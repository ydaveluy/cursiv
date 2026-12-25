#include "cursiv/RecoveryLane.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <sstream>
#include <system_error>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/DefaultParserErrorMessageProvider.hpp"
#include "cursiv/syntax-tree/Cst.hpp"

namespace cursiv::test {

namespace {

constexpr std::string_view kKind[] = {"ins", "del",  "rep",
                                      "eof", "conv", "bnd"};

constexpr std::string_view kMutations = " \t\n{}[]()<>,;:=+-*/\"'@0123abcXY";

constexpr std::string_view kRepaired = "a repaired text";

// What a repair expected: a terminal's spelling, or its name.
std::string_view expected_name(const Grammar& grammar, ElementId e) {
  if (e == kNoElement) return "?";
  const auto spellings = grammar.terminalSpellings(e);
  if (spellings.size() == 1) return spellings.front();
  const std::string_view name = grammar.terminalName(e);
  return name.empty() ? "?" : name;
}

// Whether a tree reaches the last byte of its text. Blanks leave no record.
bool covers(const Cst& cst, std::string_view text) {
  TextOffset reach = 0;
  for (NodeId i = 0; i < cst.size(); ++i) reach = std::max(reach, cst[i].end);
  return std::ranges::all_of(text.substr(reach), [](char c) {
    return static_cast<unsigned char>(c) <= ' ';
  });
}

// The tokens of the repaired text that the valid one does not have.
std::size_t invented(const RepairedText& text, const RepairedText& valid) {
  std::map<std::string_view, std::size_t> left;
  for (const std::string& token : valid.tokens) ++left[token];
  std::size_t count = 0;
  for (const std::string& token : text.tokens) {
    std::size_t& rest = left[token];
    if (rest == 0)
      ++count;
    else
      --rest;
  }
  return count;
}

// What `--write` cannot accept of a broken text.
std::string repair_fault(const RepairedText& text, const RepairedText& valid) {
  if (!text.recovered) return "a break with nothing said about it";
  if (!text.covered) return "the tree does not reach the last byte";
  if (invented(text, valid) > 4) return "a repair that guesses its tokens";
  if (text.tokens.size() * 2 < valid.tokens.size())
    return "a repair that loses half the tokens";
  return {};
}

// The documents beside `valid` with its extension, by name.
std::vector<std::string> broken_documents(const std::string& folder,
                                          std::string_view valid) {
  std::vector<std::string> names;
  std::error_code error;
  for (std::filesystem::directory_iterator it(folder, error), end;
       !error && it != end; it.increment(error)) {
    const std::filesystem::path name = it->path().filename();
    if (name.extension() == std::filesystem::path(valid).extension() &&
        name != valid)
      names.push_back(name.string());
  }
  std::ranges::sort(names);
  return names;
}

std::string mutation(std::string_view change, std::size_t at, char byte) {
  char shown[8];
  std::snprintf(shown, sizeof shown, byte > ' ' ? "%c" : "x%02x",
                static_cast<unsigned char>(byte));
  return std::string(change) + "@" + std::to_string(at) + ":" + shown;
}

// Written beside the reference, then renamed over it: a write that fails leaves
// the reference as it was.
bool replace_file(const std::string& path, const std::string& text) {
  const std::string written = path + ".tmp";
  std::FILE* const file = std::fopen(written.c_str(), "wb");
  bool whole = file != nullptr;
  if (whole) {
    whole = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    whole = std::fclose(file) == 0 && whole;
  }
  std::error_code error;
  if (whole) std::filesystem::rename(written, path, error);
  if (whole && !error) return true;
  std::filesystem::remove(written, error);
  return false;
}

}  // namespace

RepairedText detail::repaired(const Grammar& grammar, const ParseResult& result,
                              std::string_view text) {
  const Cst& cst = result.cst();
  RepairedText out;
  out.accepted = cst.accepted();
  out.recovered = cst.recovered();
  out.covered = covers(cst, text);
  for (NodeId i = 0; i < cst.size(); ++i) {
    const CstNode& n = cst[i];
    if (n.subtreeSize != 1) continue;
    if (skipped_leaf(n))
      out.skipped.emplace_back(n.begin, n.end);
    else if (!n.isHidden())
      out.tokens.emplace_back(cst.text(n));
  }
  const DefaultParserErrorMessageProvider words;
  for (const ParseDiagnostic& d : result.diagnostics)
    out.diagnostics.push_back(std::string(kKind[static_cast<int>(d.kind)]) +
                              ":" +
                              std::string(expected_name(grammar, d.element)) +
                              "@" + std::to_string(d.begin) + "<" +
                              words.buildMessage(grammar, d, text) + ">");
  return out;
}

std::string detail::reference_row(std::string_view name,
                                  const RepairedText& text,
                                  const RepairedText& valid) {
  std::string row(name);
  row += "\tacc=" + std::to_string(int(text.accepted)) +
         " cov=" + std::to_string(int(text.covered)) +
         " rec=" + std::to_string(int(text.recovered)) +
         " tok=" + std::to_string(text.tokens.size()) + "/" +
         std::to_string(valid.tokens.size()) +
         " inv=" + std::to_string(invented(text, valid));
  for (const auto& [begin, end] : text.skipped)
    row += " [" + std::to_string(begin) + "," + std::to_string(end) + ")";
  for (const std::string& d : text.diagnostics) row += " " + d;
  return row + "\n";
}

void detail::check_reference(const std::string& folder, const std::string& rows,
                             bool write, const std::source_location& at) {
  const std::string path = folder + "/REFERENCE.txt";
  if (write) {
    expectedFunction(replace_file(path, rows) ? "written" : "not written",
                     "written", path, at);
    return;
  }
  const auto lines = [](const std::string& text) {
    std::vector<std::string> out;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) out.push_back(line);
    return out;
  };
  const auto got = lines(rows), want = lines(readFile(path));
  std::string moved;
  for (std::size_t i = 0; i < std::max(got.size(), want.size()); ++i) {
    const std::string empty, &a = i < got.size() ? got[i] : empty,
                             &b = i < want.size() ? want[i] : empty;
    if (a != b) moved += "\n  got  " + a + "\n  want " + b;
  }
  expectedFunction(
      moved.empty() ? "the reference" : "other repairs", "the reference",
      path + " (run with --write to accept the new repairs)" + moved, at);
}

RepairedText repairedText(const Parser& parser, std::string_view text,
                          const std::source_location& at) {
  return detail::repaired(parser.getGrammar(),
                          expectValidTree(parser, text, {}, at), text);
}

void expectRepairs(const Parser& parser, const std::string& folder,
                   std::string_view validName, bool write,
                   const std::source_location& at) {
  const auto read = [&](std::string_view name) {
    return readFile(folder + "/" + std::string(name));
  };
  const std::string validText = read(validName);
  const RepairedText valid = repairedText(parser, validText, at);
  std::string rows = detail::reference_row(validName, valid, valid);
  const auto broken = broken_documents(folder, validName);
  expectedFunction(broken.empty() ? "none" : "some", "some",
                   "broken documents in " + folder, at);
  if (broken.empty()) return;
  for (const std::string& name : broken) {
    const RepairedText text = repairedText(parser, read(name), at);
    rows += detail::reference_row(name, text, valid);
    const std::string fault = repair_fault(text, valid);
    expectedFunction(fault.empty() ? kRepaired : fault, kRepaired, name, at);
  }
  detail::check_reference(folder, rows, write, at);
  mutationOracle(parser, validText, at);
}

void mutationOracle(const Parser& parser, std::string_view text,
                    const std::source_location& at) {
  const ParseResult valid = parser.parse(text, kNoCancel);
  const bool clean = valid.cst().accepted() && !valid.cst().recovered();
  expectedFunction(clean ? "clean" : "not clean", "clean", "the valid text",
                   at);
  if (!clean) return;
  const auto judge = [&](const std::string& mutated, const std::string& name) {
    const ParseResult result = parser.parse(mutated, kNoCancel);
    std::string fault = result.cst().accepted()
                            ? detail::tree_fault(result, mutated)
                            : "a refused text";
    if (fault.empty() && !covers(result.cst(), mutated))
      fault = "the tree does not reach the last byte";
    expectedFunction(fault.empty() ? kRepaired : fault, kRepaired, name, at);
  };
  for (std::size_t pos = 0; pos <= text.size(); ++pos) {
    std::string mutated(text);
    mutated.insert(pos, 1, ' ');
    for (const char c : kMutations) {
      mutated[pos] = c;
      judge(mutated, mutation("ins", pos, c));
    }
    if (pos == text.size()) break;
    mutated.erase(pos, 2);
    judge(mutated, mutation("del", pos, text[pos]));
    mutated.insert(pos, 1, ' ');
    for (const char c : kMutations) {
      mutated[pos] = c;
      if (c != text[pos]) judge(mutated, mutation("rep", pos, c));
    }
  }
}

}  // namespace cursiv::test
