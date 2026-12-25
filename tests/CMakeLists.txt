# Behaviour tests do not need the backend cost of full Release optimisation.
add_compile_options($<$<CONFIG:Release>:-O1>)
# `-fsanitize=undefined` implies this flag, under which g++ cannot compare
# addresses in a constant expression: no grammar may need that.
add_compile_options($<$<CXX_COMPILER_ID:GNU>:-fno-delete-null-pointer-checks>)

include(cmake/Helpers.cmake)

# include() keeps relative paths rooted here.
foreach(_suite IN ITEMS Core Engine Workspace Torture Services Integration
                        Regressions)
  include(cmake/${_suite}.cmake)
endforeach()

option(CURSIV_LIBFUZZER "Build the libFuzzer harnesses (clang)" OFF)
if(CURSIV_LIBFUZZER)
  add_subdirectory(fuzz)
endif()
