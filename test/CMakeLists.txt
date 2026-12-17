set_property(GLOBAL PROPERTY COVERAGE_FILES "")
include_directories(${DFTRACER_PROJECT_DIR}/include)

set(DFTRACER_TEST_LOG_LEVEL "INFO" CACHE STRING "DFTracer log level for CTest runs")

function(df_add_test)
    add_test(${ARGV})
    set_tests_properties(${ARGV0} PROPERTIES
        ENVIRONMENT "LLVM_PROFILE_FILE=${ARGV0}.profraw;DFTRACER_BIND_SIGNALS=0")
    get_property(OLD_CF GLOBAL PROPERTY COVERAGE_FILES)
    set(NEW_CF ${OLD_CF} ${CMAKE_CURRENT_BINARY_DIR}/${ARGV0}.profraw)
    set_property(GLOBAL PROPERTY COVERAGE_FILES ${NEW_CF})
    # Remembered for the producer/consumer twins at the end of this file:
    # CMake cannot read a test's command back.
    list(SUBLIST ARGV 1 -1 _command)
    set_property(GLOBAL APPEND PROPERTY DFTRACER_TEST_NAMES ${ARGV0})
    set_property(GLOBAL PROPERTY DFTRACER_TEST_COMMAND_${ARGV0} "${_command}")
endfunction()

# A pip build runs CMake from a temporary folder that pip deletes after the
# build, so tests that run cmake take one that stays.
find_program(SYSTEM_CMAKE cmake PATHS /usr/bin /usr/local/bin NO_DEFAULT_PATH)
if(NOT SYSTEM_CMAKE)
    set(SYSTEM_CMAKE ${CMAKE_COMMAND})
endif()

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_executable(test_cpp cpp/test.cpp)
target_link_libraries(test_cpp ${PROJECT_NAME}_core_dbg)
add_dependencies(test_cpp ${PROJECT_NAME}_core_dbg)
add_dependencies(test_cpp ${PROJECT_NAME}_preload_dbg)

# API Coverage Tests
add_executable(test_cpp_api_coverage cpp/test_cpp_api_coverage.cpp)
target_link_libraries(test_cpp_api_coverage ${PROJECT_NAME}_core_dbg)
add_dependencies(test_cpp_api_coverage ${PROJECT_NAME}_core_dbg)

add_library(testlib SHARED c/testlib.c)
target_compile_options(testlib PRIVATE ${DFTRACER_FUNCTION_FLAGS})
add_executable(test_c c/test.c)
target_compile_options(test_c PRIVATE ${DFTRACER_FUNCTION_FLAGS})
target_link_libraries(test_c ${PROJECT_NAME}_core_dbg testlib)
add_dependencies(test_c ${PROJECT_NAME}_core_dbg)
add_dependencies(test_c ${PROJECT_NAME}_preload_dbg)

# Typed values, lists and metadata records (C and C++); see check_args_trace.py
add_executable(test_args_c c/test_args.c)
target_link_libraries(test_args_c ${PROJECT_NAME}_core_dbg)
add_dependencies(test_args_c ${PROJECT_NAME}_core_dbg)
add_executable(test_args_cpp cpp/test_args.cpp)
target_link_libraries(test_args_cpp ${PROJECT_NAME}_core_dbg)
add_dependencies(test_args_cpp ${PROJECT_NAME}_core_dbg)
# Event types (C and C++); see check_event_types_trace.py
add_executable(test_event_types_c c/test_event_types.c)
target_link_libraries(test_event_types_c ${PROJECT_NAME}_core_dbg)
add_dependencies(test_event_types_c ${PROJECT_NAME}_core_dbg)
add_executable(test_event_types_cpp cpp/test_event_types.cpp)
target_link_libraries(test_event_types_cpp ${PROJECT_NAME}_core_dbg)
add_dependencies(test_event_types_cpp ${PROJECT_NAME}_core_dbg)
# Regions with explicit times on the R layer; see check_timed_events_trace.py
add_executable(test_timed_events_c c/test_timed_events.c)
target_link_libraries(test_timed_events_c ${PROJECT_NAME}_core_dbg)
add_dependencies(test_timed_events_c ${PROJECT_NAME}_core_dbg)
# Regions open at fork; see check_fork_regions_trace.py
add_executable(test_fork_regions_c c/test_fork_regions.c)
target_link_libraries(test_fork_regions_c ${PROJECT_NAME}_core_dbg)
add_dependencies(test_fork_regions_c ${PROJECT_NAME}_core_dbg)
# Two libraries sharing one DFTracer; see check_shared_init_trace.py
add_executable(test_shared_init_c c/test_shared_init.c)
target_link_libraries(test_shared_init_c ${PROJECT_NAME}_core_dbg pthread)
add_dependencies(test_shared_init_c ${PROJECT_NAME}_core_dbg)
# A provenance-style API on dftracer's public API (C and C++); see
# check_prov_style_trace.py
add_executable(test_prov_style_c c/test_prov_style.c)
target_link_libraries(test_prov_style_c ${PROJECT_NAME}_core_dbg)
add_dependencies(test_prov_style_c ${PROJECT_NAME}_core_dbg)
add_executable(test_prov_style_cpp cpp/test_prov_style.cpp)
target_link_libraries(test_prov_style_cpp ${PROJECT_NAME}_core_dbg)
add_dependencies(test_prov_style_cpp ${PROJECT_NAME}_core_dbg)
# An external project (test/external_types) that defines its own event types
# and a provenance-style library on them, built against this build tree's
# dftracer package as another project would build against an install.
include(ExternalProject)
ExternalProject_Add(external_types
    SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/external_types
    BINARY_DIR ${CMAKE_CURRENT_BINARY_DIR}/external_types
    CMAKE_ARGS
        -Ddftracer_DIR=${CMAKE_BINARY_DIR}/${DFTRACER_LIBDIR}/cmake/dftracer
        -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
    INSTALL_COMMAND ""
    BUILD_ALWAYS ON
    DEPENDS ${PROJECT_NAME}_core)

# C API Coverage Test
add_executable(test_c_api_coverage c/test_c_api_coverage.c)
target_compile_options(test_c_api_coverage PRIVATE ${DFTRACER_FUNCTION_FLAGS})
target_link_libraries(test_c_api_coverage ${PROJECT_NAME}_core_dbg)
add_dependencies(test_c_api_coverage ${PROJECT_NAME}_core_dbg)

# glibc splits LD_PRELOAD at spaces, so from a build folder with a space the
# tests preload by name, which the loader finds on the LD_LIBRARY_PATH that
# set_common_linker_properties sets (the build lib folder first).
if(CMAKE_BINARY_DIR MATCHES " ")
    set(DFTRACER_TEST_PRELOAD_DIR "")
else()
    set(DFTRACER_TEST_PRELOAD_DIR "${CMAKE_BINARY_DIR}/${DFTRACER_LIBDIR}/")
endif()

function(set_common_linker_properties test_name)
    set(_ld_paths ${CMAKE_BINARY_DIR}/${DFTRACER_LIBDIR})

    if(ARGN)
        list(APPEND _ld_paths ${ARGN})
    endif()

    if(NOT "${DFTRACER_TEST_LD_LIBRARY_PATH}" STREQUAL "")
        string(REPLACE ":" ";" _dftracer_test_ld_paths "${DFTRACER_TEST_LD_LIBRARY_PATH}")
        list(APPEND _ld_paths ${_dftracer_test_ld_paths})
    endif()

    if(NOT "$ENV{LD_LIBRARY_PATH}" STREQUAL "")
        string(REPLACE ":" ";" _env_ld_paths "$ENV{LD_LIBRARY_PATH}")
        list(APPEND _ld_paths ${_env_ld_paths})
    endif()

    if(NOT "$ENV{CRAY_LD_LIBRARY_PATH}" STREQUAL "")
        string(REPLACE ":" ";" _env_cray_ld_paths "$ENV{CRAY_LD_LIBRARY_PATH}")
        list(APPEND _ld_paths ${_env_cray_ld_paths})
    endif()

    list(FILTER _ld_paths EXCLUDE REGEX "^$")
    list(REMOVE_DUPLICATES _ld_paths)
    string(REPLACE ";" ":" _ld_library_path "${_ld_paths}")
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_LIBRARY_PATH=${_ld_library_path})
endfunction()

function(set_common_dftracer_properties test_name)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_LEVEL=${DFTRACER_TEST_LOG_LEVEL})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=0)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/data)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=1)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_BIND_SIGNALS=0)
endfunction()

function(set_common_properties test_name)
    set_common_linker_properties(${test_name} ${ARGN})
    set_common_dftracer_properties(${test_name})
endfunction()

file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/data)

set(DFTRACER_TEST_OPTIONAL_LIBDIR "")
set(_legacy_spack_libdir "${CMAKE_SOURCE_DIR}/dependency/.spack-env/view/lib64")
if(EXISTS "${_legacy_spack_libdir}")
    set(DFTRACER_TEST_OPTIONAL_LIBDIR "${_legacy_spack_libdir}")
endif()

set(DFTRACER_PYTHON_H5PY_LIBDIR "")
if(DEFINED DFTRACER_PYTHON_EXE AND NOT "${DFTRACER_PYTHON_EXE}" STREQUAL "")
    execute_process(
        COMMAND ${DFTRACER_PYTHON_EXE} -c "import importlib.util, os; spec=importlib.util.find_spec('h5py'); p=os.path.join(os.path.dirname(os.path.dirname(spec.origin)), 'h5py.libs') if spec and spec.origin else ''; print(p if p and os.path.isdir(p) else '')"
        OUTPUT_VARIABLE _h5py_libdir
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT "${_h5py_libdir}" STREQUAL "")
        set(DFTRACER_PYTHON_H5PY_LIBDIR "${_h5py_libdir}")
    endif()
endif()

# Python for the check_*_trace.py validators below.
find_program(DFTRACER_TRACE_CHECK_PYTHON NAMES python3 python)
if(DFTRACER_TRACE_CHECK_PYTHON)
    add_test(NAME preload_library_path
        COMMAND ${DFTRACER_TRACE_CHECK_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/test_preload_path.py)
endif()

# Typed values, lists and metadata records through the region APIs (C, C++,
# Python); traces checked by check_args_trace.py.
set(_args_cmd_c "${CMAKE_BINARY_DIR}/bin/test_args_c")
set(_args_cmd_cpp "${CMAKE_BINARY_DIR}/bin/test_args_cpp")
set(_args_langs c cpp)
if(DEFINED DFTRACER_PYTHON_EXE AND NOT "${DFTRACER_PYTHON_EXE}" STREQUAL "")
    # Lists, not one string to split, so a path with a space stays whole.
    set(_args_cmd_py ${DFTRACER_PYTHON_EXE} "${CMAKE_CURRENT_SOURCE_DIR}/py/test_args.py")
    list(APPEND _args_langs py)
endif()
foreach(_lang IN LISTS _args_langs)
    set(_cmd ${_args_cmd_${_lang}})
    set(test_name test_args_${_lang})
    df_add_test(${test_name} ${_cmd})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
    if(_lang STREQUAL "py")
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
    endif()
    if(DFTRACER_TRACE_CHECK_PYTHON)
        df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/check_args_trace.py ${_lang}
            "${CMAKE_CURRENT_BINARY_DIR}/${test_name}*.pfw*")
        set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
    endif()
