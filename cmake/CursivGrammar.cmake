include_guard(GLOBAL)

cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH _cursiv_root)
set(CURSIV_SOURCE_ROOT "${_cursiv_root}" CACHE INTERNAL "")
# How the host names an executable, whatever the build targets.
if(CMAKE_HOST_WIN32)
  set(CURSIV_HOST_EXE .exe CACHE INTERNAL "")
else()
  set(CURSIV_HOST_EXE "" CACHE INTERNAL "")
endif()
# Where a cross build finds the generators it runs.
set(CURSIV_HOST_DIR "${CMAKE_BINARY_DIR}/host-tools" CACHE INTERNAL "")
# The source every language's generator is compiled from, alone in its folder:
# the grammar it includes is looked for there first.
set(CURSIV_GENERATOR_MAIN
    "${_cursiv_root}/src/engine/cursiv/engine/generator/main/Main.cpp" CACHE INTERNAL "")

# The compile-time limits of a unit that evaluates a large grammar's analysis:
# its generator, and the generated library that reads the grammar again.
set(CURSIV_CONSTEXPR_LIMITS
    "$<$<CXX_COMPILER_ID:Clang,AppleClang>:-fconstexpr-steps=2147483647>"
    "$<$<CXX_COMPILER_ID:GNU>:-fconstexpr-ops-limit=2147483647>"
    CACHE INTERNAL "")

# What the units that hold a parser are compiled with. The states go on to one
# another by tail calls, Clang's for WASI by its option; WASI Debug functions
# stay within the runtimes' limits. GCC keeps line tables but tracks no
# variables, its slowest pass with -g on these units, and writes a record's
# fields one by one, fewer instructions than gathering them in a vector.
set(CURSIV_PARSER_OPTIONS
    "$<$<AND:$<PLATFORM_ID:WASI>,$<CONFIG:Debug>>:-O1>"
    "$<$<AND:$<PLATFORM_ID:WASI>,$<CXX_COMPILER_ID:Clang>>:-mtail-call;-fno-optimize-sibling-calls>"
    "$<$<CXX_COMPILER_ID:GNU>:-fno-var-tracking;-fno-tree-slp-vectorize>"
    CACHE INTERNAL "")

# A program that writes a language's sources. It runs briefly; large grammars
# need generous compile-time limits.
function(cursiv_generator target)
  add_executable(${target} EXCLUDE_FROM_ALL ${CURSIV_GENERATOR_MAIN})
  target_link_libraries(${target} PRIVATE cursiv::core cursiv::gen)
  target_compile_options(${target} PRIVATE -O0 -pipe ${CURSIV_CONSTEXPR_LIMITS}
      $<$<CXX_COMPILER_ID:Clang,AppleClang>:-fbracket-depth=16384>
      $<$<CXX_COMPILER_ID:GNU>:--param=ggc-min-expand=200>
      $<$<CXX_COMPILER_ID:GNU>:--param=ggc-min-heapsize=1000000>)
  # The cross build always invokes flat Release host paths.
  set_target_properties(${target} PROPERTIES
      CXX_SCAN_FOR_MODULES OFF
      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gen
      RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/gen)
endfunction()

function(cursiv_grammar_generator name header ns gns id exts fileNames roots)
  string(REPLACE ";" "," _exts "${exts}")
  string(REPLACE ";" "," _fileNames "${fileNames}")
  cursiv_generator(${name}_gen)
  target_include_directories(${name}_gen PRIVATE ${roots})
  target_compile_definitions(${name}_gen PRIVATE
      CURSIV_GEN_HEADER="${header}"
      CURSIV_GEN_GRAMMAR=${ns}
      CURSIV_GEN_NS="${gns}"
      CURSIV_GEN_ID="${id}"
      CURSIV_GEN_EXTENSIONS="${_exts}"
      CURSIV_GEN_FILE_NAMES="${_fileNames}")
endfunction()

