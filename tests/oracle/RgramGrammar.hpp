// A random grammar over four tokens, `a` to `d`: rules of choices, sequences,
// repetitions, conditions and `skip()` regions. The seed draws it and picks
// the family of features it is drawn in. Its tokens read their own letters or
// words that overlap.
#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "oracle/RgramExpr.hpp"
#include "oracle/RgramWord.hpp"

namespace cursiv {

struct RgramGrammar {
  struct Features {
    bool conditions = true;
    bool ast = false;
    bool regions = false;
    bool closedRegions = false;
    bool commits = false;
    bool optionalRuns = false;
    bool eofChoice = false;
  };

  unsigned seed = 0;
  std::string_view family{};
  Features features{};
  bool overlapping = false;
  // What each token reads, with the separator of lists.
  std::map<char, RgramWord> words{{'a', {.chars = "a"}},
                                  {'b', {.chars = "b"}},
                                  {'c', {.chars = "c"}},
                                  {'d', {.chars = "d"}},
                                  {',', {.chars = ","}}};
  // Rule `i` is `R<i>`, a choice; `R0` is the entry.
  std::vector<RgramExpr> rules{};

  // The seed's grammar; `overlapping` changes its words alone.
  static RgramGrammar draw(unsigned seed, bool overlapping);
  // The seed, then `w` where its words overlap.
  std::string name() const;
  // The header that declares it as `rgram<name>::G`.
  std::string header() const;
};

}  // namespace cursiv