endforeach()

# Provenance-style APIs on event types, with aggregation on: defined in the
# test itself (test_prov_style_*) and by an external project
# (test_external_types_*); see check_prov_style_trace.py.
set(_prov_cmd_test_prov_style_c ${CMAKE_BINARY_DIR}/bin/test_prov_style_c)
set(_prov_cmd_test_prov_style_cpp ${CMAKE_BINARY_DIR}/bin/test_prov_style_cpp)
set(_prov_cmd_test_external_types_c ${CMAKE_CURRENT_BINARY_DIR}/external_types/lineage_app_c)
set(_prov_cmd_test_external_types_cpp ${CMAKE_CURRENT_BINARY_DIR}/external_types/lineage_app_cpp)
foreach(test_name test_prov_style_c test_prov_style_cpp
                  test_external_types_c test_external_types_cpp)
    df_add_test(${test_name} ${_prov_cmd_${test_name}})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
    if(DFTRACER_TRACE_CHECK_PYTHON)
        df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/check_prov_style_trace.py 10
            "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*")
        set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
    endif()
endforeach()

# Event types with aggregation on: a type that is not aggregatable is traced in
# full, the rest of the app is aggregated; see check_event_types_trace.py.
foreach(_lang c cpp)
    set(test_name test_event_types_${_lang})
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
    if(DFTRACER_TRACE_CHECK_PYTHON)
        df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/check_event_types_trace.py
            "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*")
        set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
    endif()
endforeach()

# Removes the traces of a test's earlier runs before it runs, so its checker
# reads only the traces of this run.
function(df_clean_traces test_name)
    add_test(NAME clean_${test_name}
        COMMAND sh -c "rm -f \"$1\"-*.pfw*" sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name})
    set_tests_properties(clean_${test_name} PROPERTIES FIXTURES_SETUP traces_${test_name})
    set_tests_properties(${test_name} PROPERTIES FIXTURES_REQUIRED traces_${test_name})
endfunction()

# Regions with explicit start and end times, in the default and in ns units,
# and with aggregation on.
foreach(_variant US NS AGG)
    set(test_name test_timed_events_c_${_variant})
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_timed_events_c)
    set_common_properties(${test_name})
    df_clean_traces(${test_name})
    set(_check_flags "")
    if(_variant STREQUAL "AGG")
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
        set(_check_flags "--aggregated")
    else()
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_TIME_METRIC=${_variant})
    endif()
    if(DFTRACER_TRACE_CHECK_PYTHON)
        df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/check_timed_events_trace.py
            "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*" ${_check_flags})
        set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
    endif()
endforeach()

set(test_name test_fork_regions_c)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_fork_regions_c)
set_common_properties(${test_name})
df_clean_traces(${test_name})
if(DFTRACER_TRACE_CHECK_PYTHON)
    df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/check_fork_regions_trace.py
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*")
    set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

# Two libraries in one process, each with its own init and finalize, share
# one DFTracer; no event of either is lost. Cases A, B, C, F (a fork while
# both hold it), P and R (under LD_PRELOAD), T (threads) and Z (a finalize
# before any init) are in test_shared_init.c; S (a Python child started with
# "spawn") and M (Python and C in one process) are in py/test_shared_init.py.
set(_shared_init_cases A B C F P R T Z)
foreach(_case IN LISTS _shared_init_cases)
    set(_shared_init_cmd_${_case} ${CMAKE_BINARY_DIR}/bin/test_shared_init_c ${_case})
endforeach()
if(DFTRACER_BUILD_PYTHON_BINDINGS AND DEFINED DFTRACER_PYTHON_EXE
        AND NOT "${DFTRACER_PYTHON_EXE}" STREQUAL "")
    list(APPEND _shared_init_cases S M)
    foreach(_case S M)
        set(_shared_init_cmd_${_case} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/test_shared_init.py ${_case})
    endforeach()
endif()
foreach(_case IN LISTS _shared_init_cases)
    set(test_name test_shared_init_${_case})
    df_add_test(${test_name} ${_shared_init_cmd_${_case}})
    set_common_properties(${test_name})
    if(_case MATCHES "^[PR]$")
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
    else()
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
    endif()
    if(_case MATCHES "^[SM]$")
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
    endif()
    if(_case STREQUAL "S")
        # "spawn" forks a helper that execs the child: the service keeps the
        # helper's events, the in-process trace loses them at the exec, so its
        # twin checks only that it finishes.
        set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${test_name})
    endif()
    df_clean_traces(${test_name})
    if(DFTRACER_TRACE_CHECK_PYTHON)
        df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/check_shared_init_trace.py
            "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*" ${_case})
        set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
    endif()
endforeach()

set(test_name test_cpp_basic_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)

find_program(BASH_PROGRAM bash)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 29)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# FS records (file system / Lustre layout per traced file); see
# check_fs_trace.py.
set(test_name test_cpp_fs_metadata)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=1)
if(DFTRACER_TRACE_CHECK_PYTHON)
    df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/check_fs_trace.py
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*")
    set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

add_executable(test_posix_parity c/test_posix_parity.c)
add_dependencies(test_posix_parity ${PROJECT_NAME}_preload_dbg)

set(test_name test_posix_parity)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_posix_parity ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)

df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
    mkdirat openat unlinkat renameat fchmod fchmodat fchown fchownat openat64 fcntl64 ftruncate64 truncate64
    getcwd pipe sysconf mmap=2 munmap msync madvise mprotect mlock munlock mlockall munlockall
    opendir readdir readdir64 rewinddir closedir
    "stat|__xstat" "lstat|__lxstat" "stat64|__xstat64" "fstat|__fxstat" "fstatat|__fxstatat" "mknod|__xmknod"
    fileno fdopen tmpfile tmpfile64 fseeko ftello fseeko64 ftello64 fgetpos64 fsetpos64
    "fscanf|__isoc99_fscanf|__isoc23_fscanf")
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})

add_executable(test_fd_tracking c/test_fd_tracking.c)
target_compile_options(test_fd_tracking PRIVATE -O0 -U_FORTIFY_SOURCE)
add_executable(test_fortify_fd_tracking c/test_fd_tracking.c)
target_compile_options(test_fortify_fd_tracking PRIVATE -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2)
foreach(variant plain fortify)
    if(variant STREQUAL "plain")
        set(test_name test_fd_tracking)
        set(fprintf_event fprintf)
    else()
        set(test_name test_fortify_fd_tracking)
        set(fprintf_event __fprintf_chk)
    endif()
    add_dependencies(${test_name} ${PROJECT_NAME}_preload_dbg)
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name} ${CMAKE_CURRENT_BINARY_DIR}/data)
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
    df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
        open=1 dup=1 dup2=1 dup3=1 fcntl=1 creat=1 write=8 close=6
        fopen=1 fileno=2 ${fprintf_event}=1 fclose=2)
    set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
endforeach()

# Every thread does each call once per file per round, and main creates the
# files first, so each count is exact (issue #396). 8 x 20 x 5 still fails
# every run against the tables before that fix; more only slows valgrind.
set(_threads 8)
set(_files 20)
set(_rounds 5)
math(EXPR _calls "${_threads} * ${_files} * ${_rounds}")
math(EXPR _opens "${_calls} + ${_files}")
add_executable(test_threaded_io c/test_threaded_io.c)
target_compile_options(test_threaded_io PRIVATE -O0 -U_FORTIFY_SOURCE)
target_compile_definitions(test_threaded_io PRIVATE
    NTHREADS=${_threads} NFILES=${_files} ROUNDS=${_rounds})
target_link_libraries(test_threaded_io pthread)
add_dependencies(test_threaded_io ${PROJECT_NAME}_preload_dbg)
set(test_name test_threaded_io)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name} ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*
    "stat|__xstat=${_calls}" open=${_opens} write=${_files} pread=${_calls} close=${_opens}
    fopen=${_calls} fread=${_calls} fclose=${_calls}
    opendir=${_calls} readdir=${_calls} closedir=${_calls})
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})

# Adversarial load for the producer-path optimizations (long names, records
# larger than a block's room, many and fresh keys, more strings than a block
# has interning ids, a reused name buffer, long paths, 4 threads, regions left
# open and finalized twice). Its pc_ twin checks that producer/consumer mode
# traces exactly the same.
add_executable(test_pc_stress cpp/test_pc_stress.cpp)
target_link_libraries(test_pc_stress ${PROJECT_NAME}_core_dbg pthread)
add_dependencies(test_pc_stress ${PROJECT_NAME}_core_dbg)
# About 10 s normally: a regression that slows events down (a map that keeps
# growing, say) fails fast instead of hanging; the pc_ twin gets 2x + 60 s.
# 64 KiB blocks: each thread leaves several blocks for the exit, which renders
# them on several threads and must still write each thread's events in order.
function(add_pc_stress_test test_name)
    cmake_parse_arguments(ARG "" "WRITE_BUFFER_SIZE" "" ${ARGN})
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_pc_stress ${CMAKE_CURRENT_BINARY_DIR}/data 1)
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INC_METADATA=1)
    if(ARG_WRITE_BUFFER_SIZE)
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_WRITE_BUFFER_SIZE=${ARG_WRITE_BUFFER_SIZE})
    endif()
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 120 RESOURCE_LOCK pc_stress_data)
    if(DFTRACER_TRACE_CHECK_PYTHON)
        df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/check_pc_stress.py
            "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*" 1)
        set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
    endif()
endfunction()
add_pc_stress_test(test_pc_stress)
add_pc_stress_test(test_pc_stress_small_blocks WRITE_BUFFER_SIZE 65536)
if(TARGET ${PROJECT_NAME}_service)
    # Everything spills (no service) and is aggregated there: the same
    # aggregated rows as in-process (deferred metadata hashes).
    set(test_name pc_test_spill_aggregation)
    df_add_test(${test_name} ${BASH_PROGRAM}
        ${CMAKE_CURRENT_SOURCE_DIR}/pc/run_pc_spill_aggregation.sh
        ${CMAKE_CURRENT_BINARY_DIR}/pc/spill_aggregation
        ${CMAKE_BINARY_DIR}/bin/test_pc_stress ${CMAKE_CURRENT_BINARY_DIR}/pc/spill_aggregation_data 1)
    set_common_linker_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/pc/spill_aggregation_data)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/pc/spill_aggregation_data)
    set_tests_properties(${test_name} PROPERTIES LABELS pc TIMEOUT 180)