# One native build for all generators, including languages declared by consumers
# after FetchContent_MakeAvailable. A single build command avoids concurrent Ninja runs.
function(cursiv_host_tools)
  get_property(_targets GLOBAL PROPERTY CURSIV_HOST_GENERATORS)
  if(NOT _targets)
    return()
  endif()
  # The native tree declares each generator again, with the properties it has
  # here and the final definitions of the directory that declares the language.
  set(_manifest "")
  foreach(_target IN LISTS _targets)
    get_target_property(_directory ${_target} SOURCE_DIR)
    get_directory_property(_definitions DIRECTORY "${_directory}" COMPILE_DEFINITIONS)
    set_property(TARGET ${_target} APPEND PROPERTY COMPILE_DEFINITIONS ${_definitions})
    string(APPEND _manifest "cursiv_generator(${_target})\n")
    foreach(_property IN ITEMS INCLUDE_DIRECTORIES COMPILE_DEFINITIONS
                              CXX_STANDARD CXX_STANDARD_REQUIRED CXX_EXTENSIONS)
      get_target_property(_value ${_target} ${_property})
      if(_value MATCHES "-NOTFOUND$")
        set(_value "")
      else()
        set(_value "[==[${_value}]==]")
      endif()
      string(APPEND _manifest
          "set_property(TARGET ${_target} PROPERTY ${_property} ${_value})\n")
    endforeach()
  endforeach()
  file(WRITE "${CMAKE_BINARY_DIR}/host-tools.cmake" "${_manifest}")
  list(TRANSFORM _targets REPLACE "(.+)" "${CURSIV_HOST_DIR}/gen/\\1${CURSIV_HOST_EXE}" OUTPUT_VARIABLE _files)
  # The environment may name the target's toolchain and compiler: the host tree
  # finds its own.
  set(_unset --unset=CMAKE_TOOLCHAIN_FILE)
  get_filename_component(_named "$ENV{CXX}" NAME)
  get_filename_component(_used "${CMAKE_CXX_COMPILER}" NAME)
  if(_named STREQUAL _used)
    list(APPEND _unset --unset=CXX)
  endif()
  execute_process(COMMAND ${CMAKE_COMMAND} -E env ${_unset} ${CMAKE_COMMAND}
      -S ${CURSIV_SOURCE_ROOT} -B ${CURSIV_HOST_DIR} -G ${CMAKE_GENERATOR}
      -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
      -DCMAKE_BUILD_TYPE=Release
      -DCURSIV_MIMALLOC=OFF
      -DCURSIV_WARNINGS_AS_ERRORS=${CURSIV_WARNINGS_AS_ERRORS}
      -DCURSIV_HOST_MANIFEST=${CMAKE_BINARY_DIR}/host-tools.cmake
      COMMAND_ERROR_IS_FATAL ANY)
  # It runs before anything that links the core, so its build never runs beside
  # this one's. Under Make it also shares this build's job slots.
  add_custom_target(cursiv_host_tools
      COMMAND ${CMAKE_COMMAND} --build ${CURSIV_HOST_DIR} --config Release --target ${_targets}
      BYPRODUCTS ${_files}
      COMMENT "cursiv: building the host generators"
      JOB_SERVER_AWARE ON
      VERBATIM)
  add_dependencies(cursivCore cursiv_host_tools)
endfunction()

if(CMAKE_CROSSCOMPILING AND TARGET cursivCore)
  cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL cursiv_host_tools)
endif()

function(cursiv_package_language name)
  if(CMAKE_SYSTEM_NAME STREQUAL "WASI"
     AND TARGET ${name}_lsp AND EXISTS "${PROJECT_SOURCE_DIR}/vscode")
    # Copy the module, runner and notices into the extension at each link of
    # the server.
    set(_server "${PROJECT_SOURCE_DIR}/vscode/server")
    file(GLOB _runtime "${CMAKE_BINARY_DIR}/cursiv-licenses/*.LICENSE")
    list(APPEND _runtime "${CURSIV_SOURCE_ROOT}/tools/wasi-run.mjs")
    add_custom_command(TARGET ${name}_lsp POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_server}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              $<TARGET_FILE:${name}_lsp> "${_server}/${name}_lsp.wasm"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_runtime} "${_server}"
      BYPRODUCTS "${_server}/${name}_lsp.wasm"
      COMMENT "${name}: refreshing vscode/server/${name}_lsp.wasm"
      VERBATIM)
    set_property(TARGET ${name}_lsp APPEND PROPERTY LINK_DEPENDS ${_runtime})
  endif()
