if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
  cursiv_test(WasiThreads_integration_test integration/WasiThreads_integration_test.cpp)
  set_tests_properties(WasiThreads_integration_test PROPERTIES TIMEOUT 30)
  foreach(_mode IN ITEMS worker-exit7 worker-trap)
    add_test(NAME WasiThreads_${_mode} COMMAND WasiThreads_integration_test ${_mode})
    set_tests_properties(WasiThreads_${_mode} PROPERTIES WILL_FAIL TRUE TIMEOUT 5)
  endforeach()
endif()

# Every shipped language server keeps each stack frame far under the wasm
# stack, a fixed reservation that a larger frame traps past.
if(CMAKE_SYSTEM_NAME STREQUAL "WASI" AND CURSIV_NODE)
  set(CURSIV_WASM_FRAME_LIMIT 16384)
  get_filename_component(_cursiv_sdk_bin ${CMAKE_CXX_COMPILER} DIRECTORY)
  find_program(CURSIV_WASM_OBJDUMP llvm-objdump HINTS ${_cursiv_sdk_bin})
  if(NOT CURSIV_WASM_OBJDUMP)
    message(STATUS "cursiv: no llvm-objdump, the stack-frame lane is skipped")
  endif()
  add_test(NAME wasm_stack_frames COMMAND ${CURSIV_NODE}
      ${CURSIV_SOURCE_ROOT}/tools/wasm-frames.mjs "${CURSIV_WASM_OBJDUMP}"
      ${CURSIV_WASM_FRAME_LIMIT}
      $<TARGET_FILE:arithmetics_lsp> $<TARGET_FILE:domainmodel_lsp>
      $<TARGET_FILE:requirements_lsp> $<TARGET_FILE:statemachine_lsp>)
  set_tests_properties(wasm_stack_frames PROPERTIES SKIP_RETURN_CODE 77
      TIMEOUT 120)
endif()

if(TARGET cursivAllocator)
  cursiv_test(Allocator_integration_test integration/Allocator_integration_test.cpp)
  target_include_directories(Allocator_integration_test SYSTEM PRIVATE
      $<TARGET_PROPERTY:cursivAllocator,INCLUDE_DIRECTORIES>)
  # A debug allocator prints what it finds wrong and goes on.
  set_tests_properties(Allocator_integration_test PROPERTIES TIMEOUT 60
      FAIL_REGULAR_EXPRESSION "mimalloc: (warning|error)")
  if(NOT CMAKE_CROSSCOMPILING)
    FetchContent_GetProperties(cursiv_mimalloc SOURCE_DIR _allocator_source)
    add_test(NAME allocator_consumer_test COMMAND ${CMAKE_COMMAND}
        -DCURSIV=${CURSIV_SOURCE_ROOT}
        -DCORE=$<TARGET_FILE:cursivCore>
        -DMIMALLOC_SOURCE=${_allocator_source}
        -DCXX=${CMAKE_CXX_COMPILER}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/integration/allocator-build
        -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/allocator_test.cmake)
    set_tests_properties(allocator_consumer_test PROPERTIES TIMEOUT 120)
  endif()
endif()

# A language made by the packed scaffolder, then a project outside this tree
# that fetches Cursiv and joins that build: Cursiv is compiled once for both.
# Host only: the tests configure other CMake projects.
if(NOT CMAKE_CROSSCOMPILING)
  set(_scaffold ${CMAKE_CURRENT_BINARY_DIR}/integration/scaffold)
  # The consumer's own flags, which the shared build compiles Cursiv under.
  string(JOIN " " _flags -fstack-protector-strong
      -Werror=c++23-extensions -Werror=c++26-extensions)
  # Both tests judge the build, not the code: they compile without optimisation
  # and read the dependency this build fetched.
  set(_options "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -DNDEBUG"
      -DCURSIV_MIMALLOC=$<TARGET_EXISTS:cursivAllocator>)
  if(TARGET cursivAllocator)
    list(APPEND _options -DFETCHCONTENT_SOURCE_DIR_CURSIV_MIMALLOC=${_allocator_source})
  endif()

  # The new language, taken through its README: configure, generate,
  # configure, build, parse. Its build takes every core: it runs alone.
  add_test(NAME scaffold_test COMMAND ${CMAKE_COMMAND}
      -DGENERATE=${CURSIV_SOURCE_ROOT}/cmake/GenerateScaffold.cmake
      -DWORK=${_scaffold}
      -DCURSIV=${CURSIV_SOURCE_ROOT}
      -DCXX=${CMAKE_CXX_COMPILER}
      "-DFLAGS=${_flags}"
      "-DOPTIONS=${_options}"
      # This build, which the test installs, and what its libraries link under.
      -DBUILD=${CMAKE_BINARY_DIR}
      -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
      "-DBUILD_FLAGS=${CMAKE_CXX_FLAGS}"
      "-DBUILD_LINK_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/scaffold_test.cmake)
  set_tests_properties(scaffold_test PROPERTIES TIMEOUT 900
      RUN_SERIAL TRUE FIXTURES_SETUP scaffold_build)

  add_test(NAME fetchcontent_test COMMAND ${CMAKE_COMMAND}
      -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/integration/consumer
      -DWORK=${CMAKE_CURRENT_BINARY_DIR}/integration/consumer-build
      -DPROJECT=${_scaffold}/no
      -DCURSIV=${CURSIV_SOURCE_ROOT}
      -DCXX=${CMAKE_CXX_COMPILER}
      "-DFLAGS=${_flags}"
      "-DOPTIONS=${_options}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/fetchcontent_test.cmake)
  set_tests_properties(fetchcontent_test PROPERTIES TIMEOUT 600
      FIXTURES_REQUIRED scaffold_build)
endif()
