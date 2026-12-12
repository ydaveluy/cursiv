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
an editor: the times then show the latency of one edit rather than the speed
of back-to-back builds. Use `--no-lsp` to skip editor requests, or
`--json bench.json` or `--csv bench.csv` to save the results. Run `--help` for
the full option list.

## Read the output

For each document, the benchmark prints:

- **Pipeline**: the time of each build phase, in milliseconds, and its speed
  in MiB/s, all taken from the fastest build, or from the median build with
  `--pause`. `parse+index` parses the text and indexes the exported names,
  then `scopes`, `link` and `validate` run. `build` is the whole document
  build.
- **Document**: the resolved references and the diagnostics the build
  produced. Diagnostics are part of the measured work.
- **LSP providers**: the time of each editor request on the validated
  document: minimum, average and maximum over the repeated runs.

On Linux, when the processor's counters can be read, the pipeline also shows
cycles and instructions per byte, and a **Hardware** block gives the counters
of the whole build.

## Framework results

On 12 December 2026, all three targets ran the same generated inputs on an
Intel Core i9-13900K under Linux. Each used a Release build with mimalloc.
[Measured revision of `main` (`d4cf6ddb`)](https://github.com/ydaveluy/cursiv/commit/d4cf6ddb326c48ec9e3a4dc166d9dfb03ddc7121).

Build throughput is the actual input size in MiB (1,048,576 bytes per MiB)
divided by elapsed seconds. Build and phase rates come from the fastest of
five complete builds. Single-document builds use 31 workers plus the calling
thread. Workspace figures use the combined size of all files and show the
calling thread alone, then the same build with 31 workers added.

=== "GCC"

    GCC 16.2.1, native x86-64.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 73.2 | 77.4 | 64.9 |
    | DomainModel | 283.7 | 384.6 | 323.2 |
    | Requirements | 312.7 | 458.3 | 353.5 |
    | Statemachine | 328.4 | 482.1 | 382.1 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse + index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|
    | Arithmetics | 138.3 | 1,152.8 | 895.7 | 161.7 |
    | DomainModel | 705.6 | 1,280.1 | 2,823.2 | 1,846.9 |
    | Requirements | 840.6 | 2,082.5 | 2,668.6 | 1,274.6 |
    | Statemachine | 893.8 | 3,445.4 | 1,963.5 | 1,430.8 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.126 | 0.081 | 0.147 | 12.224 | 6.073 | 38.614 |
    | DomainModel | 0.024 | 0.015 | 0.184 | 2.095 | 17.331 | 20.438 |
    | Requirements | <0.001 | <0.001 | 0.042 | 1.901 | 8.711 | 15.656 |
    | Statemachine | 0.038 | 0.028 | 0.040 | 1.882 | 6.716 | 16.438 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 237.5 → 1,334.5 (5.62×) | 208.1 → 1,203.4 (5.78×) | 239.2 → 1,389.5 (5.81×) |
    | 16 medium files | 244.3 → 936.2 (3.83×) | 235.8 → 795.4 (3.37×) | 231.3 → 910.4 (3.94×) |
    | 4 large files | 233.8 → 711.5 (3.04×) | 222.8 → 594.0 (2.67×) | 210.3 → 619.0 (2.94×) |
    | 822 mixed-size files | 237.9 → 1,082.5 (4.55×) | 218.6 → 1,010.5 (4.62×) | 238.6 → 1,130.8 (4.74×) |

=== "Clang"

    Clang 23.1.5, native x86-64.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 65.6 | 67.7 | 59.3 |
    | DomainModel | 273.2 | 338.5 | 314.7 |
    | Requirements | 297.0 | 428.7 | 336.0 |
    | Statemachine | 298.7 | 427.1 | 376.9 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse + index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|
    | Arithmetics | 145.3 | 1,082.0 | 791.1 | 128.4 |
    | DomainModel | 680.2 | 1,223.9 | 2,811.4 | 1,868.5 |
    | Requirements | 750.0 | 1,949.7 | 2,673.0 | 1,323.9 |
    | Statemachine | 836.7 | 3,391.1 | 2,013.0 | 1,501.1 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.103 | 0.064 | 0.147 | 12.349 | 7.155 | 36.966 |
    | DomainModel | 0.020 | 0.015 | 0.205 | 2.160 | 19.188 | 19.775 |
    | Requirements | <0.001 | <0.001 | 0.043 | 2.008 | 9.688 | 15.726 |
    | Statemachine | 0.039 | 0.032 | 0.049 | 2.174 | 5.387 | 16.342 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 231.7 → 1,352.7 (5.84×) | 201.6 → 1,206.6 (5.99×) | 224.8 → 1,400.0 (6.23×) |
    | 16 medium files | 230.8 → 946.6 (4.10×) | 225.6 → 800.0 (3.55×) | 224.6 → 911.0 (4.06×) |
    | 4 large files | 236.2 → 778.6 (3.30×) | 222.3 → 648.9 (2.92×) | 198.4 → 600.0 (3.02×) |
    | 822 mixed-size files | 237.2 → 1,159.1 (4.89×) | 204.4 → 1,032.0 (5.05×) | 230.7 → 1,216.1 (5.27×) |

=== "WASI"

    Clang 23.1.6 from wasi-sdk 35.0, targeting `wasm32-wasip1-threads` and running on Node.js 26.15.0.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 39.3 | 43.7 | 45.3 |
    | DomainModel | 142.2 | 182.4 | 203.4 |
    | Requirements | 180.9 | 266.9 | 276.4 |
    | Statemachine | 175.7 | 289.6 | 281.1 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse + index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|
    | Arithmetics | 103.5 | 891.7 | 772.0 | 100.2 |
    | DomainModel | 363.7 | 1,147.4 | 1,290.4 | 1,921.1 |
    | Requirements | 552.3 | 2,347.0 | 1,328.3 | 1,592.1 |
    | Statemachine | 713.2 | 2,842.3 | 832.6 | 1,660.1 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.142 | 0.083 | 0.186 | 16.064 | 5.417 | 54.103 |
    | DomainModel | 0.025 | 0.021 | 0.312 | 4.691 | 24.185 | 32.942 |
    | Requirements | <0.001 | <0.001 | 0.065 | 3.140 | 10.858 | 27.064 |
    | Statemachine | 0.043 | 0.026 | 0.046 | 2.964 | 5.477 | 26.030 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 136.2 → 1,373.8 (10.09×) | 143.0 → 1,310.4 (9.16×) | 151.8 → 1,607.0 (10.59×) |
    | 16 medium files | 146.1 → 945.9 (6.47×) | 164.2 → 996.3 (6.07×) | 156.3 → 994.2 (6.36×) |
    | 4 large files | 146.0 → 586.2 (4.02×) | 154.7 → 600.1 (3.88×) | 133.5 → 687.0 (5.15×) |
    | 822 mixed-size files | 138.5 → 1,004.1 (7.25×) | 146.7 → 944.6 (6.44×) | 154.2 → 1,167.3 (7.57×) |

The 4 MiB documents produced 4,984 diagnostics for Arithmetics, none for
DomainModel, 70,067 for Requirements and 14,528 for Statemachine. Editor
timings cover direct provider calls on those documents. Hover, definition,
references and completion sample several cursor positions.

In the workspaces, Requirements resolves references across files. DomainModel
and Statemachine resolve them within each file.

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
    ```

=== "Clang"

    ```sh
    cmake --preset clang-release -DCURSIV_MIMALLOC=ON
    cmake --build --preset clang-release --target language_bench --parallel
    ./build-clang/bench/language_bench \
      --sizes 16K,256K,4M --iterations 5 --single-workers 31 \
      --multi-bytes 16M --workers 0,1,2,4,8,31 --json clang.json
    ```

=== "WASI"

    ```sh
    cmake -P tools/fetch-wasi-sdk.cmake
    LDFLAGS= cmake --preset wasi-release -DCURSIV_MIMALLOC=ON
    cmake --build --preset wasi-release --target language_bench --parallel
    node --no-warnings tools/wasi-run.mjs ./build-wasi/bench/language_bench \
      --sizes 16K,256K,4M --iterations 5 --single-workers 31 \
      --multi-bytes 16M --workers 0,1,2,4,8,31 --json wasi.json
    ```

`--workers` selects workspace worker counts. Use `--no-multi` to skip workspaces.
