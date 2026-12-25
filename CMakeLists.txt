cmake_minimum_required(VERSION 3.30)
# The version is written once, in the header a language can test.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    src/core/cursiv/Version.hpp)
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/src/core/cursiv/Version.hpp"
    _cursiv_version
    REGEX "^#define CURSIV_VERSION_(MAJOR|MINOR|PATCH) [0-9]+$")
list(TRANSFORM _cursiv_version REPLACE "^#define CURSIV_VERSION_[A-Z]+ " "")
list(JOIN _cursiv_version "." _cursiv_version)
project(cursiv VERSION ${_cursiv_version} LANGUAGES CXX)

option(CURSIV_BUILD_TESTS "Build Cursiv's tests" ${PROJECT_IS_TOP_LEVEL})
option(CURSIV_WARNINGS_AS_ERRORS
    "Treat compiler warnings as errors"
    ${PROJECT_IS_TOP_LEVEL})

if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 20)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT DEFINED CMAKE_CXX_EXTENSIONS)
  set(CMAKE_CXX_EXTENSIONS OFF)
endif()
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra)
endif()
if(CURSIV_WARNINGS_AS_ERRORS)
  set(CMAKE_COMPILE_WARNING_AS_ERROR ON)
endif()

find_program(CURSIV_CCACHE ccache)
if(CURSIV_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  set(CMAKE_CXX_COMPILER_LAUNCHER ${CURSIV_CCACHE})
endif()

include(GNUInstallDirs)
add_subdirectory(src)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CursivGrammar.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CursivBenchmark.cmake)

# Cross builds configure a native tree containing only their generators.
if(CURSIV_HOST_MANIFEST)
  include(${CURSIV_HOST_MANIFEST})
  return()
endif()

# The license notices of what a language's executables hold, to ship with them.
set(_notices ${CMAKE_BINARY_DIR}/cursiv-licenses)
configure_file(LICENSE ${_notices}/cursiv.LICENSE COPYONLY)
foreach(_name IN ITEMS lsp-specification unicode)
  configure_file(cmake/licenses/${_name}.LICENSE ${_notices}/${_name}.LICENSE COPYONLY)
endforeach()
if(TARGET cursivAllocator)
  FetchContent_GetProperties(cursiv_mimalloc SOURCE_DIR _mimalloc)
  configure_file(${_mimalloc}/LICENSE ${_notices}/mimalloc.LICENSE COPYONLY)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
  configure_file(cmake/licenses/wasi-libc.LICENSE ${_notices}/wasi-libc.LICENSE COPYONLY)
endif()

# Cursiv's own native build installs as a CMake package.
if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_CROSSCOMPILING)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CursivInstall.cmake)
endif()

# Enable testing before entering examples, which declare tests too.
if(CURSIV_BUILD_TESTS)
  enable_testing()
endif()

# Tests use example languages; benchmarks use test fixtures.
if(PROJECT_IS_TOP_LEVEL OR CURSIV_BUILD_TESTS)
  add_subdirectory(examples)
endif()

if(CURSIV_BUILD_TESTS)
  add_subdirectory(tests)
endif()

if(PROJECT_IS_TOP_LEVEL)
  add_subdirectory(bench)
endif()
