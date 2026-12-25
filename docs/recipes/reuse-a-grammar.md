# Reuse a grammar

You can derive a grammar that replaces some rules of another one, share rules
between languages, or parse only a fragment.

## Derive a dialect

A derived grammar inherits the base grammar's rules and replaces only the
ones you choose. Here `json::JSON` is the base grammar, with a whitespace
terminal `WS` and a rule `Key` for the keys of its objects. Include its header,
then declare the derived grammar:

```cpp title="src/core/json5/Json5Grammar.hpp"
namespace json5 {

struct JSON5 : cursiv::extends<json::JSON> {
  using overrides = list<
      replace<JSON::WS, terminal<some(cr<R"( \t\n\r\v\f)">)>>>;
};

}  // namespace json5
```

Each `replace` pairs a rule with its new definition, and every use of
`JSON::WS` in the derived grammar gets it.

### Extend a rule's body

`super` stands for the replaced rule's body. Use it to add an alternative, here
a key without quotes:

```cpp
  struct ID : terminal<cr<"a-zA-Z_$"> + many(cr<"a-zA-Z0-9_$">)> {};

  using overrides = list<
      replace<JSON::WS, terminal<some(cr<R"( \t\n\r\v\f)">)>>,
      replace<JSON::Key, rule<super | ref<ID>>>>;
```

An override keeps the kind of its rule: a terminal stays a terminal, and a rule
that builds an AST node builds the same class or one derived from it. It also
keeps the converter of the base rule, unless it supplies its own, as in
`terminal<as<X>(Body)>` or `rule<as<X>(Body)>`. See
[Conversion](../reference/grammar.md#conversion).

### Add it to the build

Generate the base language first, then the dialect, with `BASE` set to the
`ID` of the base's `cursiv_generate_language` call:

```cmake title="src/CMakeLists.txt"
cursiv_generate_language(ID         json5
    GRAMMAR    json5/Json5Grammar.hpp
    NAMESPACE  json5::JSON5
    EXTENSIONS .json5
    BASE       json)
```

To also serve base documents, give the base its own `EXTENSIONS` and
register its services.

## Share rules without a base language

To share rules between languages, put them in a grammar without `entry`. Each
derived grammar then names its own `entry`. Do not generate the base, and leave
out `BASE` when you generate a derived grammar:

```cpp
struct Common : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<cr<"a-z"> + many(w)> {};

  using ignored = WS;
};

struct Config : cursiv::extends<Common> {
  struct Root : rule<create<ast::Config>(
                    kw<"config"> + assign<&ast::Config::name>(ref<ID>))> {};

  using entry = Root;
};
```

## Parse a fragment

A parser reads its grammar's `entry`, which is fixed when the parser is
generated. To parse a smaller piece, such as one expression typed in a REPL,
derive a grammar that names that rule as its entry:

```cpp title="src/core/arithmetics/ExpressionGrammar.hpp"
#pragma once

#include "arithmetics/ArithmeticsGrammar.hpp"

namespace arith {

struct ArithExpression : cursiv::extends<Arith> {
  using entry = Arith::Expression;
};

}  // namespace arith
```

Generate it as a language of its own, without `EXTENSIONS` so that it claims
no files, and link `arithexprGenerated` where you call it:

```cmake title="src/CMakeLists.txt"
cursiv_generate_language(ID         arithexpr
    GRAMMAR    arithmetics/ExpressionGrammar.hpp
    NAMESPACE  arith::ArithExpression
    BASE       arithmetics)
```

```cpp
#include "arithmetics/ast.hpp"
#include "arithmetics/generated/ArithExpression/Module.hpp"

const auto parser = arith::generated::ArithExpression::createParser();
const cursiv::ParseResult result = parser->parse("1 + 2 * 3", cursiv::kNoCancel);
const auto* expression = result.valueAs<arith::ast::Expression>();
```

The fragment's parser holds only the rules its entry reaches. Generate one
grammar for each entry you need.
