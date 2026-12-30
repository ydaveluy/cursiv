# One section per function and variable: a program keeps only those it uses.
# MSVC does so by default in Release.
if(NOT MSVC)
  add_compile_options(-ffunction-sections -fdata-sections)
endif()

# Each package has its own include root, `<package>/`, under which its headers
# are `cursiv/<package>/...`: a target reads only the packages it links.

# Core, the base of every other package.
file(GLOB_RECURSE CURSIV_CORE_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/core/cursiv/*.cpp)
add_library(cursivCore STATIC ${CURSIV_CORE_SOURCES})
add_library(cursiv::core ALIAS cursivCore)
file(GLOB_RECURSE _core_headers CONFIGURE_DEPENDS core/*.hpp)
target_sources(cursivCore PUBLIC FILE_SET HEADERS BASE_DIRS core FILES ${_core_headers})
target_compile_features(cursivCore PUBLIC cxx_std_20)
find_package(Threads REQUIRED)
target_link_libraries(cursivCore PUBLIC Threads::Threads)
if(NOT MSVC)
  target_link_options(cursivCore INTERFACE
      $<IF:$<PLATFORM_ID:Darwin>,LINKER:-dead_strip,LINKER:--gc-sections>)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
  include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/CursivWasi.cmake)
  target_link_libraries(cursivCore PUBLIC cursivWasi)
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/CursivAllocator.cmake)

# The parser engine. A generated language links its runtime; a language's
# generator links what builds a parser, which the runtime is no part of.
set(_engine ${CMAKE_CURRENT_SOURCE_DIR}/engine/cursiv/engine)
add_library(cursivEngine STATIC
    ${_engine}/ast/AstBuilder.cpp
    ${_engine}/completion/Caret.cpp
    ${_engine}/parser/LanguageParser.cpp
    ${_engine}/parser/Match.cpp
    ${_engine}/parser/Parse.cpp
    ${_engine}/parser/Split.cpp
    ${_engine}/recovery/Repair.cpp
    ${_engine}/recovery/Typos.cpp
    ${_engine}/recovery/Unclosed.cpp)
add_library(cursiv::engine ALIAS cursivEngine)
file(GLOB_RECURSE _engine_headers CONFIGURE_DEPENDS engine/*.hpp)
target_sources(cursivEngine PUBLIC FILE_SET HEADERS BASE_DIRS engine FILES ${_engine_headers})
target_link_libraries(cursivEngine PUBLIC cursiv::core)

add_library(cursivGen STATIC EXCLUDE_FROM_ALL
    ${_engine}/ast/EmitAst.cpp
    ${_engine}/generator/Generate.cpp
    ${_engine}/generator/GrammarPrinter.cpp
    ${_engine}/generator/TextMate.cpp
    ${_engine}/grammar/GrammarImage.cpp
    ${_engine}/grammar/Lower.cpp
    ${_engine}/grammar/Optimize.cpp
    ${_engine}/grammar/WritesOnce.cpp
    ${_engine}/lexer/CharClass.cpp
    ${_engine}/lexer/LexAutomaton.cpp
    ${_engine}/parser/Closers.cpp
    ${_engine}/parser/EmitDrive.cpp
    ${_engine}/parser/InsertOrder.cpp
    ${_engine}/parser/Lr1.cpp
    ${_engine}/parser/Pack.cpp
    ${_engine}/parser/Prefixes.cpp)
add_library(cursiv::gen ALIAS cursivGen)
target_sources(cursivGen PUBLIC FILE_SET HEADERS BASE_DIRS engine FILES ${_engine_headers})
target_link_libraries(cursivGen PUBLIC cursiv::core)
# The emitter only writes source files: the grammar's analysis keeps the
# configured optimisation level.
set_property(SOURCE ${_engine}/parser/EmitDrive.cpp
    APPEND PROPERTY COMPILE_OPTIONS $<$<CONFIG:Release>:-O1>)

# Native host builds need only generators and their dependencies.
if(CURSIV_HOST_MANIFEST)
  return()
endif()

# Command-line and editor services.
file(GLOB CURSIV_CLI_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/cli/cursiv/*.cpp)
add_library(cursivCli STATIC EXCLUDE_FROM_ALL ${CURSIV_CLI_SOURCES})
add_library(cursiv::cli ALIAS cursivCli)
file(GLOB_RECURSE _cli_headers CONFIGURE_DEPENDS cli/*.hpp)
target_sources(cursivCli PUBLIC FILE_SET HEADERS BASE_DIRS cli FILES ${_cli_headers})
target_link_libraries(cursivCli PUBLIC cursiv::core)

file(GLOB_RECURSE CURSIV_MCP_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/mcp/cursiv/*.cpp)
add_library(cursivMcp STATIC EXCLUDE_FROM_ALL ${CURSIV_MCP_SOURCES})
add_library(cursiv::mcp ALIAS cursivMcp)
file(GLOB_RECURSE _mcp_headers CONFIGURE_DEPENDS mcp/*.hpp)
target_sources(cursivMcp PUBLIC FILE_SET HEADERS BASE_DIRS mcp FILES ${_mcp_headers})
target_link_libraries(cursivMcp PUBLIC cursiv::core)

file(GLOB_RECURSE CURSIV_LSP_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/lsp/cursiv/*.cpp)
add_library(cursivLsp STATIC EXCLUDE_FROM_ALL ${CURSIV_LSP_SOURCES})
add_library(cursiv::lsp ALIAS cursivLsp)
file(GLOB_RECURSE _lsp_headers CONFIGURE_DEPENDS lsp/*.hpp)
target_sources(cursivLsp PUBLIC FILE_SET HEADERS BASE_DIRS lsp FILES ${_lsp_headers})
target_link_libraries(cursivLsp PUBLIC cursiv::core cursiv::mcp)

# Test and benchmark helpers are available to language projects too.
file(GLOB CURSIV_TEST_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/test/cursiv/*.cpp)
add_library(cursivTest STATIC EXCLUDE_FROM_ALL ${CURSIV_TEST_SOURCES})
add_library(cursiv::test ALIAS cursivTest)
# The fuzz helpers are headers on top of the test helpers.
file(GLOB_RECURSE _test_headers CONFIGURE_DEPENDS test/*.hpp fuzz/*.hpp)
target_sources(cursivTest PUBLIC FILE_SET HEADERS BASE_DIRS test fuzz FILES ${_test_headers})
target_link_libraries(cursivTest PUBLIC cursiv::engine PRIVATE cursiv::lsp)

add_library(cursivBench STATIC EXCLUDE_FROM_ALL
    bench/cursiv/LanguageBench.cpp bench/cursiv/LspBench.cpp)
add_library(cursiv::bench ALIAS cursivBench)
file(GLOB_RECURSE _bench_headers CONFIGURE_DEPENDS bench/*.hpp)
target_sources(cursivBench PUBLIC FILE_SET HEADERS BASE_DIRS bench FILES ${_bench_headers})
target_link_libraries(cursivBench PUBLIC cursiv::lsp)
