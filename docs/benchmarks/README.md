# Language benchmarks

Every new project includes a benchmark executable, `<id>_bench`. It measures
how long your language takes to build a document and to answer editor
requests.

## Run the benchmark

Build in Release mode, then pass one or more documents:

```sh
cmake --build build --target mylang_bench
./build/src/mylang_bench example/hello.mylang
```

Use large, realistic documents: small ones finish too fast to compare. They
must parse without errors, unless you pass `--recovery`.

| Option | Effect |
|---|---|
| `--iterations 5` | Repeat each measurement five times. |
| `--pause 200` | Wait 200 ms before each build, as between two edits in an editor, and report the median build. |
| `--rss` | Measure memory instead of time, on one document. |
| `--no-lsp` | Skip the editor requests. |
| `--recovery` | Measure documents with syntax errors, without editor requests. |
| `--json bench.json`, `--csv bench.csv` | Save the results. |

`--help` lists all the options.

## Read the output

- **Pipeline**: time and throughput of each phase, from the fastest build. With
  Linux hardware counters, also the cycles and instructions per token, AST node
  or reference.
- **Document**: tokens, AST nodes, references and diagnostics.
- **LSP providers**: minimum, mean and maximum time of each editor request.
- **Memory**, with `--rss`: the resident memory each phase adds, and the peak.

## Results for the example languages

Measured with GCC 16 on an Intel Core i9-13900K under Linux, with 32 threads.
Editor requests run on a validated 4 MiB document.

| Language | Build, 16 KiB (MiB/s) | Build, 4 MiB (MiB/s) | Completion (ms) | Semantic tokens (ms) | Memory per input byte |
|---|---:|---:|---:|---:|---:|
| Arithmetics | 134 | 163 | 8.3 | 21.5 | 25.3 |
| DomainModel | 375 | 488 | 2.0 | 9.1 | 13.9 |
| Requirements | 364 | 606 | 1.4 | 5.8 | 14.3 |
| Statemachine | 512 | 672 | 1.6 | 7.3 | 10.0 |

[Detailed results](results.md) add Clang, WebAssembly, build phases and
workspaces, with the commands to reproduce them.
