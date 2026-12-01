include(FetchContent)

# Keep dependency settings local to this setup, especially the SuiteSparse
# integration flag used to supply GraphBLAS targets to LAGraph.
function(svf_make_lagraph_available)
  set(FETCHCONTENT_QUIET FALSE)
  FetchContent_Declare(
    LAGraph
    GIT_REPOSITORY https://github.com/Aleksey2509/LAGraph.git
    GIT_TAG homka122/CFL_optimizations
    GIT_PROGRESS TRUE
  )

  if(DEFINED BUILD_SHARED_LIBS AND NOT BUILD_SHARED_LIBS)
    set(BUILD_STATIC_LIBS ON)
    if(NOT DEFINED ENV{GRAPHBLAS_ROOT})
      # The fork's standalone fetch path assumes a shared GraphBLAS target.
      # Supply GraphBLAS first and use LAGraph's SuiteSparse integration path,
      # which supports GraphBLAS_static as well as GraphBLAS.
      FetchContent_Declare(
        GraphBLAS
        GIT_REPOSITORY https://github.com/DrTimothyAldenDavis/GraphBLAS.git
        GIT_TAG stable
        GIT_PROGRESS TRUE
      )
      FetchContent_MakeAvailable(GraphBLAS)
      set(SUITESPARSE_ROOT_CMAKELISTS TRUE)
    endif()
  endif()

  FetchContent_MakeAvailable(LAGraph)

  # The fork omits the core library from the experimental static target.
  # PUBLIC also carries its include paths and dependencies to SVF consumers.
  if(TARGET LAGraphX_static)
    target_link_libraries(LAGraphX_static PUBLIC LAGraph_static)
  endif()
endfunction()

svf_make_lagraph_available()
