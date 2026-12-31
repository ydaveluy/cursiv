# Grammar errors and fixes

The generator prints the language ID, `refused:` and a message when it cannot
generate the parser. Search this page for a few words from that message.
Errors about C++ types or grammar declarations may instead come from the
compiler while it builds the generator or the generated module.

## Rules and repetitions

| Message excerpt | What to change |
|---|---|
| `the entry is a terminal`, `the entry builds no node` | Declare an entry rule that builds a node, such as `rule<assign<&ast::Model::name>(ref<ID>)>`. |
| `a cycle of rules reads no input` | Make the cycle consume a token. For an optional list use `many(ref<Item>)` with a nonempty item. |
| `a condition asks for itself before it reads a token` | Two rules test each other where they begin. Test the tokens they start with instead, such as `&kw<"if">`, in one of them. |
| `stands before a call that starts its rule again` | A left-recursive call comes first in its alternative. Put the condition, the `implied` token or the empty node after it, or in a rule that calls this one. |
| `an unordered group has too many items` | Use at most eleven items. For larger sets, parse a list and check duplicates in validation. |
| `a counted repetition in an unordered group` | Use `option(x)` or `many(x)` for an optional item. Put a bounded run in a separate rule if the group needs one. |
| `a rule repeats what it reads too many times to be written out` | Reduce the count or move the repeated phrase to a rule. |
| `a member that holds one value is written once into a node` | The message names the rule and property. For several values, make the member a `vector<T>` and use `append`. Otherwise, put the writes on separate alternatives or separate nodes. |
| `writes no value into the member` | The message names the rule and property. For a rule that builds a node, make the member a pointer to its class. For a reference, read the name of its target, such as `ref<ID>`. For an option or a repetition, write the directive inside it: `option(assign<&T::m>(e))`. Where the text can leave the value out, make the whole write optional or give a value on every path. For the text of an unordered group, or an operator choice with `as<…>` behind a condition, read the group with a data rule. |
| `unsupported grammar expression` | Move the named expression to a context that accepts it. In particular, use captures inside a terminal or a delimited token. |

A warning that a flag `sets` a property `even when its flag operand reads no token`
means the property can be true on empty input. To record the presence of a
keyword, use `option(flag<&Decl::isStatic>(kw<"static">))`.

## Tokens and layout

| Message excerpt | What to change |
|---|---|
| `reads no text` | Make the token consume input. For example, declare digits with `some(d)` and make the call optional in the rule. |
| `a character class matches no character` | Give the class at least one character. |
| `is not a terminal` | Name terminals in `ignored`, `hidden` and `indent_newline`. |
| `is both ignored and hidden` | List each trivia terminal in `ignored` or in `hidden`. |
| `which its trivia scope passes` | The rule asks for a token it skips. Remove that call or change its trivia scope. |
| `could follow either setting` | Make the alternatives, or the first and later turns of a repetition, agree on which trivia to keep or skip before their shared token. |
| `two levels of an infix rule start with the same indentation token` | Put these operators at one level, or write the indentation outside the `infix` rule. |
| `is a second indent or dedent terminal` | Declare each indentation terminal only once. |
| `with its tag is not set on every path` | Set the `mark<>` on every path that reaches the `same<>` of its tag. |
| `an indentation bracket is not one token` | Name each opening or closing bracket by its token, using a choice for several spellings. |
| `indent_newline_in names a token that is not trivia` | Name only terminals, each listed in `ignored` or `hidden`, such as `ref<ML_COMMENT>`. |
| `indent_newline_in names trivia, but indent_newline names no line terminal` | Declare `using indent_newline = NEWLINE;` with it. |
| `is named by more than one of indent_open, indent_block and indent_close` | Name each bracket in one setting only: an opener, a block opener or a closer. |
| `an implied token cannot be a bracket named by indent_open` | Spell the opening and closing indentation brackets in the input. |
| `a gap test's pattern is not regular` | Simplify the pattern that tests the text between tokens: lower the counts of its repetitions. |
| `that they cannot test` | In `gap::has` and `gap::is`, use literals, classes, `any`, sequences, alternatives or repetitions. A gap pattern cannot contain `through` or `eof`. |

