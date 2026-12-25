function(cursiv_test name src)
  add_executable(${name} ${src})
  target_link_libraries(${name} PRIVATE cursiv::test cursiv::engine ${ARGN})
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME ${name} COMMAND ${name})
  # Each pool of a wasm test starts a thread per worker, and one per host CPU
  # would take most of a short test's time.
  if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
    set_tests_properties(${name} PROPERTIES ENVIRONMENT CURSIV_WORKERS=4)
  endif()
endfunction()

# A test that replaces the global allocator to count what it sees. On Windows a
# C++ runtime in a DLL keeps its own `operator new`, so the test links it in.
function(cursiv_own_allocator name)
  set_target_properties(${name} PROPERTIES CURSIV_OWN_ALLOCATOR ON)
  if(MINGW)
    target_link_options(${name} PRIVATE -static-libstdc++ -static-libgcc)
  endif()
endfunction()

# A timeout in an optimised build's seconds, scaled for slower builds.
function(cursiv_timeout name seconds)
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    math(EXPR seconds "${seconds} * 4")
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
    math(EXPR seconds "${seconds} * 2")
  endif()
  set_tests_properties(${name} PROPERTIES TIMEOUT ${seconds})
endfunction()

# A test language, whose generated sources have its id's path. It is compiled as
# one unit, its parser and reflection sharing the grammar's templates, and
# without the cost of optimisation.
function(cursiv_grammar id header ns)
  _cursiv_language("${CMAKE_CURRENT_SOURCE_DIR};${CMAKE_CURRENT_SOURCE_DIR}/languages"
      ${id} ID ${id} GRAMMAR ${header} NAMESPACE ${ns} ${ARGN})
  set_target_properties(${id}Generated PROPERTIES
      UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 0)
  # A source with options of its own would stay out of the unit.
  get_target_property(_sources ${id}Generated SOURCES)
  set_property(SOURCE ${_sources} PROPERTY COMPILE_OPTIONS)
  # WASI runtimes limit function size and locals, which unoptimised parsers
  # can exceed.
  target_compile_options(${id}Generated PRIVATE ${CURSIV_PARSER_OPTIONS}
      $<$<CONFIG:Release>:-O0> $<$<PLATFORM_ID:WASI>:-O1>)
endfunction()
