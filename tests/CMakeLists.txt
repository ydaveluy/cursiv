# Behaviour tests do not need the backend cost of full Release optimisation.
add_compile_options($<$<CONFIG:Release>:-O1>)
# `-fsanitize=undefined` implies this flag, under which g++ cannot compare
# addresses in a constant expression: no grammar may need that.
add_compile_options($<$<CXX_COMPILER_ID:GNU>:-fno-delete-null-pointer-checks>)

# Unit tests skip Binaryen, which Clang runs at link; benchmarks in the sibling
# directory keep it.
if(CMAKE_SYSTEM_NAME STREQUAL "WASI" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  add_link_options(--no-wasm-opt)
endif()

include(cmake/Helpers.cmake)
cursiv_test(LexSuffixSession_test engines/shared/LexSuffixSession_test.cpp)
cursiv_test(Cactus_test engines/shared/Cactus_test.cpp)
cursiv_test(AdaptiveLr_test engines/shared/AdaptiveLr_test.cpp cursiv::gen)
cursiv_grammar(asciiword engines/shared/AsciiWordGrammar.hpp tasciiword::Words)
cursiv_grammar(asciiwordbytes engines/shared/AsciiWordGrammar.hpp tasciiword::Bytes)
cursiv_test(AsciiWord_test engines/shared/AsciiWord_test.cpp
    asciiwordGenerated asciiwordbytesGenerated)

# include() keeps relative paths rooted here.
include(cmake/BatchGenerators.cmake)
foreach(_suite IN ITEMS Core Shared Workspace Torture Services Integration
                        Regressions)
  include(cmake/${_suite}.cmake)
endforeach()

# After the suites, so the batcher sees the options they set on their targets.
if(CMAKE_CROSSCOMPILING)
  cursiv_host_manifest("include(\"${CMAKE_CURRENT_SOURCE_DIR}/cmake/BatchGenerators.cmake\")")
  cursiv_host_manifest("cursiv_batch_test_generators()")
else()
  cursiv_batch_test_generators()
endif()

include(cmake/BatchLanguages.cmake)
include(cmake/BatchTests.cmake)
cursiv_batch_tests()

option(CURSIV_LIBFUZZER "Build the libFuzzer harnesses (clang)" OFF)
if(CURSIV_LIBFUZZER)
  add_subdirectory(fuzz)
endif()
