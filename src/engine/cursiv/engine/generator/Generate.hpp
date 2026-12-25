// What a language's generator runs: the grammar read, its parser built, and
// the sources of the language written into a directory.
#pragma once

#include <string_view>

#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/LowerDesc.hpp"

namespace cursiv::engine::gen {

// The language as its build names it: the names its sources are written
// under, the header that declares its grammar, and how its files are told.
struct LanguageNames {
  // The namespace of the generated sources.
  std::string_view ns;
  std::string_view header;
  std::string_view grammar;
  // The language ID, which begins the generator's messages.
  std::string_view id;
  // Comma-separated, as the build passes them.
  std::string_view extensions;
  std::string_view fileNames;
};

// Writes the sources to `[--lalr] [--textmate=<file>] <directory>`. Returns 0
// on success, 1 for a refused grammar, 2 for invalid arguments, and 3 for a
// generation failure.
int generate(GrammarImage& image, const LowerDesc& desc,
             const LanguageNames& names, int argc, char** argv);

}  // namespace cursiv::engine::gen
