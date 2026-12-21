# Language benchmarks

Every new project includes a benchmark executable, `<id>_bench`. It measures
how long your language takes to build a document and to answer editor
requests.

## Run the benchmark

Build in Release mode, then pass one or more documents:

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target mylang_bench --parallel
./build/src/mylang_bench example/hello.mylang
```

Use large, realistic documents: small ones finish too fast to compare.
Each document is first built for 100 ms without timing, so that the measured
builds run warm, and `--iterations 5` repeats each measurement five times.
`--pause 200` waits 200 ms before each measured build, as between two edits in
an editor, and reports the median build: the times then show the latency of
one edit rather than the speed of back-to-back builds. `--rss` measures memory
instead: each process builds one document once, cold. Use `--no-lsp` to skip
editor requests, or `--json bench.json` or `--csv bench.csv` to save the
results. Run `--help` for the full option list.

Use `--recovery` with files that require syntax repair. Every document must
produce a tree through recovery. This mode skips editor requests and marks
the JSON and CSV rows with `recovery`. The default run requires a clean parse.

## Read the output

- **Pipeline** shows each phase in milliseconds and MiB/s, from the fastest
  build. When Linux hardware counters are available, **Cost per** gives the
  unit for both **Cycles** and **Instructions**.
- **Document** reports visible tokens, AST nodes, resolved and total
  references, and diagnostics. The benchmark counts nonempty, nonhidden CST
  leaves as tokens. It collects the counts outside the timed phases.
- **Hardware** gives the counters for the whole build when available.
- **LSP providers** reports the minimum, mean and maximum time per request
  on a validated document. Requests run one at a time. Both the document
  build and each provider can use the scheduler's default worker count.
  Set `--single-workers N` to override it, or use `0` to run on the calling
  thread alone. Each JSON row records the setting in `single_workers`.
- **Multi-document** counts the calling thread alongside the workers. The
  default curve samples every thread count up to 8, then 10, 12, 14, 16, 20,
  24, 28, 32 and so on, ending at the scheduler's configured width. Use
  `--multi --list` to see the points or `--workers 0,3,7,15` to measure
  1, 4, 8 and 16 threads.
- **Memory**, with `--rss`, gives the resident memory each phase adds, the
  peak the build adds, and that memory per input byte.

| Phase | Cost per |
|---|---|
| `parse+index` and the complete `build` | Visible token |
| `scopes` and `validate` | AST node in the document |
| `link` | Reference, including unresolved ones |

JSON and CSV include `bytes`, `tokens`, `nodes` and `references` for each
document or workspace. JSON keeps the raw hardware counters for each phase.
A zero denominator gives `n/a`. Phases with no work are omitted from the table.

## Framework results

On 19 December 2026, all three targets ran the same generated inputs on an
Intel Core i9-13900K under Linux. Each used a Release build with mimalloc.
[Measured revision of `main` (`9560f829`)](https://github.com/ydaveluy/cursiv/commit/9560f8293468b8a7f2ee28eb6ca5647e7594b94a).

Build throughput is the actual input size in MiB (1,048,576 bytes per MiB)
divided by elapsed seconds. Each target ran the commands below five times, and
every figure is the best of those runs. Within a run, build and phase rates
come from the fastest of five complete builds, and editor requests from the
mean of the repeated calls. Single-document builds use 31 workers plus the
calling thread. Workspace figures use the combined size of all files and show
the calling thread alone, then the same build with 31 workers added.

=== "GCC"

    GCC 16.2.1, native x86-64.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 129.3 | 157.8 | 130.6 |
    | DomainModel | 345.8 | 443.5 | 409.6 |
    | Requirements | 234.8 | 392.6 | 375.9 |
    | Statemachine | 445.6 | 611.3 | 651.7 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse + index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|
    | Arithmetics | 148.8 | 5,550.1 | 3,558.6 | 3,285.0 |
    | DomainModel | 697.8 | 1,829.9 | 5,897.4 | 4,168.4 |
    | Requirements | 916.5 | 6,893.5 | 1,015.4 | 3,023.8 |
    | Statemachine | 1,025.7 | 9,241.0 | 5,320.2 | 4,079.2 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 2.0 | 9.5 | 99.2 | 24.8 |
    | DomainModel | 0.7 | 4.6 | 57.5 | 14.4 |
    | Requirements | 1.2 | 6.3 | 75.2 | 14.2 |
    | Statemachine | 0.7 | 3.1 | 42.2 | 10.6 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.112 | 0.075 | 0.141 | 11.331 | 7.708 | 34.709 |
    | DomainModel | 0.037 | 0.027 | 0.224 | 2.114 | 18.547 | 20.987 |
    | Requirements | <0.001 | <0.001 | 0.056 | 1.680 | 8.192 | 14.481 |
    | Statemachine | 0.032 | 0.028 | 0.034 | 1.770 | 4.942 | 14.657 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 293.3 → 1,633.6 (5.57×) | 171.5 → 1,147.8 (6.69×) | 301.8 → 1,559.9 (5.17×) |
    | 16 medium files | 299.3 → 1,113.3 (3.72×) | 182.7 → 967.0 (5.29×) | 293.7 → 1,097.0 (3.74×) |
    | 4 large files | 281.0 → 903.9 (3.22×) | 186.7 → 835.8 (4.48×) | 264.6 → 833.6 (3.15×) |
    | 822 mixed-size files | 288.5 → 1,393.8 (4.83×) | 168.8 → 1,029.8 (6.10×) | 303.7 → 1,400.8 (4.61×) |

=== "Clang"

    Clang 23.1.7, native x86-64.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 116.9 | 143.4 | 123.2 |
    | DomainModel | 313.9 | 409.5 | 377.9 |
    | Requirements | 228.3 | 374.4 | 379.8 |
    | Statemachine | 390.8 | 560.6 | 571.8 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse + index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|
    | Arithmetics | 139.5 | 5,197.3 | 2,950.8 | 2,668.9 |
    | DomainModel | 636.5 | 1,664.9 | 5,595.2 | 3,378.6 |
    | Requirements | 931.8 | 6,162.0 | 994.2 | 3,132.4 |
    | Statemachine | 862.4 | 8,795.0 | 5,166.0 | 4,018.5 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 1.9 | 9.5 | 99.5 | 24.9 |
    | DomainModel | 0.6 | 4.6 | 57.7 | 14.4 |
    | Requirements | 1.0 | 6.0 | 74.1 | 14.0 |
    | Statemachine | 0.4 | 2.9 | 41.8 | 10.4 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.114 | 0.080 | 0.145 | 11.868 | 7.546 | 34.763 |
    | DomainModel | 0.037 | 0.028 | 0.225 | 2.220 | 20.856 | 20.711 |
    | Requirements | <0.001 | <0.001 | 0.059 | 1.780 | 9.454 | 14.609 |
    | Statemachine | 0.032 | 0.029 | 0.028 | 1.903 | 4.964 | 14.744 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 262.8 → 1,620.4 (6.17×) | 159.7 → 1,108.8 (6.94×) | 274.1 → 1,557.8 (5.68×) |
    | 16 medium files | 284.9 → 1,078.2 (3.78×) | 171.4 → 933.9 (5.45×) | 269.1 → 1,081.3 (4.02×) |
    | 4 large files | 268.0 → 863.0 (3.22×) | 175.6 → 836.1 (4.76×) | 242.1 → 837.8 (3.46×) |
    | 822 mixed-size files | 273.0 → 1,353.4 (4.96×) | 161.5 → 994.0 (6.16×) | 278.5 → 1,373.1 (4.93×) |

=== "WASI"

    Clang 23.1.6 from wasi-sdk 35.0, targeting `wasm32-wasip1-threads` and running on Node.js 26.15.0.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 65.7 | 93.2 | 100.2 |
    | DomainModel | 170.5 | 220.1 | 242.6 |
    | Requirements | 155.0 | 291.3 | 359.5 |
    | Statemachine | 235.4 | 390.0 | 478.3 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse + index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|
    | Arithmetics | 111.9 | 4,439.8 | 3,690.6 | 2,222.8 |
    | DomainModel | 353.4 | 1,333.4 | 3,728.6 | 5,607.2 |
    | Requirements | 735.0 | 5,993.3 | 1,462.1 | 1,754.5 |
    | Statemachine | 698.6 | 7,869.9 | 4,520.9 | 3,524.1 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 5.7 | 46.2 | 177.3 | 44.3 |
    | DomainModel | 2.2 | 25.3 | 82.9 | 20.7 |
    | Requirements | 6.2 | 34.1 | 153.5 | 29.0 |
    | Statemachine | 2.1 | 14.3 | 113.9 | 28.5 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.109 | 0.073 | 0.189 | 15.228 | 5.936 | 50.558 |
    | DomainModel | 0.037 | 0.028 | 0.332 | 4.559 | 24.831 | 32.275 |
    | Requirements | <0.001 | <0.001 | 0.088 | 2.808 | 10.642 | 25.350 |
    | Statemachine | 0.028 | 0.026 | 0.030 | 2.795 | 5.484 | 24.436 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 167.1 → 1,629.5 (9.75×) | 120.2 → 804.0 (6.69×) | 189.7 → 1,939.6 (10.22×) |
    | 16 medium files | 178.4 → 1,109.6 (6.22×) | 127.5 → 754.4 (5.92×) | 191.0 → 1,267.9 (6.64×) |
    | 4 large files | 175.6 → 775.4 (4.42×) | 130.4 → 646.2 (4.96×) | 181.2 → 770.9 (4.26×) |
    | 822 mixed-size files | 167.9 → 1,243.5 (7.40×) | 123.4 → 738.4 (5.98×) | 192.9 → 1,461.2 (7.57×) |

Each Requirements document is built with a `.tst` document beside it, whose
tests cover every requirement, and the rates count the bytes of both: its
4 MiB case builds 5.3 MiB. The 4 MiB documents produced 4,984 diagnostics for
Arithmetics and none for the other languages. Editor timings cover direct
provider calls on those documents. Hover, definition, references and
completion sample several cursor positions.

In the workspaces, Requirements resolves references across files, and each of
its files has its tests file beside it, for about 21 MiB in all. DomainModel
and Statemachine resolve references within each file.

Memory comes from separate `--rss` runs: each process builds one document once,
cold, on the same 31 workers started beforehand, and the table keeps the lowest
of five runs. The columns give the resident memory the build adds, and the last
one divides it by the input of the 4 MiB case. A build only grows its memory,
so its peak is the same figure. WASI figures come from the Node.js process that
runs the module: they also count the code V8 compiles on first use, and memory
the module frees stays resident.

## Reproduce these measurements

Run the commands for your target from the repository root at the revision above.
The JSON report includes the actual input sizes and timings for each case.

=== "GCC"

    ```sh
    cmake --preset gcc-release -DCURSIV_MIMALLOC=ON
    cmake --build --preset gcc-release --target language_bench --parallel
    ./build/bench/language_bench \
      --sizes 16K,256K,4M --iterations 5 --single-workers 31 \
      --multi-bytes 16M --workers 0,1,2,4,8,31 --json gcc.json
    for language in arithmetics domainmodel requirements statemachine; do
      for size in 16K 256K 4M; do
        ./build/bench/language_bench --rss --sizes $size --single-workers 31 \
          --json gcc-rss-$language-$size.json $language
      done
    done
    ```

=== "Clang"

    ```sh
    cmake --preset clang-release -DCURSIV_MIMALLOC=ON
    cmake --build --preset clang-release --target language_bench --parallel
    ./build-clang/bench/language_bench \
      --sizes 16K,256K,4M --iterations 5 --single-workers 31 \
      --multi-bytes 16M --workers 0,1,2,4,8,31 --json clang.json
    for language in arithmetics domainmodel requirements statemachine; do
      for size in 16K 256K 4M; do
        ./build-clang/bench/language_bench --rss --sizes $size --single-workers 31 \
          --json clang-rss-$language-$size.json $language
      done
    done
    ```

=== "WASI"

    ```sh
    cmake -P tools/fetch-wasi-sdk.cmake
    LDFLAGS= cmake --preset wasi-release -DCURSIV_MIMALLOC=ON
    cmake --build --preset wasi-release --target language_bench --parallel
    node --no-warnings tools/wasi-run.mjs ./build-wasi/bench/language_bench \
      --sizes 16K,256K,4M --iterations 5 --single-workers 31 \
      --multi-bytes 16M --workers 0,1,2,4,8,31 --json wasi.json
    for language in arithmetics domainmodel requirements statemachine; do
      for size in 16K 256K 4M; do
        node --no-warnings tools/wasi-run.mjs ./build-wasi/bench/language_bench \
          --rss --sizes $size --single-workers 31 \
          --json wasi-rss-$language-$size.json $language
      done
    done
    ```

`--workers` selects workspace worker counts. Use `--no-multi` to skip workspaces.