endif()
# A 4 KiB write buffer makes the threads swap and flush it all the time.
set(test_name test_threaded_io_small_buffer)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_threaded_io ${CMAKE_CURRENT_BINARY_DIR}/data_small_buffer)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_WRITE_BUFFER_SIZE=4096)
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
    "stat|__xstat=${_calls}" open=${_opens} write=${_files} pread=${_calls} close=${_opens}
    fopen=${_calls} fread=${_calls} fclose=${_calls}
    opendir=${_calls} readdir=${_calls} closedir=${_calls})
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_threaded_io_aggregated)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_threaded_io ${CMAKE_CURRENT_BINARY_DIR}/data_aggregated)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_WRITE_BUFFER_SIZE=4096)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_TRACE_INTERVAL_MS=1)
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_aggregated_counts.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
    "stat|__xstat=${_calls}" open=${_opens} write=${_files} pread=${_calls} close=${_opens}
    fopen=${_calls} fread=${_calls} fclose=${_calls}
    opendir=${_calls} readdir=${_calls} closedir=${_calls})
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})

add_executable(test_fork_flush c/test_fork_flush.c)
target_link_libraries(test_fork_flush pthread)
add_dependencies(test_fork_flush ${PROJECT_NAME}_preload_dbg)
set(test_name test_fork_flush)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name} ${CMAKE_CURRENT_BINARY_DIR}/data_fork_flush)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_WRITE_BUFFER_SIZE=4096)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 300)
# Its event count depends on timing, so its twin checks only that it finishes.
set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${test_name})

add_executable(test_long_event c/test_long_event.c)
target_link_libraries(test_long_event ${PROJECT_NAME}_core_dbg)
add_dependencies(test_long_event ${PROJECT_NAME}_core_dbg)
set(test_name test_long_event)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name})
set_common_properties(${test_name})
df_clean_traces(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh
    ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* LONG_EVENT=1 AFTER_LONG=5)
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
if(DFTRACER_TRACE_CHECK_PYTHON)
    df_add_test(check_long_lines_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/check_long_event_trace.py
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw.gz")
    set_tests_properties(check_long_lines_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

add_executable(test_metadata_copy c/test_metadata_copy.c)
target_link_libraries(test_metadata_copy ${PROJECT_NAME}_core_dbg)
add_dependencies(test_metadata_copy ${PROJECT_NAME}_core_dbg)
set(test_name test_metadata_copy)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name})
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh
    ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* COPY_REGION=1 COPY_RECORD=1)
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
if(DFTRACER_TRACE_CHECK_PYTHON)
    df_add_test(check_copy_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/check_metadata_copy_trace.py
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw*")
    set_tests_properties(check_copy_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

add_executable(test_long_aggregated c/test_long_aggregated.c)
target_link_libraries(test_long_aggregated ${PROJECT_NAME}_core_dbg)
add_dependencies(test_long_aggregated ${PROJECT_NAME}_core_dbg)
set(test_name test_long_aggregated)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name})
set_common_properties(${test_name})
df_clean_traces(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_TYPE=FULL)
if(DFTRACER_TRACE_CHECK_PYTHON)
    df_add_test(check_long_lines_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/check_long_event_trace.py
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw.gz" aggregated)
    set_tests_properties(check_long_lines_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

# SIGTERM on a thread that logs: the trace is written and the process ends.
add_executable(test_signal_teardown c/test_signal_teardown.c)
target_link_libraries(test_signal_teardown ${PROJECT_NAME}_core_dbg pthread)
add_dependencies(test_signal_teardown ${PROJECT_NAME}_core_dbg)
set(test_name test_signal_teardown)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name})
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_BIND_SIGNALS=1)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 600)
df_clean_traces(${test_name})
# The newest trace is the last child's: finalize wrote its end event.
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh
    "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw.gz" busy end=1)
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${test_name})
# A traced parent: SIGTERM to each forked child must not end the parent.
set(test_name test_signal_teardown_fork)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_signal_teardown --init-parent)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_BIND_SIGNALS=1)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 600)
set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${test_name})
set(test_name test_signal_teardown_locked)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_signal_teardown --hold-lock)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_BIND_SIGNALS=1)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 900)
set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${test_name})

# SIGTERM under LD_PRELOAD (DFTRACER_INIT=PRELOAD): buffered events must reach
# the trace when DFTRACER_BIND_SIGNALS=1.
add_executable(test_signal_teardown_preload c/test_signal_teardown_preload.c)
add_dependencies(test_signal_teardown_preload ${PROJECT_NAME}_preload_dbg)
set(test_name test_signal_teardown_preload)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name}
    ${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so
    ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_BIND_SIGNALS=1)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 120)
df_clean_traces(${test_name})
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh
    "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw.gz" open=1 write=1 close=1 unlink=1 end=1)
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${test_name})

# POSIX exec* interceptors must record every argv entry, not only the first 6.
add_executable(test_exec_args c/test_exec_args.c)
add_dependencies(test_exec_args ${PROJECT_NAME}_preload_dbg)
set(test_name test_exec_args)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name})
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INC_METADATA=1)
df_clean_traces(${test_name})
if(DFTRACER_TRACE_CHECK_PYTHON)
    df_add_test(check_events_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/check_exec_args_trace.py
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw.gz")
    set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

# DFTRACER_MIN_DURATION_NS: regions shorter than it are not traced; the
# default (0) traces everything. dftracer's own events (start, end) are kept.
add_executable(test_min_duration c/test_min_duration.c)
target_link_libraries(test_min_duration ${PROJECT_NAME}_core_dbg)
add_dependencies(test_min_duration ${PROJECT_NAME}_core_dbg)
foreach(_variant on off)
    set(test_name test_min_duration_${_variant})
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_min_duration)
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=FUNCTION)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INC_METADATA=1)
    if(_variant STREQUAL "on")
        # 10 ms: the 20 ms regions stay, the empty ones go.
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_MIN_DURATION_NS=10000000)
        set(_expect fast_region=0 slow_region=20)
    else()
        set(_expect fast_region=20 slow_region=20)
    endif()
    df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}-*.pfw.gz" ${_expect} start=1 end=1)
    set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
endforeach()

# The writer thread holds aggregator shard locks at fork.
set(test_name test_fork_flush_aggregated)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_fork_flush ${CMAKE_CURRENT_BINARY_DIR}/data_fork_flush_aggregated)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_WRITE_BUFFER_SIZE=4096)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_TRACE_INTERVAL_MS=1)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 300)
set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${test_name})

add_executable(test_relative_path c/test_relative_path.c)
add_dependencies(test_relative_path ${PROJECT_NAME}_preload_dbg)
df_add_test(test_relative_path ${CMAKE_BINARY_DIR}/bin/test_relative_path ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(test_relative_path)
set_property(TEST test_relative_path APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST test_relative_path APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
df_add_test(check_events_test_relative_path ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/test_relative_path*
    open=1 write=1 close=1 access=2 fopen=1 fclose=1 rename=1 unlink=2)
set_tests_properties(check_events_test_relative_path PROPERTIES DEPENDS test_relative_path)

include(CheckSymbolExists)
set(CMAKE_REQUIRED_DEFINITIONS -D_GNU_SOURCE)
check_symbol_exists(close_range unistd.h DFTRACER_TEST_HAVE_CLOSE_RANGE)
unset(CMAKE_REQUIRED_DEFINITIONS)
add_executable(test_more_io c/test_more_io.c)
target_compile_options(test_more_io PRIVATE -O0 -U_FORTIFY_SOURCE)
add_executable(test_fortify_more_io c/test_more_io.c)
target_compile_options(test_fortify_more_io PRIVATE -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2)
foreach(variant plain fortify)
    if(variant STREQUAL "plain")
        set(test_name test_more_io)
        set(more_io_events dprintf=1 vdprintf=1 fwrite_unlocked=1 fread_unlocked=1
            fputs_unlocked=1 fgets_unlocked=1 fputc_unlocked=1 fgetc_unlocked=1)
    else()
        set(test_name test_fortify_more_io)
        set(more_io_events __dprintf_chk=1 __vdprintf_chk=1)
    endif()
    if(DFTRACER_TEST_HAVE_CLOSE_RANGE)
        list(APPEND more_io_events dup=2 close_range=1 closefrom=1)
    endif()
    add_dependencies(${test_name} ${PROJECT_NAME}_preload_dbg)
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name} ${CMAKE_CURRENT_BINARY_DIR}/data)
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
    df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
        open=1 write=1 close ${more_io_events})
    set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})
endforeach()

add_executable(test_extra_io c/test_extra_io.c)
target_compile_options(test_extra_io PRIVATE -O0 -U_FORTIFY_SOURCE)
target_link_libraries(test_extra_io rt)
add_dependencies(test_extra_io ${PROJECT_NAME}_preload_dbg)
set(test_name test_extra_io)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/${test_name} ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
    pwritev2=1 preadv2=1 fallocate=1 readahead=1 sync_file_range=1 syncfs=1 sync=1 lockf=1 ioctl=1
    fstatfs=1 statfs=1 statx=1 euidaccess=1 lchmod=1
    utimes=1 lutimes=1 futimes=1 futimesat=1 utimensat=1 futimens=1
    fsetxattr=1 fgetxattr=1 setxattr=1 getxattr=1 lsetxattr=1 lgetxattr=1
    listxattr=1 llistxattr=1 flistxattr=1 removexattr=1 lremovexattr=1 fremovexattr=1
    pipe2=1 splice=1 aio_write=1 aio_error aio_return=1
    renameat2=1 mkfifoat=1 mkstemp=1 write=1 mkostemps=1 mkdtemp=1
    fdopendir=1 telldir=1 readdir_r=1 seekdir=1 scandir=1 scandirat=1 scandirat64=1 nftw=1 mremap=1
    fputws=1 fputwc=1 fwprintf=1 fflush_unlocked=1 fgetws=1 fgetwc=2 ungetwc=1
    "fwscanf|__isoc99_fwscanf|__isoc23_fwscanf=1" feof_unlocked=1 ferror_unlocked=1 fileno_unlocked=1
    fcloseall=1 fchdir=1)
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})

add_executable(test_posix_fortify c/test_posix_fortify.c)
target_compile_options(test_posix_fortify PRIVATE -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2)
add_dependencies(test_posix_fortify ${PROJECT_NAME}_preload_dbg)

set(test_name test_posix_fortify)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_posix_fortify ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)

df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
    __open_2 __open64_2 __openat_2 __openat64_2 __read_chk __pread_chk __pread64_chk
    __readlink_chk __readlinkat_chk __getcwd_chk __realpath_chk __fread_chk __fgets_chk)
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})

add_executable(test_own_malloc c/test_own_malloc.c)
target_compile_options(test_own_malloc PRIVATE -O0)
target_link_libraries(test_own_malloc pthread)
add_dependencies(test_own_malloc ${PROJECT_NAME}_preload_dbg)

