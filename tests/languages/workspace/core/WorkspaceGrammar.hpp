#pragma once

#include "cursiv/grammar/GrammarSpec.hpp"
#include "workspace/core/ast.hpp"

namespace ws {

struct Workspace : cursiv::GrammarSpec {
  // Keyword documentation, which a hover on the keyword shows.
  static constexpr auto packageKw =
      ikw<"package">.doc<"Opens a package, the scope its members answer in.">();
  static constexpr auto entityKw =
      ikw<"entity">.doc<"Declares an entity, closed by `}`.">();
  static constexpr auto datatypeKw =
      ikw<"datatype">.doc<"Declares a data type a feature may name.">();

  struct WS : terminal<some(s)> {};
  // Keeps the '\r' of a CRLF, as many line comments do.
  struct SL_COMMENT : terminal<lit<"//"> + many(cr<R"(^\n)">)> {};
  struct ML_COMMENT : terminal<through(lit<"/*">, lit<"*/">)> {};
  struct IgnoredComment : terminal<through(lit<"(*">, lit<"*)">)> {};

  // Beyond ASCII, Latin and Greek letters, `ẞ`, and the Ohm and Kelvin signs,
  // for names that ignore case.
  struct ID
      : terminal<cr<R"(a-zA-Z_\u00C0-\u024F\u0370-\u03FF\u1E9E\u2126\u212A)"> +
                 many(
                     cr<R"(\w\u00C0-\u024F\u0370-\u03FF\u1E9E\u2126\u212A)">)> {
  };

  struct QualifiedName : rule<some(ref<ID>, lit<".">)> {};

  struct AbstractElementRule;
  struct TypeRule;
  struct DataTypeRule;
  struct EntityRule;
  struct FeatureRule;
  struct PackageDeclarationRule;

  struct FeatureRule : rule<option(flag<&ast::Feature::many>(ikw<"many">)) +
                            assign<&ast::Feature::name>(ref<ID>) + lit<":"> +
                            assign<&ast::Feature::type>(ref<QualifiedName>)> {};

  struct DataTypeRule : rule<create<ast::DataType> + datatypeKw +
                             assign<&ast::DataType::name>(ref<ID>)> {};

  struct EntityRule
      : rule<entityKw + assign<&ast::Entity::name>(ref<ID>) +
             option(ikw<"extends"> +
                    assign<&ast::Entity::superType>(ref<QualifiedName>)) +
             lit<"{"> + many(append<&ast::Entity::features>(ref<FeatureRule>)) +
             lit<"}">> {};

  struct TypeRule : rule<ref<DataTypeRule> | ref<EntityRule>> {};

  struct PackageDeclarationRule
      : rule<packageKw +
             assign<&ast::PackageDeclaration::name>(ref<QualifiedName>) +
             lit<"{"> +
             many(append<&ast::PackageDeclaration::elements>(
                 ref<AbstractElementRule>)) +
             lit<"}">> {};

  struct AbstractElementRule
      : rule<ref<PackageDeclarationRule> | ref<TypeRule>> {};

  struct Domainmodel : rule<some(append<&ast::Workspace::elements>(
                           ref<AbstractElementRule>))> {};

  using entry = Domainmodel;
  using ignored = list<WS, IgnoredComment>;
  using hidden = list<ML_COMMENT, SL_COMMENT>;
};

}  // namespace ws
