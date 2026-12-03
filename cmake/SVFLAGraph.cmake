# The published matrix SDK is supported only on native Ubuntu 24.04 x86_64.
set(_svf_matrix_platform OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$" AND
   CMAKE_SIZEOF_VOID_P EQUAL 8 AND
   NOT CMAKE_CROSSCOMPILING AND EXISTS "/etc/os-release")
  file(STRINGS "/etc/os-release" _svf_os_release REGEX "^(ID|VERSION_ID)=")
  string(REPLACE "\"" "" _svf_os_release "${_svf_os_release}")
  if("ID=ubuntu" IN_LIST _svf_os_release AND
     "VERSION_ID=24.04" IN_LIST _svf_os_release)
    set(_svf_matrix_platform ON)
  endif()
  unset(_svf_os_release)
endif()
option(SVF_ENABLE_MATRIX_CFL "Build LAGraph matrix CFL solvers" ${_svf_matrix_platform})
if(SVF_ENABLE_MATRIX_CFL AND NOT _svf_matrix_platform)
  message(FATAL_ERROR "Matrix CFL solvers require native Ubuntu 24.04 x86_64")
endif()
unset(_svf_matrix_platform)
if(NOT SVF_ENABLE_MATRIX_CFL)
  message(STATUS "Matrix CFL solvers disabled; LAGraph and GraphBLAS are not required")
  return()
endif()

# Dependencies are installed by build.sh or supplied by the caller.
set(LAGRAPH_ROOT "$ENV{LAGRAPH_ROOT}" CACHE PATH
    "Installation prefix containing LAGraph and GraphBLAS")
if(LAGRAPH_ROOT)
  list(PREPEND CMAKE_PREFIX_PATH "${LAGRAPH_ROOT}")
endif()

find_package(GraphBLAS CONFIG REQUIRED)
find_package(LAGraph CONFIG REQUIRED)