set(test_name test_own_malloc)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_own_malloc ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 60)
df_add_test(check_events_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*
    sysconf open write close)
set_tests_properties(check_events_${test_name} PROPERTIES DEPENDS ${test_name})

# GOTCHA's dlopen wrapper must search the calling library's RUNPATH
# (cmake/modules/gotcha-patches): the target is found only through it.
set(_dlopen_dir ${CMAKE_CURRENT_BINARY_DIR}/dlopen_path)
add_library(dft_dlopen_target SHARED c/dlopen_path/target.c)
set_target_properties(dft_dlopen_target PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${_dlopen_dir}/sub)
add_library(dft_dlopen_caller SHARED c/dlopen_path/caller.c)
target_link_libraries(dft_dlopen_caller PRIVATE ${CMAKE_DL_LIBS})
target_link_options(dft_dlopen_caller PRIVATE -Wl,--enable-new-dtags)
set_target_properties(dft_dlopen_caller PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${_dlopen_dir}
    BUILD_WITH_INSTALL_RPATH OFF
    BUILD_RPATH "\$ORIGIN/sub")
add_dependencies(dft_dlopen_caller dft_dlopen_target)
add_executable(test_dlopen_caller_path c/dlopen_path/main.c)
target_link_libraries(test_dlopen_caller_path dft_dlopen_caller ${CMAKE_DL_LIBS})
set_target_properties(test_dlopen_caller_path PROPERTIES BUILD_WITH_INSTALL_RPATH OFF)
add_dependencies(test_dlopen_caller_path ${PROJECT_NAME}_preload_dbg)
set(test_name test_dlopen_caller_path)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_dlopen_caller_path)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_tests_properties(${test_name} PROPERTIES TIMEOUT 60)

set(test_name test_cpp_basic_app_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 29)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_cpp_basic_app_only_yaml)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_CONFIGURATION=${CMAKE_CURRENT_SOURCE_DIR}/yaml/conf.yaml)
set_common_properties(${test_name})

set(test_name test_cpp_basic_app_aggregate_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 14)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_cpp_basic_app_aggregate_selective_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_TYPE=SELECTIVE)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_FILE=${CMAKE_CURRENT_SOURCE_DIR}/yaml/rules.yaml)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 14)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_cpp_basic_app_disable_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=0)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_not.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 0)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_c_basic_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 4)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_c_basic_app_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 4)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_c_basic_app_aggregate_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 11)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_c_basic_app_aggregate_selective_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_TYPE=SELECTIVE)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_FILE=${CMAKE_CURRENT_SOURCE_DIR}/yaml/rules.yaml)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 11)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_c_basic_app_disable_only)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c ${CMAKE_CURRENT_BINARY_DIR}/data 1)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=0)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_not.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 0)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_cpp_basic_meta)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 29)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_cpp_basic_affinity)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_SET_CORE_AFFINITY=1)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 29)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_py_disable_only)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/test.py --format=npz --data_dir=${CMAKE_CURRENT_BINARY_DIR})
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=0)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_not.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 0)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

set(test_name test_py_both)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/test.py --format=npz --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})

# A traced file whose name holds JSON and shell special characters keeps its
# real name in the FH record; see check_odd_names_trace.py.
set(test_name test_py_odd_names)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/test_odd_names.py ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/data)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
if(DFTRACER_TRACE_CHECK_PYTHON)
    df_add_test(check_${test_name} ${DFTRACER_TRACE_CHECK_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/check_odd_names_trace.py
        "${CMAKE_CURRENT_BINARY_DIR}/${test_name}*.pfw*")
    set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

set(test_name test_py_aggregation_both)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/test.py --format=npz --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_TYPE=SELECTIVE)

set(test_name test_py_aggregation_selective_both)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/test.py --format=npz --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_AGGREGATION=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_TYPE=SELECTIVE)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_AGGREGATION_FILE=${CMAKE_CURRENT_SOURCE_DIR}/yaml/rules.yaml)

# ########################################################################
# AI Logging Test
# ########################################################################

# # Normal Run
set(test_name test_py_ai_logging_normal)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=HYBRID)

# check_file.sh counts every line: keep out the FS records, which depend on
# where the tree is (they are checked by test_cpp_fs_metadata).
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=0)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw* 75)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# # Normal Run + Epoch as Metadata
set(test_name test_py_ai_logging_epoch_as_metadata)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2 --epoch-as-metadata)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=HYBRID)

# check_file.sh counts every line: keep out the FS records, which depend on
# where the tree is (they are checked by test_cpp_fs_metadata).
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=0)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw* 75)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# # Disable DFTracer
set(test_name test_py_ai_logging_disable_only)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2)
set_common_properties(${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=0)

df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_not.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw*)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# # Disable Category

# ## ALL Category
set(test_name test_py_ai_logging_disable_cat_all)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2 --disable-ai-cat all)
df_clean_traces(${test_name})
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=HYBRID)

# The trace keeps its metadata and start and end lines, but no event.
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_no_events.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw*)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})
# Python goes in the environment: a python word on the command line would make
# the valgrind python runner take this shell check.
set_property(TEST check_file_exists_${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_PYTHON_EXE=${DFTRACER_PYTHON_EXE})

# ## DataLoader category
set(test_name test_py_ai_logging_disable_cat_dataloader)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2 --disable-ai-cat dataloader)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=HYBRID)

# check_file.sh counts every line: keep out the FS records, which depend on
# where the tree is (they are checked by test_cpp_fs_metadata).
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=0)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw* 60)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# ## Device category
set(test_name test_py_ai_logging_disable_cat_device)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2 --disable-ai-cat device)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=HYBRID)

# check_file.sh counts every line: keep out the FS records, which depend on
# where the tree is (they are checked by test_cpp_fs_metadata).
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=0)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw* 69)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# ## Compute category
set(test_name test_py_ai_logging_disable_cat_compute)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2 --disable-ai-cat compute)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=HYBRID)

# check_file.sh counts every line: keep out the FS records, which depend on
# where the tree is (they are checked by test_cpp_fs_metadata).
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=0)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw* 51)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# ## Checkpoint category
set(test_name test_py_ai_logging_disable_cat_ckpt)
df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/ai_logging.py --data_dir=${CMAKE_CURRENT_BINARY_DIR}/data --niter 3 --num_files 2 --disable-ai-cat ckpt)
set_common_properties(${test_name} ${DFTRACER_PYTHON_H5PY_LIBDIR} ${DFTRACER_TEST_OPTIONAL_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT PYTHONPATH=$ENV{PYTHONPATH}:${CMAKE_SOURCE_DIR}/venv/${DFTRACER_LIBDIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload.so)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_BINARY_DIR})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=HYBRID)

# check_file.sh counts every line: keep out the FS records, which depend on
# where the tree is (they are checked by test_cpp_fs_metadata).
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=0)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*-app.pfw* 72)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# ########################################################################
# ## END OF AI LOGGING TEST
# ########################################################################
set(TEST_SRC ${CMAKE_CURRENT_SOURCE_DIR}/util.h)

if(ENABLE_DLIO_BENCHMARK_TESTS)
    set(test_name python_test_py_disable_only)
    df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/python_test.py --format=npz)
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=0)

    set(test_name python_test_py_disable_io_only)
    df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/python_test.py --format=npz --log_dir=${CMAKE_CURRENT_BINARY_DIR}/${test_name} --data_dir=${CMAKE_CURRENT_BINARY_DIR})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=1)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DISABLE_IO=1)

    set(test_name python_test_py_io_all_only)
    df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/python_test.py --format=npz --log_dir=${CMAKE_CURRENT_BINARY_DIR}/${test_name} --data_dir=${CMAKE_CURRENT_BINARY_DIR})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=1)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=all)

    set(test_name python_test_py_io_specific_only)
    df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/python_test.py --format=npz --log_dir=${CMAKE_CURRENT_BINARY_DIR}/${test_name} --data_dir=${CMAKE_CURRENT_BINARY_DIR})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=1)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR})

    set(test_name python_test_py_io_specific_meta_only)
    df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/python_test.py --format=npz --log_dir=${CMAKE_CURRENT_BINARY_DIR}/${test_name} --data_dir=${CMAKE_CURRENT_BINARY_DIR})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=1)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR})

    set(test_name python_test_py_io_all_meta_only)
    df_add_test(${test_name} ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/python_test.py --format=npz --log_dir=${CMAKE_CURRENT_BINARY_DIR}/${test_name} --data_dir=${CMAKE_CURRENT_BINARY_DIR})
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=1)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=all)
    add_subdirectory(dlio_benchmark)
endif()

