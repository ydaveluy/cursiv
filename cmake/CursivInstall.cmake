# Installs the libraries, their headers and the `cursiv` CMake package that
# find_package(cursiv CONFIG) reads.
include(CMakePackageConfigHelpers)

set(CURSIV_INSTALL_DATADIR ${CMAKE_INSTALL_DATADIR}/cursiv)
set(_package ${CMAKE_INSTALL_LIBDIR}/cmake/cursiv)

# Each library is built by default and exported under the alias a project links.
# Each package keeps its own include root.
set(_names Core Engine Gen Cli Mcp Lsp Test Bench)
set(_roots core engine engine cli mcp lsp test bench)
foreach(_name _root IN ZIP_LISTS _names _roots)
  string(TOLOWER ${_name} _export)
  set_target_properties(cursiv${_name} PROPERTIES
      EXPORT_NAME ${_export} EXCLUDE_FROM_ALL OFF)
  install(TARGETS cursiv${_name} EXPORT cursivTargets
      ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
      FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/cursiv/${_root})
endforeach()
if(TARGET cursivAllocator)
  set_target_properties(cursivAllocator PROPERTIES EXPORT_NAME allocator)
  install(TARGETS cursivAllocator EXPORT cursivTargets
      ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
      OBJECTS DESTINATION ${CMAKE_INSTALL_LIBDIR}/cursiv)
endif()
install(EXPORT cursivTargets NAMESPACE cursiv:: DESTINATION ${_package})

# CursivGrammar.cmake finds the generator's source from its own directory, so
# both keep the paths they have in the sources.
install(FILES ${CMAKE_CURRENT_LIST_DIR}/CursivGrammar.cmake
              ${CMAKE_CURRENT_LIST_DIR}/CursivBenchmark.cmake
    DESTINATION ${CURSIV_INSTALL_DATADIR}/cmake)
cmake_path(RELATIVE_PATH CURSIV_GENERATOR_MAIN BASE_DIRECTORY ${PROJECT_SOURCE_DIR}
    OUTPUT_VARIABLE _generator)
cmake_path(GET _generator PARENT_PATH _generator)
install(FILES ${CURSIV_GENERATOR_MAIN} DESTINATION ${CURSIV_INSTALL_DATADIR}/${_generator})
install(DIRECTORY ${PROJECT_BINARY_DIR}/cursiv-licenses/
    DESTINATION ${CURSIV_INSTALL_DATADIR}/licenses)

configure_package_config_file(${CMAKE_CURRENT_LIST_DIR}/cursivConfig.cmake.in
    ${PROJECT_BINARY_DIR}/cursivConfig.cmake
    INSTALL_DESTINATION ${_package}
    PATH_VARS CURSIV_INSTALL_DATADIR)
write_basic_package_version_file(${PROJECT_BINARY_DIR}/cursivConfigVersion.cmake
    COMPATIBILITY SameMinorVersion)
install(FILES ${PROJECT_BINARY_DIR}/cursivConfig.cmake
              ${PROJECT_BINARY_DIR}/cursivConfigVersion.cmake
    DESTINATION ${_package})
