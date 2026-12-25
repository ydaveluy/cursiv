// The Unicode properties a class of code points may name, written by
// tools/gen_unicode_ranges.py from Python's unicodedata and the Unicode
// Character Database, Unicode 16.0.0: never edited.
#pragma once

#include <string_view>

namespace cursiv::unicode {

// The general categories, their majors, and the identifier, space and
// alphabetic properties: a class of code points is a set of these.
enum class Property : unsigned {
  L,
  M,
  N,
  P,
  S,
  Z,
  C,
  Cc,
  Cf,
  Co,
  Ll,
  Lm,
  Lo,
  Lt,
  Lu,
  Mc,
  Me,
  Mn,
  Nd,
  Nl,
  No,
  Pc,
  Pd,
  Pe,
  Pf,
  Pi,
  Po,
  Ps,
  Sc,
  Sk,
  Sm,
  So,
  Zl,
  Zp,
  Zs,
  XidStart,
  XidContinue,
  WhiteSpace,
  Alphabetic,
  Count
};

namespace detail {

// What a property is called, in a dump and in an Oniguruma class.
inline constexpr std::string_view kNames[] = {
    "L",
    "M",
    "N",
    "P",
    "S",
    "Z",
    "C",
    "Cc",
    "Cf",
    "Co",
    "Ll",
    "Lm",
    "Lo",
    "Lt",
    "Lu",
    "Mc",
    "Me",
    "Mn",
    "Nd",
    "Nl",
    "No",
    "Pc",
    "Pd",
    "Pe",
    "Pf",
    "Pi",
    "Po",
    "Ps",
    "Sc",
    "Sk",
    "Sm",
    "So",
    "Zl",
    "Zp",
    "Zs",
    "XID_Start",
    "XID_Continue",
    "White_Space",
    "Alphabetic",
};

}  // namespace detail

}  // namespace cursiv::unicode