# =============================================================================
# MPI Tests
# =============================================================================
if(DFTRACER_MPI_ENABLE)
    set(DFTRACER_MPI_TEST_LAUNCHER "auto" CACHE STRING
        "MPI launcher used by DFTracer CTest MPI tests. Options: auto, flux, srun, mpirun, or an absolute launcher path")
    set_property(CACHE DFTRACER_MPI_TEST_LAUNCHER PROPERTY STRINGS auto flux srun mpirun)

    set(_dftracer_mpi_test_launcher "")
    set(_dftracer_mpi_test_flags ${MPIEXEC_PREFLAGS})

    if(DFTRACER_MPI_TEST_LAUNCHER STREQUAL "auto")
        find_program(_dftracer_flux_launcher flux)
        find_program(_dftracer_srun_launcher srun)
        find_program(_dftracer_mpirun_launcher mpirun)

        if(_dftracer_flux_launcher)
            set(_dftracer_mpi_test_launcher ${_dftracer_flux_launcher})
            # Use "flux run" semantics for test launch.
            list(APPEND _dftracer_mpi_test_flags run)
        elseif(_dftracer_srun_launcher)
            set(_dftracer_mpi_test_launcher ${_dftracer_srun_launcher})
        elseif(_dftracer_mpirun_launcher)
            set(_dftracer_mpi_test_launcher ${_dftracer_mpirun_launcher})
        elseif(MPIEXEC)
            set(_dftracer_mpi_test_launcher ${MPIEXEC})
        else()
            message(FATAL_ERROR "[DFTracer] No MPI launcher found. Set DFTRACER_MPI_TEST_LAUNCHER to a valid launcher path.")
        endif()
    elseif(DFTRACER_MPI_TEST_LAUNCHER STREQUAL "flux")
        find_program(_dftracer_flux_launcher flux)
        if(NOT _dftracer_flux_launcher)
            message(FATAL_ERROR "[DFTracer] DFTRACER_MPI_TEST_LAUNCHER=flux but 'flux' was not found in PATH")
        endif()
        set(_dftracer_mpi_test_launcher ${_dftracer_flux_launcher})
        list(APPEND _dftracer_mpi_test_flags run)
    elseif(DFTRACER_MPI_TEST_LAUNCHER STREQUAL "srun")
        find_program(_dftracer_srun_launcher srun)
        if(NOT _dftracer_srun_launcher)
            message(FATAL_ERROR "[DFTracer] DFTRACER_MPI_TEST_LAUNCHER=srun but 'srun' was not found in PATH")
        endif()
        set(_dftracer_mpi_test_launcher ${_dftracer_srun_launcher})
    elseif(DFTRACER_MPI_TEST_LAUNCHER STREQUAL "mpirun")
        find_program(_dftracer_mpirun_launcher mpirun)
        if(NOT _dftracer_mpirun_launcher)
            message(FATAL_ERROR "[DFTracer] DFTRACER_MPI_TEST_LAUNCHER=mpirun but 'mpirun' was not found in PATH")
        endif()
        set(_dftracer_mpi_test_launcher ${_dftracer_mpirun_launcher})
    else()
        if(NOT IS_ABSOLUTE "${DFTRACER_MPI_TEST_LAUNCHER}")
            message(FATAL_ERROR "[DFTracer] DFTRACER_MPI_TEST_LAUNCHER must be auto/flux/srun/mpirun or an absolute path")
        endif()
        if(NOT EXISTS "${DFTRACER_MPI_TEST_LAUNCHER}")
            message(FATAL_ERROR "[DFTracer] DFTRACER_MPI_TEST_LAUNCHER path does not exist: ${DFTRACER_MPI_TEST_LAUNCHER}")
        endif()
        set(_dftracer_mpi_test_launcher ${DFTRACER_MPI_TEST_LAUNCHER})
    endif()

    if(NOT "${DFTRACER_MPI_TEST_LAUNCHER_FLAGS}" STREQUAL "")
        separate_arguments(_dftracer_mpi_test_user_flags NATIVE_COMMAND "${DFTRACER_MPI_TEST_LAUNCHER_FLAGS}")
        list(APPEND _dftracer_mpi_test_flags ${_dftracer_mpi_test_user_flags})
    endif()

    message(STATUS "[DFTracer] MPI test launcher: ${_dftracer_mpi_test_launcher}")
    message(STATUS "[DFTracer] MPI test launcher flags: ${_dftracer_mpi_test_flags}")

    function(df_set_mpi_test_properties test_name)
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 300)
        # Flux/MPIR launchers manage signal handlers; forcing DFTRACER signal binding can break launcher startup.
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_BIND_SIGNALS=0)
    endfunction()

    # Preloads the ranks only. Via the test ENVIRONMENT it would also reach the
    # launcher, and tracing mpirun/hydra deadlocks their signal handlers.
    set(_dftracer_mpi_preload_prefix ${SYSTEM_CMAKE} -E env
        LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so
        DFTRACER_INIT=PRELOAD)

    # Build MPI test executables
    add_executable(test_c_mpi c/test_mpi.c)
    target_compile_options(test_c_mpi PRIVATE ${DFTRACER_FUNCTION_FLAGS})
    target_link_libraries(test_c_mpi ${PROJECT_NAME}_core_dbg ${MPI_CXX_LIBRARIES})
    target_include_directories(test_c_mpi PRIVATE ${MPI_CXX_INCLUDE_DIRS})
    add_dependencies(test_c_mpi ${PROJECT_NAME}_core_dbg)

    add_executable(test_cpp_mpi cpp/test_mpi.cpp)
    target_compile_options(test_cpp_mpi PRIVATE ${DFTRACER_FUNCTION_FLAGS})
    target_link_libraries(test_cpp_mpi ${PROJECT_NAME}_core_dbg ${MPI_CXX_LIBRARIES})
    target_include_directories(test_cpp_mpi PRIVATE ${MPI_CXX_INCLUDE_DIRS})
    add_dependencies(test_cpp_mpi ${PROJECT_NAME}_core_dbg)

    # C MPI test with preload
    set(test_name test_c_mpi_preload)
    df_add_test(${test_name} ${_dftracer_mpi_test_launcher} ${_dftracer_mpi_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${_dftracer_mpi_preload_prefix} ${CMAKE_BINARY_DIR}/bin/test_c_mpi ${CMAKE_CURRENT_BINARY_DIR}/data)
    set_common_properties(${test_name})
    df_set_mpi_test_properties(${test_name})

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 10)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

    # C MPI test with app init
    set(test_name test_c_mpi_app)
    df_add_test(${test_name} ${_dftracer_mpi_test_launcher} ${_dftracer_mpi_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${CMAKE_BINARY_DIR}/bin/test_c_mpi ${CMAKE_CURRENT_BINARY_DIR}/data 1)
    set_common_properties(${test_name})
    df_set_mpi_test_properties(${test_name})

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 10)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

    # C++ MPI test with preload
    set(test_name test_cpp_mpi_preload)
    df_add_test(${test_name} ${_dftracer_mpi_test_launcher} ${_dftracer_mpi_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${_dftracer_mpi_preload_prefix} ${CMAKE_BINARY_DIR}/bin/test_cpp_mpi ${CMAKE_CURRENT_BINARY_DIR}/data)
    set_common_properties(${test_name})
    df_set_mpi_test_properties(${test_name})

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 10)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

    # C++ MPI test with app init
    set(test_name test_cpp_mpi_app)
    df_add_test(${test_name} ${_dftracer_mpi_test_launcher} ${_dftracer_mpi_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${CMAKE_BINARY_DIR}/bin/test_cpp_mpi ${CMAKE_CURRENT_BINARY_DIR}/data 1)
    set_common_properties(${test_name})
    df_set_mpi_test_properties(${test_name})

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 10)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})
endif()

# =============================================================================
# HDF5 Tests
# =============================================================================
if(DFTRACER_HDF5_ENABLE)
    function(df_link_hdf5 target_name)
        if(TARGET HDF5::HDF5)
            target_link_libraries(${target_name} HDF5::HDF5)
        else()
            if(DEFINED HDF5_C_LIBRARIES)
                target_link_libraries(${target_name} ${HDF5_C_LIBRARIES})
            endif()
            if(DEFINED HDF5_LIBRARIES)
                target_link_libraries(${target_name} ${HDF5_LIBRARIES})
            endif()
            if(DEFINED HDF5_INCLUDE_DIRS)
                target_include_directories(${target_name} PRIVATE ${HDF5_INCLUDE_DIRS})
            endif()
        endif()
        # With MPI in the build, mpi.h (and OpenMPI's C++ bindings) reach these
        # programs through the include path, and dftracer_core no longer passes
        # MPI on to what links it: the MPI module keeps it private.
        if(DFTRACER_MPI_ENABLE AND MPI_CXX_LIBRARIES)
            target_link_libraries(${target_name} ${MPI_CXX_LIBRARIES})
        endif()
    endfunction()

    # Build standalone HDF5 test executables
    add_executable(test_c_hdf5 c/test_hdf5.c)
    target_compile_options(test_c_hdf5 PRIVATE ${DFTRACER_FUNCTION_FLAGS})
    target_link_libraries(test_c_hdf5 ${PROJECT_NAME}_core_dbg)
    df_link_hdf5(test_c_hdf5)
    add_dependencies(test_c_hdf5 ${PROJECT_NAME}_core_dbg)

    add_executable(test_cpp_hdf5 cpp/test_hdf5.cpp)
    target_compile_options(test_cpp_hdf5 PRIVATE ${DFTRACER_FUNCTION_FLAGS})
    target_link_libraries(test_cpp_hdf5 ${PROJECT_NAME}_core_dbg)
    df_link_hdf5(test_cpp_hdf5)
    add_dependencies(test_cpp_hdf5 ${PROJECT_NAME}_core_dbg)

    # C HDF5 test with preload
    set(test_name test_c_hdf5_preload)
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c_hdf5 ${CMAKE_CURRENT_BINARY_DIR}/data)
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 8)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

    # C HDF5 test with app init
    set(test_name test_c_hdf5_app)
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c_hdf5 ${CMAKE_CURRENT_BINARY_DIR}/data 1)
    set_common_properties(${test_name})

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 8)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

    # C++ HDF5 test with preload
    set(test_name test_cpp_hdf5_preload)
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp_hdf5 ${CMAKE_CURRENT_BINARY_DIR}/data)
    set_common_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT LD_PRELOAD=${DFTRACER_TEST_PRELOAD_DIR}libdftracer_preload_dbg.so)
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_INIT=PRELOAD)

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 8)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

    # C++ HDF5 test with app init
    set(test_name test_cpp_hdf5_app)
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp_hdf5 ${CMAKE_CURRENT_BINARY_DIR}/data 1)
    set_common_properties(${test_name})

    df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 8)
    set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

    # Build MPI + HDF5 test executables and tests when MPI is enabled
    if(DFTRACER_MPI_ENABLE)
        set(_dftracer_mpi_hdf5_test_launcher ${_dftracer_mpi_test_launcher})
        set(_dftracer_mpi_hdf5_test_flags ${_dftracer_mpi_test_flags})

        if(HDF5_IS_PARALLEL)
        # test_c_hdf5_mpi uses H5Pset_fapl_mpio which requires parallel HDF5
        add_executable(test_c_hdf5_mpi c/test_hdf5_mpi.c)
        target_compile_options(test_c_hdf5_mpi PRIVATE ${DFTRACER_FUNCTION_FLAGS})
        target_link_libraries(test_c_hdf5_mpi ${PROJECT_NAME}_core_dbg ${MPI_CXX_LIBRARIES})
        target_include_directories(test_c_hdf5_mpi PRIVATE ${MPI_CXX_INCLUDE_DIRS})
        df_link_hdf5(test_c_hdf5_mpi)
        add_dependencies(test_c_hdf5_mpi ${PROJECT_NAME}_core_dbg)

        add_executable(test_cpp_hdf5_mpi cpp/test_hdf5_mpi.cpp)
        target_compile_options(test_cpp_hdf5_mpi PRIVATE ${DFTRACER_FUNCTION_FLAGS})
        target_link_libraries(test_cpp_hdf5_mpi ${PROJECT_NAME}_core_dbg ${MPI_CXX_LIBRARIES})
        target_include_directories(test_cpp_hdf5_mpi PRIVATE ${MPI_CXX_INCLUDE_DIRS})
        df_link_hdf5(test_cpp_hdf5_mpi)
        add_dependencies(test_cpp_hdf5_mpi ${PROJECT_NAME}_core_dbg)

        # C MPI+HDF5 test with preload
        set(test_name test_c_hdf5_mpi_preload)
        df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${_dftracer_mpi_preload_prefix} ${CMAKE_BINARY_DIR}/bin/test_c_hdf5_mpi ${CMAKE_CURRENT_BINARY_DIR}/data)
        set_common_properties(${test_name})
        df_set_mpi_test_properties(${test_name})

        df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 12)
        set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

        # C MPI+HDF5 test with app init
        set(test_name test_c_hdf5_mpi_app)
        df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${CMAKE_BINARY_DIR}/bin/test_c_hdf5_mpi ${CMAKE_CURRENT_BINARY_DIR}/data 1)
        set_common_properties(${test_name})
        df_set_mpi_test_properties(${test_name})

        df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 12)
        set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

        # C++ MPI+HDF5 test with preload
        set(test_name test_cpp_hdf5_mpi_preload)
        df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${_dftracer_mpi_preload_prefix} ${CMAKE_BINARY_DIR}/bin/test_cpp_hdf5_mpi ${CMAKE_CURRENT_BINARY_DIR}/data)
        set_common_properties(${test_name})
        df_set_mpi_test_properties(${test_name})

        df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 12)
        set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

        # C++ MPI+HDF5 test with app init
        set(test_name test_cpp_hdf5_mpi_app)
        df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${CMAKE_BINARY_DIR}/bin/test_cpp_hdf5_mpi ${CMAKE_CURRENT_BINARY_DIR}/data 1)
        set_common_properties(${test_name})
        df_set_mpi_test_properties(${test_name})

        df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 12)
        set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

        # Parallel HDF5-specific tests (H5Pset_fapl_mpio etc.)
            # Build Parallel HDF5-specific test executables
            add_executable(test_c_hdf5_parallel c/test_hdf5_parallel.c)
            target_compile_options(test_c_hdf5_parallel PRIVATE ${DFTRACER_FUNCTION_FLAGS})
            target_link_libraries(test_c_hdf5_parallel ${PROJECT_NAME}_core_dbg ${MPI_CXX_LIBRARIES})
            target_include_directories(test_c_hdf5_parallel PRIVATE ${MPI_CXX_INCLUDE_DIRS})
            df_link_hdf5(test_c_hdf5_parallel)
            add_dependencies(test_c_hdf5_parallel ${PROJECT_NAME}_core_dbg)

            add_executable(test_cpp_hdf5_parallel cpp/test_hdf5_parallel.cpp)
            target_compile_options(test_cpp_hdf5_parallel PRIVATE ${DFTRACER_FUNCTION_FLAGS})
            target_link_libraries(test_cpp_hdf5_parallel ${PROJECT_NAME}_core_dbg ${MPI_CXX_LIBRARIES})
            target_include_directories(test_cpp_hdf5_parallel PRIVATE ${MPI_CXX_INCLUDE_DIRS})
            df_link_hdf5(test_cpp_hdf5_parallel)
            add_dependencies(test_cpp_hdf5_parallel ${PROJECT_NAME}_core_dbg)

            # Keep line threshold permissive for small output variability.
            set(_hdf5_parallel_expected_lines 6)

            # C Parallel-HDF5 test with preload
            set(test_name test_c_hdf5_parallel_preload)
            df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${_dftracer_mpi_preload_prefix} ${CMAKE_BINARY_DIR}/bin/test_c_hdf5_parallel ${CMAKE_CURRENT_BINARY_DIR}/data)
            set_common_properties(${test_name})
            df_set_mpi_test_properties(${test_name})

            df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* ${_hdf5_parallel_expected_lines})
            set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

            # C Parallel-HDF5 test with app init
            set(test_name test_c_hdf5_parallel_app)
            df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${CMAKE_BINARY_DIR}/bin/test_c_hdf5_parallel ${CMAKE_CURRENT_BINARY_DIR}/data 1)
            set_common_properties(${test_name})
            df_set_mpi_test_properties(${test_name})

            df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* ${_hdf5_parallel_expected_lines})
            set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

            # C++ Parallel-HDF5 test with preload
            set(test_name test_cpp_hdf5_parallel_preload)
            df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${_dftracer_mpi_preload_prefix} ${CMAKE_BINARY_DIR}/bin/test_cpp_hdf5_parallel ${CMAKE_CURRENT_BINARY_DIR}/data)
            set_common_properties(${test_name})
            df_set_mpi_test_properties(${test_name})

            df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* ${_hdf5_parallel_expected_lines})
            set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

            # C++ Parallel-HDF5 test with app init
            set(test_name test_cpp_hdf5_parallel_app)
            df_add_test(${test_name} ${_dftracer_mpi_hdf5_test_launcher} ${_dftracer_mpi_hdf5_test_flags} ${MPIEXEC_NUMPROC_FLAG} 2 ${CMAKE_BINARY_DIR}/bin/test_cpp_hdf5_parallel ${CMAKE_CURRENT_BINARY_DIR}/data 1)
            set_common_properties(${test_name})
            df_set_mpi_test_properties(${test_name})

            df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* ${_hdf5_parallel_expected_lines})
            set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})
        else()
            message(STATUS "[DFTracer] HDF5 parallel tests disabled: HDF5_IS_PARALLEL=FALSE")
        endif()
    endif()
