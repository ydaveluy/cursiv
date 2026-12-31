// A grammar as reviewable text, as the engine reads it: `dump_declared<G>()`
// prints it, `dump_expr<E>()` one expression, `dump_indexed<G>()` the grammar
// with its rule dependencies; a line folds past `width`. Safe on several
// threads at once.
#pragma once

#include <cstddef>
#include <string>
#include <type_traits>

#include "cursiv/engine/generator/GrammarPrinter.hpp"
#include "cursiv/engine/grammar/ImageOf.hpp"
#include "cursiv/engine/grammar/View.hpp"

namespace support {

// One expression, which names no grammar: a keyword is guarded by the default
// word class.
template <class E>
std::string dump_expr() {
  using namespace cursiv::engine::gen;
  GrammarImage image;
  image.bound = class_of_bound<
      std::remove_cvref_t<decltype(cursiv::GrammarSpec::w)>>::value;
  return GrammarPrinter(image).spell(
      image.node(kNode<void, std::remove_cvref_t<E>>));
}

// The whole grammar with the rules each rule uses, by index.
template <class G>
cursiv::engine::gen::GrammarDump dump_indexed(
    std::size_t width = std::string::npos) {
  using namespace cursiv::engine::gen;
  GrammarImage image = grammar_image<View<G>>();
  return GrammarPrinter(image).dump(width);
}

template <class G>
std::string dump_declared() {
  std::string text = dump_indexed<G>().text;
  text.pop_back();  // the last newline
  return text;
}

}  // namespace support
