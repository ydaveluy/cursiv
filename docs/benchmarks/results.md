# Detailed benchmark results

These are the measurements behind the summary in
[Language benchmarks](README.md#results-for-the-example-languages).

The 25 December 2026 measurements use
[`1c60ae1e`](https://github.com/ydaveluy/cursiv/commit/1c60ae1e8ecb48dbd7454d970f939daf459ee006).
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
    | Arithmetics | 133.8 | 160.3 | 163.0 |
    | DomainModel | 374.8 | 482.7 | 487.6 |
    | Requirements | 364.4 | 542.9 | 605.6 |
    | Statemachine | 512.2 | 669.3 | 671.7 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse | Index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|---:|
    | Arithmetics | 195.3 | 8,341.9 | 5,600.8 | 3,706.8 | 2,788.9 |
    | DomainModel | 844.6 | 4,291.6 | 2,507.7 | 6,590.2 | 25,397.2 |
    | Requirements | 1,315.0 | 5,440.3 | 8,253.6 | 5,866.0 | 2,472.3 |
    | Statemachine | 1,072.6 | 8,581.6 | 9,544.0 | 7,386.5 | 8,272.6 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 1.8 | 8.6 | 101.1 | 25.3 |
    | DomainModel | 0.6 | 4.8 | 55.7 | 13.9 |
    | Requirements | 0.8 | 6.5 | 75.8 | 14.3 |
    | Statemachine | 0.5 | 3.6 | 40.1 | 10.0 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.099 | 0.071 | 0.124 | 8.308 | 4.434 | 21.473 |
    | DomainModel | 0.038 | 0.027 | 0.176 | 1.963 | 9.350 | 9.147 |
    | Requirements | <0.001 | <0.001 | 0.042 | 1.421 | 2.985 | 5.754 |
    | Statemachine | 0.032 | 0.029 | 0.035 | 1.636 | 2.833 | 7.345 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 311.3 → 1,830.6 (5.88×) | 233.0 → 1,146.2 (4.92×) | 299.3 → 1,762.8 (5.89×) |
    | 16 medium files | 340.0 → 1,261.8 (3.71×) | 267.9 → 1,022.0 (3.82×) | 336.0 → 1,188.0 (3.54×) |
    | 4 large files | 326.2 → 1,039.4 (3.19×) | 269.9 → 1,047.6 (3.88×) | 294.2 → 911.5 (3.10×) |
    | 822 mixed-size files | 312.1 → 1,591.7 (5.10×) | 239.6 → 1,120.9 (4.68×) | 307.5 → 1,529.3 (4.97×) |

=== "Clang"

    Clang 23.1.7, native x86-64.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 124.1 | 147.2 | 152.2 |
    | DomainModel | 373.8 | 486.4 | 502.1 |
    | Requirements | 336.6 | 498.0 | 532.6 |
    | Statemachine | 438.8 | 612.3 | 651.6 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse | Index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|---:|
    | Arithmetics | 182.5 | 6,890.8 | 5,598.5 | 3,801.1 | 2,354.0 |
    | DomainModel | 883.5 | 5,237.7 | 2,380.8 | 6,127.7 | 27,154.0 |
    | Requirements | 1,129.0 | 5,201.2 | 8,039.5 | 5,159.2 | 2,720.1 |
    | Statemachine | 1,053.5 | 8,778.2 | 8,339.9 | 6,272.7 | 8,438.1 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 1.6 | 8.6 | 101.1 | 25.3 |
    | DomainModel | 0.5 | 4.8 | 55.4 | 13.9 |
    | Requirements | 0.8 | 6.4 | 76.1 | 14.4 |
    | Statemachine | 0.4 | 3.6 | 40.4 | 10.1 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.094 | 0.081 | 0.131 | 8.414 | 4.342 | 22.054 |
    | DomainModel | 0.037 | 0.026 | 0.178 | 1.982 | 11.943 | 9.557 |
    | Requirements | <0.001 | <0.001 | 0.047 | 1.514 | 2.381 | 6.378 |
    | Statemachine | 0.029 | 0.030 | 0.029 | 1.744 | 2.890 | 7.628 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 299.7 → 1,836.4 (6.13×) | 213.6 → 1,140.6 (5.34×) | 279.4 → 1,750.0 (6.26×) |
    | 16 medium files | 341.3 → 1,231.1 (3.61×) | 248.7 → 1,005.9 (4.04×) | 309.2 → 1,147.6 (3.71×) |
    | 4 large files | 326.2 → 1,008.0 (3.09×) | 249.3 → 1,028.4 (4.13×) | 276.1 → 905.2 (3.28×) |
    | 822 mixed-size files | 308.4 → 1,620.9 (5.26×) | 220.9 → 1,118.7 (5.06×) | 288.3 → 1,561.6 (5.42×) |

=== "WASI"

    Clang 23.1.6 from wasi-sdk 35.0, targeting `wasm32-wasip1-threads` and running on Node.js 26.15.0.

    **Whole-document build (MiB/s)**

    | Language | 16 KiB | 256 KiB | 4 MiB |
    |---|---:|---:|---:|
    | Arithmetics | 64.3 | 90.7 | 99.2 |
    | DomainModel | 174.5 | 237.2 | 277.9 |
    | Requirements | 211.7 | 350.9 | 409.4 |
    | Statemachine | 241.2 | 419.4 | 470.5 |

    **Build phases of a 4 MiB document (MiB/s)**

    | Language | Parse | Index | Scopes | Link | Validation |
    |---|---:|---:|---:|---:|---:|
    | Arithmetics | 112.1 | 4,668.5 | 4,442.4 | 5,370.3 | 2,156.8 |
    | DomainModel | 448.0 | 2,424.0 | 1,661.2 | 3,773.9 | 33,664.9 |
    | Requirements | 1,046.9 | 3,192.2 | 6,242.8 | 3,792.6 | 1,388.3 |
    | Statemachine | 701.7 | 5,506.6 | 7,199.1 | 5,236.0 | 8,364.7 |

    **Memory of one cold build (MiB)**

    | Language | 16 KiB | 256 KiB | 4 MiB | Bytes per input byte |
    |---|---:|---:|---:|---:|
    | Arithmetics | 9.1 | 55.8 | 185.6 | 46.4 |
    | DomainModel | 4.0 | 25.6 | 77.7 | 19.4 |
    | Requirements | 4.0 | 29.7 | 169.8 | 32.1 |
    | Statemachine | 2.4 | 17.5 | 122.1 | 30.5 |

    **Editor requests on a validated 4 MiB document (mean ms per call)**

    | Language | Hover | Definition | References | Completion | Document symbols | Semantic tokens (full) |
    |---|---:|---:|---:|---:|---:|---:|
    | Arithmetics | 0.113 | 0.083 | 0.181 | 16.059 | 4.255 | 27.984 |
    | DomainModel | 0.036 | 0.025 | 0.286 | 4.429 | 9.598 | 16.176 |
    | Requirements | 0.001 | 0.001 | 0.076 | 2.409 | 2.886 | 13.079 |
    | Statemachine | 0.030 | 0.023 | 0.030 | 2.924 | 2.535 | 13.462 |

    **16 MiB workspaces (MiB/s at 1 → 32 threads, with speedup)**

    | Workspace | DomainModel | Requirements | Statemachine |
    |---|---:|---:|---:|
    | 1,024 small files | 167.1 → 1,987.7 (11.89×) | 139.0 → 876.6 (6.31×) | 188.2 → 2,061.3 (10.95×) |
    | 16 medium files | 187.6 → 1,452.6 (7.74×) | 162.6 → 845.1 (5.20×) | 200.6 → 1,351.1 (6.74×) |
    | 4 large files | 183.3 → 859.5 (4.69×) | 164.7 → 754.1 (4.58×) | 188.3 → 870.0 (4.62×) |
    | 822 mixed-size files | 172.3 → 1,483.9 (8.61×) | 143.7 → 833.1 (5.80×) | 193.2 → 1,541.0 (7.98×) |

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
