# Detailed benchmark results

These are the measurements behind the summary in
[Language benchmarks](README.md#results-for-the-example-languages).

The 24 December 2026 measurements use
[`9a3a1efe`](https://github.com/ydaveluy/cursiv/commit/9a3a1efe08a92caacbb5dee0b8658af46a8170fd)
with local changes to the parser, core, language server and benchmark.
All three targets ran the same generated inputs on an Intel Core i9-13900K
under Linux, using Release builds with mimalloc.

Throughput uses the actual input size in MiB (1,048,576 bytes per MiB)
divided by elapsed seconds. We ran each target five times. Each run reports
the fastest of five builds and its phase timings. We kept the highest
throughput for each cell, so phase rates can come from different builds.

Single-document builds and editor requests use 31 workers plus the calling
thread. For each editor request, the tables show the lowest mean time
across the five runs. Workspace results compare one thread with 32 threads
using the combined size of all files.

=== "GCC"

    GCC 16.2.1, native x86-64.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 129.4 | 154.5 | 161.3 |
    | DomainModel | 353.5 | 458.6 | 461.6 |
    | Requirements | 348.5 | 517.0 | 627.3 |
    | Statemachine | 464.8 | 643.4 | 686.5 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse | Index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|---:|
    | Arithmetics | 193.4 | 7,247.9 | 4,524.2 | 3,982.6 | 2,678.4 |
    | DomainModel | 814.7 | 4,065.9 | 2,088.6 | 7,337.1 | 35,756.0 |
    | Requirements | 1,304.4 | 4,609.0 | 8,290.1 | 6,096.8 | 3,091.7 |
    | Statemachine | 1,047.4 | 8,149.5 | 9,014.1 | 8,026.7 | 8,366.8 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 2.0 | 9.0 | 101.9 | 25.5 |
    | DomainModel | 0.6 | 4.8 | 55.1 | 13.8 |
    | Requirements | 0.9 | 6.5 | 75.5 | 14.3 |
    | Statemachine | 0.4 | 3.7 | 40.0 | 10.0 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.100 | 0.080 | 0.120 | 8.716 | 4.906 | 22.454 |
    | DomainModel | 0.041 | 0.030 | 0.188 | 2.057 | 9.568 | 9.720 |
    | Requirements | <0.001 | <0.001 | 0.043 | 1.500 | 2.476 | 5.799 |
    | Statemachine | 0.034 | 0.025 | 0.031 | 1.689 | 2.790 | 7.758 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 290.9 → 1,819.6 (6.26×) | 223.0 → 1,151.1 (5.16×) | 282.7 → 1,746.1 (6.18×) |
    | 16 medium files | 329.4 → 1,232.6 (3.74×) | 260.0 → 1,050.8 (4.04×) | 318.9 → 1,143.7 (3.59×) |
    | 4 large files | 311.9 → 1,041.5 (3.34×) | 253.9 → 1,032.0 (4.06×) | 286.0 → 906.7 (3.17×) |
    | 822 mixed-size files | 299.0 → 1,580.9 (5.29×) | 225.8 → 1,122.7 (4.97×) | 296.8 → 1,539.7 (5.19×) |

=== "Clang"

    Clang 23.1.7, native x86-64.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 117.5 | 144.0 | 145.5 |
    | DomainModel | 345.0 | 445.7 | 462.7 |
    | Requirements | 325.5 | 463.7 | 546.2 |
    | Statemachine | 410.8 | 576.6 | 606.4 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse | Index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|---:|
    | Arithmetics | 172.9 | 6,244.1 | 5,663.6 | 3,373.0 | 2,331.1 |
    | DomainModel | 814.3 | 4,444.5 | 2,045.0 | 6,176.5 | 35,348.7 |
    | Requirements | 1,179.5 | 4,516.3 | 7,129.0 | 5,177.3 | 2,698.2 |
    | Statemachine | 939.1 | 7,919.4 | 9,236.7 | 5,359.0 | 8,769.8 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 1.8 | 8.9 | 101.6 | 25.4 |
    | DomainModel | 0.5 | 4.8 | 54.8 | 13.7 |
    | Requirements | 0.9 | 6.4 | 75.3 | 14.2 |
    | Statemachine | 0.4 | 3.6 | 40.3 | 10.1 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.093 | 0.080 | 0.131 | 8.686 | 4.150 | 22.273 |
    | DomainModel | 0.039 | 0.029 | 0.188 | 2.018 | 10.480 | 9.582 |
    | Requirements | <0.001 | <0.001 | 0.049 | 1.526 | 2.809 | 6.490 |
    | Statemachine | 0.030 | 0.023 | 0.028 | 1.799 | 2.863 | 7.761 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 288.3 → 1,807.6 (6.27×) | 203.8 → 1,132.8 (5.56×) | 263.0 → 1,726.0 (6.56×) |
    | 16 medium files | 325.9 → 1,259.5 (3.86×) | 236.7 → 1,025.5 (4.33×) | 284.2 → 1,152.8 (4.06×) |
    | 4 large files | 313.3 → 1,035.6 (3.31×) | 234.7 → 1,055.3 (4.50×) | 261.4 → 871.7 (3.33×) |
    | 822 mixed-size files | 291.6 → 1,571.8 (5.39×) | 212.8 → 1,097.1 (5.16×) | 269.1 → 1,498.4 (5.57×) |

=== "WASI"

    Clang 23.1.6 from wasi-sdk 35.0, targeting `wasm32-wasip1-threads` and running on Node.js 26.15.0.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 62.4 | 87.3 | 96.2 |
    | DomainModel | 168.5 | 229.8 | 251.5 |
    | Requirements | 203.1 | 340.8 | 411.6 |
    | Statemachine | 231.5 | 392.9 | 440.9 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse | Index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|---:|
    | Arithmetics | 109.2 | 3,009.4 | 5,162.8 | 5,498.7 | 2,118.8 |
    | DomainModel | 411.4 | 2,059.1 | 1,417.9 | 3,639.2 | 29,164.3 |
    | Requirements | 1,004.8 | 2,825.7 | 6,619.6 | 4,172.9 | 1,577.2 |
    | Statemachine | 659.1 | 4,841.1 | 7,109.5 | 4,310.9 | 8,839.1 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 11.0 | 58.9 | 187.5 | 46.9 |
    | DomainModel | 4.0 | 25.5 | 77.8 | 19.4 |
    | Requirements | 4.0 | 29.5 | 151.8 | 28.7 |
    | Statemachine | 4.0 | 19.7 | 125.3 | 31.3 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.101 | 0.063 | 0.170 | 16.495 | 4.384 | 28.164 |
    | DomainModel | 0.040 | 0.030 | 0.290 | 4.576 | 9.788 | 16.620 |
    | Requirements | 0.001 | 0.001 | 0.083 | 2.487 | 2.733 | 13.461 |
    | Statemachine | 0.030 | 0.024 | 0.032 | 2.982 | 2.265 | 13.247 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 157.4 → 1,862.7 (11.83×) | 133.5 → 863.0 (6.46×) | 175.8 → 2,018.2 (11.48×) |
    | 16 medium files | 175.7 → 1,341.6 (7.63×) | 153.0 → 803.7 (5.25×) | 190.0 → 1,353.3 (7.12×) |
    | 4 large files | 172.9 → 823.7 (4.76×) | 155.8 → 754.3 (4.84×) | 179.0 → 860.6 (4.81×) |
    | 822 mixed-size files | 163.3 → 1,398.9 (8.56×) | 137.2 → 820.7 (5.98×) | 179.7 → 1,497.6 (8.33×) |

Each Requirements build includes a `.tst` file covering every requirement.
The 4 MiB case totals 5.3 MiB with that file. Arithmetics produces 4,984
diagnostics at 4 MiB. The other three languages produce none.

Editor timings cover direct calls to providers on the validated main
document alone. Hover, definition, references and completion sample
several cursor positions. Requests run one at a time.

The workspace rows count primary files. Requirements adds one test file
per primary file, for about 21 MiB in total, and resolves references across
files. DomainModel and Statemachine resolve references within each file.

The memory tables report the lowest increase in resident memory (RSS)
across five cold builds. Each build runs in a fresh process with 31 workers
already started. The last column divides the increase by the actual input
size of the 4 MiB case. WASI measurements include the Node.js host and the
code V8 compiles on first use.

## Reproduce these measurements

Run the commands for your target from the repository root. Each example
shows one pass. For the tables above, we ran the benchmark commands five
times and saved each pass in separate JSON files. The reports include
the actual input sizes.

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
    cmake --preset wasi-release -DCURSIV_MIMALLOC=ON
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