A message containing `cannot be read (` includes the terminal name and the reason
in parentheses. The following excerpts identify the part to simplify.

| Reason | What to change |
|---|---|
| `a call to a rule`, `a construct only a rule reads` | Move that expression into a parser rule. A terminal matches a single token. |
| `more than four tags of marks in one terminal`, `a mark in a repetition counted past what the lexer unrolls` | Use fewer capture tags or move the capture outside the counted repetition. |
| `a terminal that only reads itself` | Give the recursive terminal an alternative that does not call it. |

## Conditions

| Message excerpt | What to change |
|---|---|
| `this condition of an implied token`, `asks two things of one text` | Use `eof`, a gap test or a lookahead. A conjunction can combine one gap test with one token test. Use a choice for alternatives. |

## C++ grammar declarations

Search the compiler output for `static assertion failed`: the text after it is
the message. The lines around it name the rule or the member.

| Message excerpt | What to change |
|---|---|
| `this grammar names no entry rule`, `a rule is used through` | Declare `using entry = Root;` and call rules with `ref<Rule>`. |
| `incomplete type` | Define the rule that the error names. A forward declaration such as `struct Expr;` is not enough. |
| `this grammar declares` | Use `ignored` and `hidden` for grammar settings, and `ignore<…>` and `hide<…>` inside `skip`. |
| `a grammar replaces the same target twice` | Put each target in the local `overrides` list once. |
| `two parent grammars` | Resolve conflicting trivia lists, case settings, word boundaries, overrides or converters in the derived grammar. |
| `an override must keep the kind`, `this override changes whether the rule builds a node` | Keep the rule kind and result family. |
| `stands for the body of the overridden rule` | Use `super` inside an override with an unambiguous parent body. |
| `this override builds a class outside`, `this override gives a value of another type` | Return a compatible node or keep the data rule’s original value type. |
| `must be a character class`, `must be one character class` | Set `word_boundary` to one class or a union of classes. |
| `lit<> needs a non-empty literal`, `the guard G must be a grammar expression` | Supply text to `lit` and a grammar expression for its optional guard. |
| `scan<F> needs a function returning std::size_t` | Give `scan` a function that takes a `std::string_view` and returns the number of bytes it reads. |
| `Min must not exceed Max`, `Max must be at least one`, `an unordered group needs at least two items` | Check the bounds of `repeat` and the number of unordered items. |
| `must be the direct item of option`, `a commit is allowed in a rule` | Put `commit(prefix, body)` directly inside a quantifier that can stop early. |
| `levels(...) takes only precedence levels`, `an infix rule names zero or three members` | Supply precedence levels in binding order. Give all three binary member pointers when overriding the defaults. Unary member pointers must belong to the level's class or one of its bases. |
| `this character class`, `two complemented classes`, `this complement matches no character`, `is one raw byte, not a class` | Check the escapes, range endpoints, Unicode scalars and complement. Use `byte` on its own for raw input. See [character classes](grammar.md#character-class-details). |
| `this is not a grammar expression`, `joined to something that is not one`, `Seq needs at least two elements`, `Choice needs at least two alternatives` | Write literals with `lit<…>` and calls with `ref<…>`. Build sequences with `+` and choices with `|`. |

## Nodes, properties and conversions

| Message excerpt | What to change |
|---|---|
| `this alternative can create two nodes`, `a sequence builds one node`, `starts a second node` | Build one current node and store its children with `assign` or `append`. |
| `item as a rule and use ref<> to it` | Declare the item as a rule and call it in the list. |
| `this alternative returns a node that the text may leave out`, `with nothing before it` | Create or adopt a node on every path before returning or wrapping it. |
| `current node was written, created or nested` | Adopt the called node before writing to it, or store it as a child. |
| `this directive writes a member`, `this nest stores the current node` | Put the property on a class available on every path. Give a nest a property that accepts every possible current node. |
| `this directive stores a value in a member`, `an operand member of this infix rule` | Read a rule that builds the property's class, or give the property a base class of every node it receives. The primary of an infix rule must build a node. |
| `unrelated classes: add create<T>`, `cannot find the class this alternative builds`, `no common base` | Use an explicit `create<T>` or give the alternatives a common node base. |
| `an AST node type must derive from cursiv::AstNode`, `kAstTypeTag<T> needs the definition of T` | Include the complete node class and derive it with `cursiv::Extends<Base>`. |
| `the member must belong to T`, `the operator and operand members must belong` | Choose properties declared by the wrapper or operator class, or by its bases. |
| `so this directive never runs` | Move the write outside the condition, `through` or capture. |
| `put assign or append inside the repetition` | Write `many(append<&T::m>(e))`. To store the whole text in one member, read it with a data rule. |
| `the member must be bool`, `an AST list member holds nodes by pointer` | Use `bool` for a flag and `vector<T*>` for a list of child nodes. |
| `no alternative of the member takes the value written`, `a value member has a default conversion or is built from a string` | Check the member type and converter result, including the alternatives of a variant. |
| `a reference has at most 255 candidate types` | Reduce the number of candidate types in the reference declaration. |
| `combine the two conversions` | Apply one converter per value. For a chain of conversions, write a single function. |
| `f must take the text`, `f accepts more than one kind of input` | Give the converter one signature taking the text, the text parts or no argument. |
| `converts the whole token` | Use `terminal<as<X>(body)>` for one lexical conversion or `rule<as<A>(a) | as<B>(b)>` for per-branch values. |
| `the alternatives of this data rule`, `as<X>(e) converts text` | Convert text before building a node or writing a property. Make every alternative return the declared common value type. |
| `no default converter for this member type`, `no default_converter<T> for this type` | Provide a converter for the type or use `as<f>(e)`. |
| `a converter returning std::string needs an owning AST property` | Declare the member as `string` instead of `string_view`. |
| `a converter gives a value the member may not hold` | Convert to the type of the member, such as `as<std::int32_t>` for an `int32` member, so that a number out of range is an error in the document. Otherwise, give the member a wider type. A text member takes no number and no enumerator. |
| `a temporary that owns its text` | Keep the input alive while reading the tree. Use owned storage for text that a converter builds. |

See [building the tree](grammar.md#building-the-tree) and [AST types](ast.md)
for examples.

## Grammar size limits

| Message excerpt | What to change |
|---|---|
| `the grammar has too many nonterminals`, `a production has too many symbols` | Factor repeated expressions into named rules. |
| `the grammar has too many terminals`, `the grammar has too many sets of terminals`, `the grammar has too many lexer modes` | Reuse terminal definitions and simplify alternatives that expect different sets of tokens. |
| `the grammar has too many trivia scopes` | Reduce the number of distinct trivia configurations. |
| `the terminals are too large for one lexer`, `the terminals need more than 65534 lexer states`, `the lexer has too many states`, `the terminals end in too many ways for one lexer`, `the automaton has too many transitions` | Simplify overlapping terminal patterns or move choices between tokens into rules. |
| `the terminals start in too many ways for one lexer` | Reuse terminal definitions and reduce the literals and keywords that begin with different text. |
| `the grammar has too many kernels`, `the grammar takes too many kinds of steps`, `the grammar takes too many unit reductions`, `a rule is called from too many kinds of places`, `a state has too many actions on one token`, `the grammar has too many distinct reductions`, `the grammar has too many ambiguities to read ahead`, `too many arms in a prediction cell`, `too many prediction shifts` | The parser tables are full. Add [`LALR`](cmake.md#cursiv_generate_language) to the language, or merge rules that differ only in the node they build. |
| `the grammar has too many records`, `the grammar publishes too many actions`, `the grammar names too many members and rules`, `the grammar names too many AST classes or members` | Factor repeated directives into named rules. |
