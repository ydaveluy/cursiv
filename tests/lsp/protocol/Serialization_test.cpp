#include "cursiv/protocol/Serialization.hpp"

#include <concepts>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "support/Throws.hpp"
#include "support/Wire.hpp"

namespace lsp = cursiv::lsp;
namespace {

// The core and the protocol each have a `Diagnostic`.
static_assert(std::same_as<decltype(lsp::PublishDiagnosticsParams::diagnostics),
                           std::vector<lsp::Diagnostic>>);

template <class T>
T read(std::string_view json) {
  T value{};
  lsp::readJson(cursiv::JsonValue::parse(json), value);
  return value;
}

template <class T>
bool refuses(std::string_view json) {
  return support::throws<cursiv::JsonError>([&] { (void)read<T>(json); });
}

template <class T>
bool comes_back(std::string_view json) {
  return support::to_json(read<T>(json)) == cursiv::JsonValue::parse(json);
}

void a_structure_is_read_and_written_by_property() {
  CHECK(comes_back<lsp::Location>(
      R"({"uri":"file:///a","range":{"start":{"line":1,"character":2},"end":{"line":3,"character":4}}})"));
  // Unknown members are ignored, and a missing one that must be there is not.
  CHECK(read<cursiv::Position>(R"({"line":1,"character":2,"more":[]})") ==
        cursiv::Position(1, 2));
  CHECK(refuses<cursiv::Position>(R"({"line":1})"));
  CHECK(refuses<cursiv::Position>("[1,2]"));
}

void an_empty_property_is_left_out_or_null() {
  // `processId` and `rootUri` are null, the others left out.
  CHECK(support::to_json(lsp::InitializeParams{}) ==
        cursiv::JsonValue::parse(
            R"({"processId":null,"rootUri":null,"capabilities":{}})"));
  const auto params = read<lsp::InitializeParams>(
      R"({"processId":7,"rootUri":null,"capabilities":{},"locale":null,"workspaceFolders":null})");
  CHECK(params.processId == 7 && !params.rootUri && !params.locale);
  // Null is one of the values of an optional property.
  CHECK(params.workspaceFolders && !*params.workspaceFolders);
  CHECK(!read<lsp::InitializeParams>(R"({"capabilities":{}})")
             .workspaceFolders.has_value());
}

void a_number_fits_its_property() {
  CHECK(read<std::uint32_t>("4294967295") == 4294967295u);
  CHECK(read<std::int32_t>("2.0") == 2);
  for (const std::string_view json :
       {"-1", "4294967296", "1.5", "1e99", "\"1\""})
    CHECK(refuses<std::uint32_t>(json));
}

void a_union_is_read_as_the_alternative_that_fits() {
  using Changes = lsp::WorkspaceEdit;
  const std::string_view json =
      R"({"documentChanges":[{"kind":"rename","oldUri":"a","newUri":"b"},{"kind":"create","uri":"c"},{"kind":"delete","uri":"d"},{"textDocument":{"version":null,"uri":"e"},"edits":[{"range":{"start":{"line":0,"character":0},"end":{"line":0,"character":0}},"newText":"x","annotationId":"y"}]}]})";
  const auto changes = read<Changes>(json).documentChanges.value();
  CHECK(changes.size() == 4);
  CHECK(std::holds_alternative<lsp::RenameFile>(changes[0]));
  CHECK(std::holds_alternative<lsp::CreateFile>(changes[1]));
  CHECK(std::holds_alternative<lsp::DeleteFile>(changes[2]));
  const auto* const edit = std::get_if<lsp::TextDocumentEdit>(&changes[3]);
  CHECK(edit != nullptr &&
        std::holds_alternative<lsp::AnnotatedTextEdit>(edit->edits.front()));
  CHECK(comes_back<Changes>(json));
  CHECK(refuses<Changes>(R"({"documentChanges":[{"kind":"move","uri":"c"}]})"));

  using Definition = lsp::DefinitionRequest::Result;
  CHECK(!read<Definition>("null").has_value());
  CHECK(refuses<Definition>("7"));
}

void a_tuple_has_its_size() {
  using Label = decltype(lsp::ParameterInformation::label);
  CHECK(std::get<1>(read<Label>("[1,2]")) == std::tuple(1u, 2u));
  CHECK(std::get<0>(read<Label>("\"a\"")) == "a");
  CHECK(refuses<Label>("[1]"));
}

void a_structure_may_hold_itself() {
  const std::string_view json =
      R"({"range":{"start":{"line":0,"character":0},"end":{"line":0,"character":1}},"parent":{"range":{"start":{"line":0,"character":0},"end":{"line":2,"character":0}}}})";
  const auto inner = read<lsp::SelectionRange>(json);
  CHECK(inner.parent != nullptr && inner.parent->range.end.line == 2 &&
        inner.parent->parent == nullptr);
  CHECK(comes_back<lsp::SelectionRange>(json));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_structure_is_read_and_written_by_property();
  an_empty_property_is_left_out_or_null();
  a_number_fits_its_property();
  a_union_is_read_as_the_alternative_that_fits();
  a_tuple_has_its_size();
  a_structure_may_hold_itself();
  return cursiv::test::report("Serialization_test");
}
