// The actions of a grammar, as constants made of its types.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "cursiv/syntax-tree/ReferenceInfo.hpp"

namespace cursiv::engine {

// Actions up to nest build or fill the tree. The remaining kinds describe
// what the record read, including the suffix of a nest.
enum class WriteKind : std::uint8_t {
  create,
  close,
  climb,
  assign,
  append,
  flag,
  nest,
  nestBody,
  convert,
  doc,
  fold,
};

// Whether the record of an action runs it on the tree.
constexpr bool runs(WriteKind kind) { return kind <= WriteKind::nest; }

constexpr bool creates_node(WriteKind kind) {
  return kind == WriteKind::create || kind == WriteKind::climb ||
         kind == WriteKind::nest;
}

constexpr bool writes_member(WriteKind kind) {
  return kind >= WriteKind::assign && kind <= WriteKind::flag;
}

// The generator orders properties by their offsets in the declaring class.
struct MemberDesc : PropertyMetaData {
  std::ptrdiff_t (*offset)() = nullptr;
};

// An action names the class or rule and the member it writes. A conversion
// describes the input and what the converter gives.
enum class Converts : std::uint8_t { nothing, text, value, pass };

struct RowDesc {
  WriteKind kind = WriteKind::create;
  std::string_view name;
  const AstTypeTag* type = nullptr;
  const MemberDesc* member = nullptr;
  bool terminal = false;
  bool dataRule = false;
  Converts converts = Converts::nothing;
  bool node = false;
  // The write reads neither a node nor a text that its member can hold.
  bool noValue = false;
};

}  // namespace cursiv::engine