endif()

if(DFTRACER_ENABLE_PAPER_TESTS)
    add_subdirectory(paper)
endif()

add_subdirectory(dfanalyzer)

# ########################################################################
# API Coverage Tests
# ########################################################################

# C++ API Coverage Test
set(test_name test_cpp_api_coverage_full)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cpp_api_coverage ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})

# Expected trace lines for C++ API coverage:
# - Metadata: 3 lines (app_name, version, config)
# - test_function_tracing: 1 function entry/exit
# - test_region_tracing: 5 regions (STATIC, DYNAMIC, OUTER, INNER, nested)
# - test_io_operations: ~15 I/O calls (open, write, read, lseek, fsync, close, fopen, fwrite, fread, fseek, fflush, fclose, stat, chmod, unlink)
# Total: approximately 24 lines
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file_at_least.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 22)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# C API Coverage Test
set(test_name test_c_api_coverage_full)
df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_c_api_coverage ${CMAKE_CURRENT_BINARY_DIR}/data)
set_common_properties(${test_name})

# Expected trace lines for C API coverage:
# - Metadata: 2 lines (c_app, language)
# - test_c_function_tracing: 1 function
# - test_c_region_tracing: 2 regions
# - test_c_io_operations: ~8 I/O calls (open, write, read, lseek, close, fopen, fread, fclose, unlink)
# - test_c_timed_region: 1 region
# Total: 33 lines
# check_file.sh counts every line: keep out the FS records, which depend on
# where the tree is (they are checked by test_cpp_fs_metadata).
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE_FS_METADATA=0)
df_add_test(check_file_exists_${test_name} ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/check_file.sh ${CMAKE_CURRENT_BINARY_DIR}/${test_name}* 33)
set_tests_properties(check_file_exists_${test_name} PROPERTIES DEPENDS ${test_name})

# ########################################################################
# Package Find Test - Tests that external apps can find installed dftracer
# ########################################################################

# This test verifies the CMake package config works correctly
# Installed public headers must compile without any private dependency
# (cpp-logger, brahma, ...), since wheels and installs do not ship those.
set(test_name test_public_headers_self_contained)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    "-DHEADERS=${DFTRACER_CORE_PUBLIC_INCLUDE}"
    -DSOURCE_ROOT=${PROJECT_SOURCE_DIR}/include
    -DSTAGE_DIR=${CMAKE_CURRENT_BINARY_DIR}/public_headers
    -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
    -DC_COMPILER=${CMAKE_C_COMPILER}
    "-DC_HEADERS=dftracer/dftracer.h;dftracer/core/common/constants.h;dftracer/core/common/typedef.h"
    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_public_headers.cmake
)

set(test_name test_package_find_build_tree)
set(_dftracer_package_find_cmake_args
    -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
    -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER})

add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_SOURCE_DIR}/package_find
    -B ${CMAKE_CURRENT_BINARY_DIR}/package_find_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_common_linker_properties(${test_name})

# Build the external test app
set(test_name test_package_build_external_app)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE} --build ${CMAKE_CURRENT_BINARY_DIR}/package_find_build
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(${test_name} PROPERTIES DEPENDS test_package_find_build_tree)

# Run the external test app
set(test_name test_package_run_external_app)
add_test(NAME ${test_name}
    COMMAND ${CMAKE_CURRENT_BINARY_DIR}/package_find_build/external_test_app
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(${test_name} PROPERTIES DEPENDS test_package_build_external_app)
set(_package_run_ld_paths)
if(DEFINED YAML_CPP_LIBRARY_DIR AND NOT "${YAML_CPP_LIBRARY_DIR}" STREQUAL "")
    list(APPEND _package_run_ld_paths ${YAML_CPP_LIBRARY_DIR})
elseif(DEFINED yaml-cpp_DIR AND NOT "${yaml-cpp_DIR}" STREQUAL "")
    set(_yaml_cpp_library_dir ${yaml-cpp_DIR}/../../)
    get_filename_component(_yaml_cpp_library_dir "${_yaml_cpp_library_dir}" ABSOLUTE)
    list(APPEND _package_run_ld_paths ${_yaml_cpp_library_dir})
endif()
set_common_linker_properties(${test_name} ${_package_run_ld_paths})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_ENABLE=1)
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/${test_name})
set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT DFTRACER_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/data)

# ########################################################################
# Version Compatibility Tests
# Tests that find_package correctly handles version requirements
# ########################################################################

# Calculate version values for tests
math(EXPR DFTRACER_NEXT_MAJOR "${DFTRACER_VERSION_MAJOR} + 1")
math(EXPR DFTRACER_PREV_MAJOR "${DFTRACER_VERSION_MAJOR} - 1")
math(EXPR DFTRACER_NEXT_MINOR "${DFTRACER_VERSION_MINOR} + 1")
math(EXPR DFTRACER_WRONG_PATCH "${DFTRACER_VERSION_PATCH} + 99")

# Configure all version test CMakeLists.txt files with current version
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_exact/CMakeLists.txt
    ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_exact/CMakeLists.txt
    @ONLY
)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_compatible/CMakeLists.txt
    ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_compatible/CMakeLists.txt
    @ONLY
)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_minimum/CMakeLists.txt
    ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_minimum/CMakeLists.txt
    @ONLY
)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_wrong_exact/CMakeLists.txt
    ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_wrong_exact/CMakeLists.txt
    @ONLY
)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_incompatible_major/CMakeLists.txt
    ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_incompatible_major/CMakeLists.txt
    @ONLY
)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_higher_minor/CMakeLists.txt
    ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_higher_minor/CMakeLists.txt
    @ONLY
)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_old_major/CMakeLists.txt
    ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_old_major/CMakeLists.txt
    @ONLY
)

# Copy test_version.cpp files to configured directories
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_exact/test_version.cpp
    DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_exact/)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_compatible/test_version.cpp
    DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_compatible/)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_minimum/test_version.cpp
    DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_minimum/)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_wrong_exact/test_version.cpp
    DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_wrong_exact/)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_incompatible_major/test_version.cpp
    DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_incompatible_major/)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_higher_minor/test_version.cpp
    DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_higher_minor/)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/package_find/version_old_major/test_version.cpp
    DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_old_major/)

