#include "cursiv/validation/Diagnostic.hpp"

#include <memory>

namespace cursiv {

DiagnosticDetails::DiagnosticDetails(const DiagnosticDetails& other) {
  if (other._fields) _fields = std::make_unique<Fields>(*other._fields);
}
DiagnosticDetails::~DiagnosticDetails() = default;

const DiagnosticDetails::Fields& DiagnosticDetails::read() const noexcept {
  static const Fields empty;
  return _fields ? *_fields : empty;
}

DiagnosticDetails::Fields& DiagnosticDetails::edit() {
  if (!_fields) _fields = std::make_unique<Fields>();
  return *_fields;
}

}  // namespace cursiv
