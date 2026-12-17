# Applies cmake/modules/gotcha-patches/*.patch in the GOTCHA source directory
# (the working directory). Run with cmake -DGIT_EXECUTABLE=<git> -P. A patch
# that is already applied is skipped, so the step can run again.
file(GLOB _patches "${CMAKE_CURRENT_LIST_DIR}/gotcha-patches/*.patch")
list(SORT _patches)
foreach(_patch IN LISTS _patches)
  execute_process(COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${_patch}"
                  RESULT_VARIABLE _applied OUTPUT_QUIET ERROR_QUIET)
  if(_applied EQUAL 0)
    continue()
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${_patch}" RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "gotcha patch ${_patch} does not apply")
  endif()
endforeach()