# Test 1: Exact version match (should succeed)
set(test_name test_package_version_exact_match)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_exact
    -B ${CMAKE_CURRENT_BINARY_DIR}/version_exact_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_common_linker_properties(${test_name})

# Test 2: Compatible version (same major, exact minor) (should succeed)
set(test_name test_package_version_compatible)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_compatible
    -B ${CMAKE_CURRENT_BINARY_DIR}/version_compatible_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_common_linker_properties(${test_name})

# Test 3: Minimum version requirement (should succeed)
set(test_name test_package_version_minimum)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_minimum
    -B ${CMAKE_CURRENT_BINARY_DIR}/version_minimum_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_common_linker_properties(${test_name})

# Test 4: Wrong exact version (should fail)
set(test_name test_package_version_wrong_exact_fail)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_wrong_exact
    -B ${CMAKE_CURRENT_BINARY_DIR}/version_wrong_exact_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(${test_name} PROPERTIES WILL_FAIL TRUE)

# Test 5: Incompatible major version (should fail)
set(test_name test_package_version_incompatible_major_fail)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_incompatible_major
    -B ${CMAKE_CURRENT_BINARY_DIR}/version_incompatible_major_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(${test_name} PROPERTIES WILL_FAIL TRUE)

# Test 6: Higher minor version than available (should fail)
set(test_name test_package_version_higher_minor_fail)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_higher_minor
    -B ${CMAKE_CURRENT_BINARY_DIR}/version_higher_minor_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(${test_name} PROPERTIES WILL_FAIL TRUE)

# Test 7: Different major version (older) (should fail due to SameMajorVersion)
set(test_name test_package_version_old_major_fail)
add_test(NAME ${test_name}
    COMMAND ${SYSTEM_CMAKE}
    --fresh
    -S ${CMAKE_CURRENT_BINARY_DIR}/package_find_configured/version_old_major
    -B ${CMAKE_CURRENT_BINARY_DIR}/version_old_major_build
    -Ddftracer_DIR=${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/cmake/dftracer
    -DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR}
    ${_dftracer_package_find_cmake_args}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(${test_name} PROPERTIES WILL_FAIL TRUE)

# ########################################################################
# END OF NEW TESTS
# ########################################################################

# ── CUDA (CUPTI) tracing ─────────────────────────────────────────────────────
# Only registered when the library was actually built with the CUPTI backend.
# The test program itself exits 77 (SKIP) when no NVIDIA device is present, so
# this stays green on CPU-only build machines while still exercising the full
# build+link path for the CUPTI code.
if(DFTRACER_CUDA_TRACING_ENABLE)
    add_executable(test_cuda cuda/test_cuda.cpp)
    target_include_directories(test_cuda PRIVATE ${CUPTI_INCLUDE_DIRS})
    target_link_libraries(test_cuda ${PROJECT_NAME}_core_dbg ${CUPTI_CUDART_LIBRARY})
    add_dependencies(test_cuda ${PROJECT_NAME}_core_dbg)

    set(test_name test_cuda_tracing)
    df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_cuda)
    set_common_properties(${test_name} ${CUPTI_LIBRARY_DIR} ${CUPTI_CUDART_LIBRARY_DIR})
    set_property(TEST ${test_name} PROPERTY SKIP_RETURN_CODE 77)

    # Verifies CUDA events are present, correctly typed, and -- the point of the
    # test -- that their CUPTI timestamps were rebased onto the DFTracer clock.
    df_add_test(check_cuda_trace_${test_name}
        ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/cuda/check_cuda_trace.py
        ${CMAKE_CURRENT_BINARY_DIR}/${test_name}*)
    set_tests_properties(check_cuda_trace_${test_name} PROPERTIES DEPENDS ${test_name})
    set_property(TEST check_cuda_trace_${test_name} PROPERTY SKIP_RETURN_CODE 77)
endif()

# ── HIP counter mode ─────────────────────────────────────────────────────────
# A HIP build runs 200 memsets with DFTRACER_GPU_COUNTERS set and checks one
# GPU_COUNTER event per launch, also with a minimum duration and aggregation
# that would drop or merge short events. Both tests skip (77) without an AMD
# GPU.
if(DFTRACER_HIP_TRACING_ENABLE)
    find_package(hip QUIET)
    if(hip_FOUND)
        add_executable(test_hip_counters hip/test_hip_counters.cpp)
        target_link_libraries(test_hip_counters ${PROJECT_NAME}_core_dbg hip::host)
        add_dependencies(test_hip_counters ${PROJECT_NAME}_core_dbg)

        set(test_name test_hip_counters_run)
        df_add_test(${test_name} ${CMAKE_BINARY_DIR}/bin/test_hip_counters)
        set_common_properties(${test_name})
        set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT
            DFTRACER_GPU_COUNTERS=SQ_WAVES DFTRACER_MIN_DURATION_NS=1000000000
            AMD_DIRECT_DISPATCH=1
            DFTRACER_ENABLE_AGGREGATION=1)
        set_property(TEST ${test_name} PROPERTY SKIP_RETURN_CODE 77)
        df_clean_traces(${test_name})

        df_add_test(check_${test_name}
            ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/hip/check_hip_counters.py
            200 SQ_WAVES "${CMAKE_CURRENT_BINARY_DIR}/${test_name}*.pfw*"
            "${CMAKE_CURRENT_BINARY_DIR}/.${test_name}.status")
        set_tests_properties(check_${test_name} PROPERTIES DEPENDS ${test_name})
        set_property(TEST check_${test_name} PROPERTY SKIP_RETURN_CODE 77)

        # With thread ids off, each GPU_COUNTER event keeps its launching
        # thread in args.tid.
        set(notid_name test_hip_counters_notid_run)
        df_add_test(${notid_name} ${CMAKE_BINARY_DIR}/bin/test_hip_counters)
        set_common_properties(${notid_name})
        set_property(TEST ${notid_name} APPEND PROPERTY ENVIRONMENT
            DFTRACER_GPU_COUNTERS=SQ_WAVES DFTRACER_DISABLE_TIDS=1
            DFTRACER_MIN_DURATION_NS=1000000000 AMD_DIRECT_DISPATCH=1)
        set_property(TEST ${notid_name} PROPERTY SKIP_RETURN_CODE 77)
        set_tests_properties(${notid_name} PROPERTIES RESOURCE_LOCK hip_gpu)
        df_clean_traces(${notid_name})
        df_add_test(check_${notid_name}
            ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/hip/check_hip_counters.py
            200 SQ_WAVES "${CMAKE_CURRENT_BINARY_DIR}/${notid_name}*.pfw*"
            "${CMAKE_CURRENT_BINARY_DIR}/.${notid_name}.status" --no-tids)
        set_tests_properties(check_${notid_name} PROPERTIES DEPENDS ${notid_name})
        set_property(TEST check_${notid_name} PROPERTY SKIP_RETURN_CODE 77)

        # The same launches with no counters: the KERNEL_DISPATCH events must
        # join with the GPU_COUNTER events on dispatch id, name and size.
        set(join_name test_hip_dispatch_run)
        df_add_test(${join_name} ${CMAKE_BINARY_DIR}/bin/test_hip_counters)
        set_common_properties(${join_name})
        set_property(TEST ${join_name} APPEND PROPERTY ENVIRONMENT
            DFTRACER_GPU_COUNTERS= DFTRACER_MIN_DURATION_NS=0
            DFTRACER_ENABLE_AGGREGATION=0 AMD_DIRECT_DISPATCH=1)
        set_property(TEST ${join_name} PROPERTY SKIP_RETURN_CODE 77)
        df_clean_traces(${join_name})
        # Page migration and KFD events come at times of their own and carry
        # addresses, so the service twin's trace cannot match this one.
        set_property(GLOBAL APPEND PROPERTY DFTRACER_PC_TWIN_NO_COMPARE ${join_name})
        # One HIP run at a time, so no other process adds to a counted launch.
        set_tests_properties(${test_name} ${join_name} PROPERTIES RESOURCE_LOCK hip_gpu)

        df_add_test(check_${join_name}
            ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/hip/check_hip_dispatch_join.py
            200 "${CMAKE_CURRENT_BINARY_DIR}/${join_name}*.pfw*"
            "${CMAKE_CURRENT_BINARY_DIR}/.${join_name}.status"
            "${CMAKE_CURRENT_BINARY_DIR}/${test_name}*.pfw*"
            "${CMAKE_CURRENT_BINARY_DIR}/.${test_name}.status")
        # Fixtures, not DEPENDS, so -R on the check alone still runs both.
        set_tests_properties(${test_name} PROPERTIES FIXTURES_SETUP run_${test_name})
        set_tests_properties(${join_name} PROPERTIES FIXTURES_SETUP run_${join_name})
        set_tests_properties(check_${join_name} PROPERTIES
            FIXTURES_REQUIRED "run_${test_name};run_${join_name}")
        set_property(TEST check_${join_name} PROPERTY SKIP_RETURN_CODE 77)
    endif()
endif()

# Add unit tests subdirectory
add_subdirectory(unit)

