# What a WASI program needs, whichever compiler its toolchain names. `cursivWasi`
# carries it to every target that links Cursiv.

# The shared memory starts at its full size, a multiple of 65536 up to 4 GiB,
# and never grows: V8 shows the pages one thread adds late to the atomic and
# bulk-memory accesses of the others. Untouched pages use no physical memory.
set(CURSIV_WASI_MAX_MEMORY 2147483648 CACHE STRING
    "Shared-memory size handed to the linker (bytes)")
# The linker's default stack is 64 KiB, which recursive AST walks and large
# frames overrun: past it the stack pointer wraps into data and a store traps.
set(CURSIV_WASI_STACK 1048576 CACHE STRING
    "Stack reserved for a wasm executable's main thread (bytes)")

add_library(cursivWasi INTERFACE)
# Every unit reads 16 bytes at a time through the lexer's inline lane helpers,
# which must have one definition.
target_compile_options(cursivWasi INTERFACE -msimd128)
# Cursiv throws: Clang selects the wasi-sdk's exception libraries by its option,
# and the scheme they are built with. An LTO link would lose both settings:
# https://github.com/WebAssembly/wasi-sdk/issues/629
target_compile_options(cursivWasi INTERFACE -fno-lto
    "$<$<CXX_COMPILER_ID:Clang>:SHELL:-fwasm-exceptions -mllvm -wasm-use-legacy-eh=false>")
# Clang would run `wasm-opt`, which merges a lexer into one function that a
# WebAssembly engine takes long to compile.
target_link_options(cursivWasi INTERFACE -fno-lto
    "$<$<CXX_COMPILER_ID:Clang>:-fwasm-exceptions;--no-wasm-opt>")
target_link_libraries(cursivWasi INTERFACE $<$<CXX_COMPILER_ID:Clang>:unwind>)
# The memory is imported so that the runner can hand it to each worker. A Release
# module keeps no names or DWARF, a sysroot library's included.
target_link_options(cursivWasi INTERFACE
    "LINKER:--import-memory,--initial-memory=${CURSIV_WASI_MAX_MEMORY},--max-memory=${CURSIV_WASI_MAX_MEMORY}"
    "LINKER:-z,stack-size=${CURSIV_WASI_STACK}"
    "$<$<CONFIG:Release>:LINKER:--strip-all>")

# Tests run under Node.js.
find_program(CURSIV_NODE node)
if(CURSIV_NODE)
  cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH _root)
  set(CMAKE_CROSSCOMPILING_EMULATOR
      ${CURSIV_NODE} --no-warnings ${_root}/tools/wasi-run.mjs CACHE INTERNAL "")
endif()
