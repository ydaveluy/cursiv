# Case-insensitive languages

You set keyword matching and name matching separately.

## Keywords in any case

Declare the grammar case-insensitive:

```cpp
struct Sql : cursiv::GrammarSpec {
  static constexpr bool case_insensitive = true;
  struct Select : rule<kw<"SELECT"> + ref<Column> + kw<"FROM"> + ref<Table>> {};
  // ...
};
```

Every `kw<>` and `lit<>` of the grammar then ignores letter case: `select`,
`SELECT` and `SeLeCt` all match, and the document keeps its own spelling. This
covers accented and non-Latin letters: `kw<"été">` also matches `ÉTÉ`. One
letter always matches one letter, so `ß` does not match `SS`.

Character classes keep their own letters: write `cr<"a-zA-Z">` for both cases.
A derived grammar inherits the setting and may declare its own.

In a case-sensitive grammar, `ikw<>` makes one keyword case-insensitive:

```cpp
static constexpr auto keywords = ikw<"SELECT"> | ikw<"FROM">;
```

## Names that match regardless of case

To let `StrinG` resolve to a declared `String`, override the scope provider:

```cpp title="src/core/mylang/MyScopeProvider.hpp"
#pragma once

#include "cursiv/references/DefaultScopeProvider.hpp"

namespace mylang {

class MyScopeProvider final : public cursiv::DefaultScopeProvider {
 public:
  using DefaultScopeProvider::DefaultScopeProvider;

 protected:
  [[nodiscard]] bool isCaseSensitive(
      const cursiv::ReferenceInfo&) const noexcept override {
    return false;
  }
};

}  // namespace mylang
```

Install it in `install_core_module`, after the generated module:

```cpp title="src/core/mylang/CoreModule.cpp"
services.scopeProvider = std::make_unique<MyScopeProvider>(services);
```

Only the match ignores case: rename and go-to-definition still show the name
as written. `isCaseSensitive` receives the reference, so a provider can, for
example, ignore case for type names only.
