#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"

// Text a language rewrites before its tokens are read, such as Unicode
// escapes or line splices, and the map back to the document. The tree,
// diagnostics and completion keep the document's offsets.

namespace cursiv {

class SourceTranslation {
 public:
  explicit SourceTranslation(std::string_view source) noexcept
      : _source(source) {}

  // What a translator writes. `replace` calls follow the source in order and
  // do not overlap; the text between them is kept as it is.
  void replace(std::size_t begin, std::size_t end, std::string_view spelling);
  // A fault of the source itself, such as a malformed escape.
  void error(std::size_t begin, std::size_t end, std::string message);

  // One replaced piece: its bytes in the document and in the text.
  struct Piece {
    TextRange source;
    TextRange text;
  };

  // The text the parser reads, once `finish` has kept the source's tail.
  [[nodiscard]] std::string_view text() const noexcept { return _text; }
  [[nodiscard]] std::span<const ParseDiagnostic> errors() const noexcept {
    return _errors;
  }
  // Whether the translator wrote anything: when not, the document is parsed
  // as it is.
  [[nodiscard]] bool changed() const noexcept {
    return !_pieces.empty() || !_errors.empty();
  }
  void finish();

  // A range of the text in the document. A bound strictly inside a
  // replacement widens to the whole replaced source.
  [[nodiscard]] TextRange original(TextRange range) const noexcept;
  // A document offset in the text. Out-of-range offsets and the interior
  // of a replaced piece have no translation.
  [[nodiscard]] std::optional<TextOffset> translated(
      TextOffset offset) const noexcept;
  // The spans a parse of the text wrote, moved to the document's offsets.
  void toDocument(std::span<ParseDiagnostic> diagnostics) const noexcept;
  // The records and repairs of the tree this translation is bound to, back at
  // the spans the parse wrote: a bound inside a piece widened on the way to
  // the document, and several tokens of one piece share that widened span.
  void toText(std::span<CstNode> records) const noexcept;
  void toText(std::span<ParseDiagnostic> repairs) const noexcept;

 private:
  friend class Cst;

  // A span of the bound tree with a bound strictly inside a piece, or at the
  // start of an inserted one, at the text's offsets.
  struct Kept {
    std::uint32_t index;
    TextRange text;
  };

  // The tree's records and repairs moved to the document's offsets, keeping
  // the spans that cannot find their way back.
  void bind(std::span<CstNode> records, std::span<ParseDiagnostic> repairs);
  // Record `index` of the bound tree, at `span` in the document, back at the
  // span the parse wrote.
  [[nodiscard]] TextRange textOf(std::uint32_t index,
                                 TextRange span) const noexcept;

  std::string_view _source;
  // How much of the source the pieces have consumed.
  TextOffset _kept = 0;
  std::string _text;
  std::vector<Piece> _pieces;
  std::vector<ParseDiagnostic> _errors;
  // What `bind` kept: few, since only a piece that spells several tokens
  // holds a bound inside it, and only an inserted piece loses its start.
  std::vector<Kept> _records;
  std::vector<Kept> _repairs;
};

// The text a language reads in place of a document's: a language service,
// built with what it needs, such as settings or other files.
class SourceTranslator {
 public:
  virtual ~SourceTranslator() noexcept = default;

  // Fills `out` for the document at `uri`, or leaves it untouched when
  // `source` needs no change. Runs on the build's workers, several at once.
  virtual void translate(std::string_view uri, std::string_view source,
                         SourceTranslation& out,
                         const CancellationToken& cancelToken) const = 0;
};

}  // namespace cursiv