# ---- Per-call overhead, in-process vs producer/consumer mode: the same
# near-empty annotated function without dftracer, in-process (aggregation on
# and off) and through dftracer_service. A short run here so every build shows
# the numbers (summary.csv in the work directory); the full sweep is
# perf_c_overhead_pc_vs_local.
add_executable(c_overhead_base perf/c_overhead/c_overhead.c)
target_link_libraries(c_overhead_base pthread)
add_executable(c_overhead_dft perf/c_overhead/c_overhead.c)
target_compile_definitions(c_overhead_dft PRIVATE WITH_DFTRACER)
target_link_libraries(c_overhead_dft ${PROJECT_NAME}_core pthread)
if(TARGET ${PROJECT_NAME}_service)
    set(test_name test_c_overhead_pc_vs_local)
    add_test(NAME ${test_name}
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/perf/c_overhead/run_c_overhead.sh
                     ${CMAKE_BINARY_DIR} - ${CMAKE_CURRENT_BINARY_DIR}/c_overhead_quick)
    set_common_linker_properties(${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY ENVIRONMENT
        C_OVERHEAD_BASE=${CMAKE_BINARY_DIR}/bin/c_overhead_base
        C_OVERHEAD_DFT=${CMAKE_BINARY_DIR}/bin/c_overhead_dft
        "THREADS=1 2" OPS=20000 REPS=1 "META=0 1")
    set_tests_properties(${test_name} PROPERTIES LABELS overhead TIMEOUT 600)

    # The ring overflows on purpose: what does not fit spills to the
    # producers' own files, and no event may be lost.
    set(test_name pc_test_spill)
    add_test(NAME ${test_name}
             COMMAND ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/pc/run_pc_spill.sh
                     ${CMAKE_BINARY_DIR}/bin/dftracer_service
                     ${CMAKE_BINARY_DIR}/bin/c_overhead_dft
                     ${CMAKE_CURRENT_BINARY_DIR}/pc/spill)
    set_common_linker_properties(${test_name})
    set_tests_properties(${test_name} PROPERTIES LABELS pc TIMEOUT 300)

    # ts and dur agree with the wall clock, in both modes and both clocks.
    add_executable(pc_timing pc/timing.c)
    target_link_libraries(pc_timing ${PROJECT_NAME}_core pthread)
    set(test_name pc_test_timing)
    add_test(NAME ${test_name}
             COMMAND ${BASH_PROGRAM} ${CMAKE_CURRENT_SOURCE_DIR}/pc/run_pc_timing.sh
                     ${CMAKE_BINARY_DIR}/bin/dftracer_service
                     ${CMAKE_BINARY_DIR}/bin/pc_timing
                     ${CMAKE_CURRENT_BINARY_DIR}/pc/timing)
    set_common_linker_properties(${test_name})
    set_tests_properties(${test_name} PROPERTIES LABELS pc TIMEOUT 300)
endif()

if(DFTRACER_ENABLE_PERF_TESTS)
    add_subdirectory(perf)
endif()

# ---- Producer/consumer mode: every test above that writes a trace runs again
# as pc_<test>, which runs its command in-process and through a private
# dftracer_service (DFTRACER_ENABLE_PC_MODE=1) and checks that both traced the
# same events (pc/run_pc_twin.sh, pc/compare_traces.py). Registered last, so
# each test's environment is complete.
option(DFTRACER_TEST_PC_MODE "Run every trace test in producer/consumer mode too" ON)
if(DFTRACER_TEST_PC_MODE AND TARGET ${PROJECT_NAME}_service)
    find_program(DFTRACER_PC_CHECK_PYTHON NAMES python3 python)
    get_property(_pc_tests GLOBAL PROPERTY DFTRACER_TEST_NAMES)
    get_property(_no_compare GLOBAL PROPERTY DFTRACER_PC_TWIN_NO_COMPARE)
    foreach(_test IN LISTS _pc_tests)
        get_test_property(${_test} ENVIRONMENT _env)
        if(NOT _env MATCHES "DFTRACER_LOG_FILE=")
            continue()
        endif()
        get_property(_cmd GLOBAL PROPERTY DFTRACER_TEST_COMMAND_${_test})
        # Preload only the test's command, not the script that runs it.
        list(TRANSFORM _env REPLACE "^LD_PRELOAD=" "DFTRACER_TWIN_LD_PRELOAD=")
        # A data directory of its own: the tests share test/data, and a test
        # running alongside (ctest -j, the parallel valgrind runner) would
        # change the files under it between the twin's two runs.
        set(_data ${CMAKE_CURRENT_BINARY_DIR}/pc/data/${_test})
        file(MAKE_DIRECTORY ${_data})
        string(REPLACE "${CMAKE_CURRENT_BINARY_DIR}/data" "${_data}" _cmd "${_cmd}")
        string(REPLACE "${CMAKE_CURRENT_BINARY_DIR}/data" "${_data}" _env "${_env}")
        set(_twin pc_${_test})
        df_add_test(${_twin} ${BASH_PROGRAM}
            ${CMAKE_CURRENT_SOURCE_DIR}/pc/run_pc_twin.sh
            ${CMAKE_BINARY_DIR}/bin/dftracer_service
            ${CMAKE_CURRENT_BINARY_DIR}/pc/${_test} ${_cmd})
        set_tests_properties(${_twin} PROPERTIES ENVIRONMENT "${_env}")
        set_property(TEST ${_twin} APPEND PROPERTY ENVIRONMENT
            DFTRACER_TWIN_DATA_DIR=${_data})
        set_property(TEST ${_twin} APPEND PROPERTY ENVIRONMENT
            LLVM_PROFILE_FILE=${_twin}.profraw)
        if(_test IN_LIST _no_compare)
            set_property(TEST ${_twin} APPEND PROPERTY ENVIRONMENT
                DFTRACER_TWIN_SKIP_COMPARE=1)
        endif()
        # After the original, which may set up files the test reads.
        set_property(TEST ${_twin} APPEND PROPERTY DEPENDS ${_test})
        get_test_property(${_test} TIMEOUT _timeout)
        if(_timeout)
            math(EXPR _timeout "${_timeout} * 2 + 60")
            set_tests_properties(${_twin} PROPERTIES TIMEOUT ${_timeout})
        endif()
        get_test_property(${_test} RESOURCE_LOCK _lock)
        if(_lock)
            set_tests_properties(${_twin} PROPERTIES RESOURCE_LOCK "${_lock}")
        endif()
        get_test_property(${_test} LABELS _labels)
        if(_labels)
            set_tests_properties(${_twin} PROPERTIES LABELS "${_labels};pc")
        else()
            set_tests_properties(${_twin} PROPERTIES LABELS pc)
        endif()
    endforeach()
endif()

# libdftracer_core is loaded with dlopen by Python and the wheel: it must not
# need static TLS (see check_no_static_tls.sh).
# add_test(NAME ... COMMAND ...): the short form passes $<TARGET_FILE:...>
# through unexpanded, and the check then looked at no library at all.
add_test(NAME check_core_no_static_tls
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/check_no_static_tls.sh
    $<TARGET_FILE:${PROJECT_NAME}_core> $<TARGET_FILE:${PROJECT_NAME}_core_dbg>)
set_tests_properties(check_core_no_static_tls PROPERTIES
    ENVIRONMENT "LLVM_PROFILE_FILE=check_core_no_static_tls.profraw;DFTRACER_BIND_SIGNALS=0")

# The core is compiled once and linked with whichever optional modules a build
# has, so it must not depend on any of them (see check_core_isolation.sh).
df_add_test(check_core_isolation bash ${CMAKE_CURRENT_SOURCE_DIR}/check_core_isolation.sh
    ${CMAKE_SOURCE_DIR})

# libdftracer_core links again from the installed archives, with every module
# and with none (see check_compose.sh).
add_test(NAME check_compose
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/check_compose.sh
    ${CMAKE_BINARY_DIR} $<TARGET_FILE:${PROJECT_NAME}_core> ${CMAKE_CURRENT_BINARY_DIR}/compose)
# The build's compilers: CMake would try CC first, and on a Cray machine that
# wrapper links libraries of its own into the composed library.
set_tests_properties(check_compose PROPERTIES
    ENVIRONMENT "CC=${CMAKE_C_COMPILER};CXX=${CMAKE_CXX_COMPILER}")
# dftracer_service finds Variorum when it starts (see check_variorum_runtime.sh).
if(TARGET ${PROJECT_NAME}_service)
    add_library(dftracer_test_variorum_08 SHARED variorum/variorum_stub.c)
    target_compile_definitions(dftracer_test_variorum_08 PRIVATE VARIORUM_STUB_API_08)
    add_library(dftracer_test_variorum_07 SHARED variorum/variorum_stub.c)
    foreach(_stub EXIT CRASH HANG)
        string(TOLOWER ${_stub} _stub_name)
        add_library(dftracer_test_variorum_${_stub_name} SHARED variorum/variorum_stub.c)
        target_compile_definitions(dftracer_test_variorum_${_stub_name} PRIVATE VARIORUM_STUB_${_stub})
    endforeach()
    add_test(NAME check_variorum_runtime
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/check_variorum_runtime.sh
        $<TARGET_FILE:${PROJECT_NAME}_service> $<TARGET_FILE:dftracer_test_variorum_08>
        $<TARGET_FILE:dftracer_test_variorum_07> ${CMAKE_CURRENT_BINARY_DIR}/variorum_runtime
        $<TARGET_FILE:dftracer_test_variorum_exit> $<TARGET_FILE:dftracer_test_variorum_crash>
        $<TARGET_FILE:dftracer_test_variorum_hang> $<TARGET_FILE:${PROJECT_NAME}_core>)
endif()
# dftracer-compose changing an install: settings, staged install, locking,
# a failed or read-only relink (see py/test_compose_cli.py).
if(DFTRACER_PYTHON_EXE)
    add_test(NAME check_compose_cli
        COMMAND ${DFTRACER_PYTHON_EXE} ${CMAKE_CURRENT_SOURCE_DIR}/py/test_compose_cli.py
        --build ${CMAKE_BINARY_DIR})
endif()
# Relative RPATH entries resolve against the caller's working directory; see check_rpath.sh.
if(TARGET ${PROJECT_NAME}_service)
    df_add_test(check_service_rpath bash ${CMAKE_CURRENT_SOURCE_DIR}/check_rpath.sh ${CMAKE_BINARY_DIR}/bin/${PROJECT_NAME}_service)
endif()

# The MPI and HDF5 tests used to check only that a trace was written, so a
# build that bound neither (their module compiled with nothing to bind)
# passed. Each must record its library's calls. check_file_at_least.sh
# deletes the traces it checks, so its check runs after this one.
foreach(_dftracer_api_check
        "test_c_mpi_preload;MPI_Barrier;MPI_File_open"
        "test_c_mpi_app;MPI_Barrier;MPI_File_open"
        "test_cpp_mpi_preload;MPI_Barrier;MPI_File_open"
        "test_cpp_mpi_app;MPI_Barrier;MPI_File_open"
        "test_c_hdf5_preload;H5Fcreate;H5Dwrite"
        "test_c_hdf5_app;H5Fcreate;H5Dwrite"
        "test_cpp_hdf5_preload;H5Fcreate;H5Dwrite"
        "test_cpp_hdf5_app;H5Fcreate;H5Dwrite")
    list(POP_FRONT _dftracer_api_check _dftracer_api_test)
    if(TEST ${_dftracer_api_test})
        df_add_test(check_events_${_dftracer_api_test} ${BASH_PROGRAM}
            ${CMAKE_CURRENT_SOURCE_DIR}/check_events_present.sh
            ${CMAKE_CURRENT_BINARY_DIR}/${_dftracer_api_test}-* ${_dftracer_api_check})
        set_tests_properties(check_events_${_dftracer_api_test} PROPERTIES DEPENDS ${_dftracer_api_test})
        if(TEST check_file_exists_${_dftracer_api_test})
            set_property(TEST check_file_exists_${_dftracer_api_test} APPEND PROPERTY
                DEPENDS check_events_${_dftracer_api_test})
        endif()
    endif()
endforeach()

add_executable(test_service_delivery unit/test_service_delivery.cpp)
target_link_libraries(test_service_delivery ${PROJECT_NAME}_core_dbg rt)
foreach(case rollover spill entry oversized retry stop compact overflow startup reap large write finalize)
    df_add_test(unit_service_delivery_${case} ${CMAKE_BINARY_DIR}/bin/test_service_delivery ${case})
    set_common_properties(unit_service_delivery_${case})
endforeach()