endfunction()

# Declares a language whose grammar is found from `source_roots` and whose
# generated sources go under `path` in the build tree.
function(_cursiv_language source_roots path)
  cmake_parse_arguments(PARSE_ARGV 2 ARG "LALR"
      "GRAMMAR;NAMESPACE;ID;BASE;TEXTMATE"
      "EXTENSIONS;FILE_NAMES")
  if(NOT "${ARG_UNPARSED_ARGUMENTS}" STREQUAL "")
    message(FATAL_ERROR "cursiv_generate_language: unknown arguments ${ARG_UNPARSED_ARGUMENTS}")
  endif()
  # A one-value keyword given nothing is a mistake, never its default. A list
  # keyword may be empty.
  set(_missing ${ARG_KEYWORDS_MISSING_VALUES})
  list(REMOVE_ITEM _missing EXTENSIONS FILE_NAMES)
  if(_missing)
    message(FATAL_ERROR "cursiv_generate_language: no value after ${_missing}")
  endif()
  if("${ARG_ID}" STREQUAL "" OR "${ARG_GRAMMAR}" STREQUAL ""
     OR "${ARG_NAMESPACE}" STREQUAL "")
    message(FATAL_ERROR "cursiv_generate_language: ID, GRAMMAR and NAMESPACE are required")
  endif()
  # Each list reaches the generator as one quoted string of comma-separated
  # entries, and no entry is a path.
  foreach(_list IN ITEMS EXTENSIONS FILE_NAMES)
    foreach(_entry IN LISTS ARG_${_list})
      if(_entry MATCHES "[,\"\\/]")
        message(FATAL_ERROR "cursiv_generate_language: ${_list} entry `${_entry}` "
            "holds a comma, a quote, a slash or a backslash")
      endif()
    endforeach()
  endforeach()
  if(NOT ARG_NAMESPACE MATCHES "^(.+)::([^:]+)$")
    message(FATAL_ERROR "cursiv: NAMESPACE must be qualified (${ARG_NAMESPACE})")
  endif()
  set(_gns ${CMAKE_MATCH_1}::generated::${CMAKE_MATCH_2})
  set(_leaf ${CMAKE_MATCH_2})
  set(_name ${ARG_ID})

  if(NOT "${ARG_BASE}" STREQUAL "")
    if(NOT TARGET ${ARG_BASE}Generated)
      message(FATAL_ERROR "cursiv_generate_language: declare BASE ${ARG_BASE} before this language")
    endif()
    get_target_property(_baseRoots ${ARG_BASE}Generated INTERFACE_INCLUDE_DIRECTORIES)
  endif()
  set(_root ${CMAKE_CURRENT_BINARY_DIR}/generated-src)
  cmake_path(APPEND _root "${path}" generated ${_leaf} OUTPUT_VARIABLE _dir)
  set(_roots ${_root} ${source_roots} ${_baseRoots})
  list(REMOVE_DUPLICATES _roots)

  # What a generator writes.
  set(_parserUnits Parser.cpp Explorer.cpp Transitions.cpp)
  set(_headers ParserStates.hpp Table.hpp Module.hpp GrammarSource.hpp)
  set(_units ${_parserUnits} Ast.cpp Grammar.cpp Module.cpp)
  set(_written ${_units} ${_headers})
  list(TRANSFORM _written PREPEND "${_dir}/")
  list(TRANSFORM _units PREPEND "${_dir}/" OUTPUT_VARIABLE _generatedSources)
  list(TRANSFORM _parserUnits PREPEND "${_dir}/" OUTPUT_VARIABLE _parserSources)

  cursiv_grammar_generator(${_name} "${ARG_GRAMMAR}" ${ARG_NAMESPACE} ${_gns}
      "${ARG_ID}" "${ARG_EXTENSIONS}" "${ARG_FILE_NAMES}" "${_roots}")
  if(CMAKE_CROSSCOMPILING)
    set_property(GLOBAL APPEND PROPERTY CURSIV_HOST_GENERATORS ${_name}_gen)
    set(_gen ${CURSIV_HOST_DIR}/gen/${_name}_gen${CURSIV_HOST_EXE})
    set(_dep ${_gen})
  else()
    set(_gen $<TARGET_FILE:${_name}_gen>)
    set(_dep ${_name}_gen)
  endif()

  set(_lalr "")
  if(ARG_LALR)
    set(_lalr "--lalr")
  endif()

  # The generator rewrites the keywords of this hand-written file, which is
  # no build output, so a clean never deletes it.
  set(_textmate "")
  if(DEFINED ARG_TEXTMATE)
    cmake_path(ABSOLUTE_PATH ARG_TEXTMATE BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        NORMALIZE)
    set(_textmate "--textmate=${ARG_TEXTMATE}")
  endif()

  # Compiler dependency files track grammar headers through the generator, which
  # rewrites only the files that change: GRAMMAR.txt dates its last run.
  add_custom_command(OUTPUT ${_dir}/GRAMMAR.txt
      COMMAND ${CMAKE_COMMAND} -E make_directory ${_dir}
      COMMAND ${_gen} ${_lalr} ${_textmate} ${_dir}
      COMMAND ${CMAKE_COMMAND} -E touch ${_dir}/GRAMMAR.txt
      BYPRODUCTS ${_written}
      DEPENDS ${_dep}
      COMMENT "${_name}: writing ${_dir}"
      VERBATIM)
  add_custom_target(${_name}_generate DEPENDS ${_dir}/GRAMMAR.txt)
  add_library(${_name}Generated STATIC ${_generatedSources})
  add_dependencies(${_name}Generated ${_name}_generate)
  if(CMAKE_CROSSCOMPILING)
    add_dependencies(${_name}_generate cursiv_host_tools)
  endif()
  set_target_properties(${_name}Generated PROPERTIES CXX_SCAN_FOR_MODULES OFF)
  set_property(SOURCE ${_parserSources} PROPERTY COMPILE_OPTIONS
      $<$<CONFIG:Release>:-O2> ${CURSIV_PARSER_OPTIONS})
  target_include_directories(${_name}Generated PUBLIC ${_roots})
  target_compile_options(${_name}Generated PRIVATE ${CURSIV_CONSTEXPR_LIMITS})
  target_link_libraries(${_name}Generated PUBLIC cursiv::engine)
  if(NOT "${ARG_BASE}" STREQUAL "")
    target_link_libraries(${_name}Generated PUBLIC ${ARG_BASE}Generated)
  endif()
endfunction()

# See docs/reference/cmake.md for arguments and targets. A language's grammar
# and AST are found from `core` alone, so the packages beside it stay out of
# reach; its generated sources have the grammar's path in the build tree.
function(cursiv_generate_language)
  cmake_parse_arguments(PARSE_ARGV 0 ARG "" "GRAMMAR" "")
  set(_core ${CMAKE_CURRENT_SOURCE_DIR}/core)
  if(ARG_GRAMMAR AND NOT EXISTS "${_core}/${ARG_GRAMMAR}")
    message(FATAL_ERROR "cursiv_generate_language: GRAMMAR ${ARG_GRAMMAR} is "
        "not under ${_core}")
  endif()
  get_filename_component(_path "${ARG_GRAMMAR}" DIRECTORY)
  _cursiv_language("${_core}" "${_path}" ${ARGN})
endfunction()
