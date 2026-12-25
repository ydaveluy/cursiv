# AST vocabulary

The abstract syntax tree (AST) holds your language's data as C++ structs.
Declare each node with `cursiv::Extends<Base>`, where `Base` is
`cursiv::AstNode` or another node class:

```cpp
#include "cursiv/syntax-tree/AstNode.hpp"

struct Person : cursiv::Extends<cursiv::AstNode> {
  string_view name;
};
```

## Member types

| Type | Stores |
|---|---|
| `string_view` | Borrowed text, such as the spelling of an identifier |
| `string` | Text a converter built; it owns its bytes |
| `boolean` | A `bool` |
| `int8`…`int64`, `uint8`…`uint64` | Sized integers |
| `float32`, `float64` | A `float` or `double` |
| `optional<T>` | An optional value |
| `variant<Ts...>` | One value from several types |
| `vector<T>` | A list (`std::vector<T>`) |
| `T*` | A child AST node |
| `reference<T>` | A reference to a named node |
| `reference<A, B>` | A reference to a node of type `A` or `B` |
| `multi_reference<T>` | One name resolving to several nodes |

A member can also hold any type a [converter](grammar.md#conversion) returns,
such as an `enum class`, a `struct Uuid` or a `std::map`. Give a type with no
default constructor a first value: `Uuid id{0};`.

Use `string_view` for text whenever you can. It points into the source text or
the `ParseResult`, so keep both alive while you read the AST. A converter that
builds new text, such as one that decodes escapes, returns a `std::string` and
needs a `string` member.

Treat a tree as read-only once it is built. Its services rely on it: adding to a
list does not set a node's parent, and changing a `string` that names a node leaves
the index pointing at the old text.

## Child nodes

A child node is a `T*`, and a list of child nodes is a `vector<T*>`, such as
`vector<Person*> persons;`:

```cpp
for (const Person* person : model.persons) use(*person);
```

The `ParseResult` owns every node: a node lives as long as it does. A `T*`
member is null when the text does not write it. A list never holds null.

## Several bases

`Extends` takes several bases. When two of them derive from the same node class,
declare that link with `VirtualExtends`, so the class is one base:

```cpp
struct Named : cursiv::VirtualExtends<cursiv::AstNode> {
  string name;
};
struct Typed : cursiv::VirtualExtends<Named> {};
struct Documented : cursiv::VirtualExtends<Named> {};
struct Field : cursiv::Extends<Typed, Documented> {};
```

## References

A reference stores the name as written, and resolves to a node whose `name`
member holds that name:

```cpp
struct Greeting : cursiv::Extends<cursiv::AstNode> {
  reference<Person> person;
};
```

The parser alone resolves no reference: read targets from a
[built document](services.md#document-lifecycle).

| Access | Result |
|---|---|
| `.get()` | The target, or null; only with a single candidate type |
| `.get<T>()` | The target from candidate `T`, or null |
| `operator->`, `operator*` | The target of a resolved single-candidate reference |
| `explicit operator bool` | Whether the reference resolved |
| `.target()` | The target as an `AstNode*`, whichever candidate it is, or null |
| `.refText` | The name as written |

Check `.get()` for null before you use the target. A `multi_reference<T>` has
`.size()` and `.get(index)`.

A reference cannot be copied: it is one place in one tree, as a node is. Read
it where it stands, through `const auto&`.

## Identify a node's type

`ast_cast<T>` returns the node as a `T` when its class is `T` or derives
from `T`. It returns null otherwise, and for a null node:

```cpp
const auto* model = cursiv::ast_cast<recipe::ast::Model>(root);
```

For an exact class match, compare `node->type == &cursiv::kAstTypeTag<T>`.
`reflection.getTypeMetaData(node->type)` lists the properties of a class.

## Walk a tree

`cursiv/syntax-tree/AstWalk.hpp` walks down through the language's reflection and
up through the parents:

```cpp
const cursiv::AstReflection& reflection = *services.astReflection;

// The nodes directly inside `node`.
cursiv::visitContents(reflection, node, [&](cursiv::AstNode& child) { /* ... */ });

// Every node below `node`, a parent first. Return AstWalk::Prune to skip what
// a node contains, or return nothing to read them all.
cursiv::visitAllContents(reflection, node, [&](cursiv::AstNode& child) {
  return cursiv::ast_cast<ast::Comment>(&child) != nullptr
             ? cursiv::AstWalk::Prune
             : cursiv::AstWalk::Enter;
});

// The node itself or the nearest node containing it of that class, or null.
const auto* entity = cursiv::containerOfType<ast::Entity>(&node);
```

## Read a node's comment

`commentProvider->getComment(node)` gives the text of the comment above a node,
by default one that a hidden terminal named `ML_COMMENT` reads.
To locate a tag inside it, use `findCommentNode` and `parseDocComment` from
`cursiv/documentation/CommentNode.hpp`.

## Advanced: node metadata

| Member | Meaning |
|---|---|
| `parent` | The containing node; an attached root's parent is its `Document` |
| `getDocument()` | The containing document, or null for a detached tree |
| `type` | The runtime type tag; `type->name` names the class |
| `cstNodeId` | The concrete syntax tree (CST) node it was built from |

A property of your grammar may have one of these names, and then hides the
member in its class: `entity.parent` is the property. `cursiv::parentOf(node)`,
`cursiv::typeOf(node)` and `cursiv::cstNodeIdOf(node)` always read the
node's own.

A node cannot be copied or assigned: it is one place in one tree. Make a new
one with `AstReflection::createNode` and set its properties.
