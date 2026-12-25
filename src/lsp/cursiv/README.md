# Contributor guide: LSP services

This directory implements Cursiv's Language Server Protocol (LSP) support.
To add editor support to your language, follow
[Editor integration](../../../docs/learn/editor-integration.md).

## Dependency boundary

The types and messages of the protocol are in `protocol/`, in the namespace
`cursiv::lsp`. A type the core already has, such as `cursiv::Range` or
`cursiv::TextEdit`, is used as it is. Core services must remain independent of
the protocol.

`protocol/Types.hpp` and `protocol/Messages.hpp` are generated. For a new
version of the protocol, change the revision in `tools/gen_lsp_protocol.py` and
run it.

When adding a service interface, place it in the library that consumes it.
Check the boundary from the repository root:

```sh
rg 'cursiv/protocol|lsp::' src/core -g '*.hpp' -g '*.cpp'
```

The search should return no matches.
