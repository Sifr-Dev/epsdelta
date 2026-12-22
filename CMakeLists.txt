cmake_minimum_required(VERSION 3.20)
project(epsdelta CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------------------------------------------------------------------------
# Pinned external dependencies (FetchContent)
#
# PGM-index: the upstream repository is gvinciguerra/PGM-index (the
#   vigna/PGM-index URL does not exist; verified via `git ls-remote`).
#   It has no release tags, so the full HEAD commit SHA is pinned:
#     c6fcf3d34e55eb0061b01e2f49dfcbdb711f1407
# TLX: pinned to tag v0.6.1, peeled commit
#     b6af589954fafd334f2f373b057a8886e1c6abc8
#
# Fetch strategy: first try a manual `git clone` + checkout of the pinned
# SHA (through the host retry helper when present) into the FetchContent
# source directory. If that succeeds, FetchContent_Populate uses the local
# checkout without touching the network again. If the clone fails (offline
# machine, ...), the corresponding wrapper compiles to a stub
# (EPSDELTA_HAVE_PGM / EPSDELTA_HAVE_TLX = 0) and the rest of the project
# still builds; the benchmark/correctness harness reports the index as
# unavailable instead of failing. Passing -DEPSDELTA_WITH_PGM=OFF /
# -DEPSDELTA_WITH_TLX=OFF forces the stub path without any network access.
# ---------------------------------------------------------------------------
include(FetchContent)

option(EPSDELTA_WITH_PGM "Fetch and build the upstream PGM-index" ON)
option(EPSDELTA_WITH_TLX "Fetch and build TLX" ON)

set(EPSDELTA_PGM_REPO "https://github.com/gvinciguerra/PGM-index.git")
set(EPSDELTA_PGM_TAG "c6fcf3d34e55eb0061b01e2f49dfcbdb711f1407") # HEAD, no tags upstream
set(EPSDELTA_TLX_REPO "https://github.com/tlx/tlx.git")
set(EPSDELTA_TLX_TAG "b6af589954fafd334f2f373b057a8886e1c6abc8") # v0.6.1 (peeled)

if(DEFINED ENV{EPSDELTA_RETRY_HELPER})
    set(EPSDELTA_RETRY_HELPER "$ENV{EPSDELTA_RETRY_HELPER}"
        CACHE FILEPATH "Transient-failure retry helper used for dependency clones" FORCE)
elseif(EXISTS "/home/sifr/.config/opencode/bin/retry")
    set(EPSDELTA_RETRY_HELPER "/home/sifr/.config/opencode/bin/retry"
        CACHE FILEPATH "Transient-failure retry helper used for dependency clones")
else()
    set(EPSDELTA_RETRY_HELPER ""
        CACHE FILEPATH "Transient-failure retry helper used for dependency clones")
endif()

# epsdelta_try_seed_fetch(<name> <repo> <tag> <out_ok>)
# Populates ${CMAKE_BINARY_DIR}/_deps/<name>-src at the pinned tag, or sets
# <out_ok> to OFF and warns. <name> must match the FetchContent name used.
function(epsdelta_try_seed_fetch name repo tag out_ok)
    set(${out_ok} OFF PARENT_SCOPE)
    set(_src "${CMAKE_BINARY_DIR}/_deps/${name}-src")
    if(NOT EXISTS "${_src}/.git")
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_deps")
        if(EXISTS "${EPSDELTA_RETRY_HELPER}")
            execute_process(
                COMMAND "${EPSDELTA_RETRY_HELPER}" --max-attempts 12
                        git clone --quiet "${repo}" "${_src}"
                RESULT_VARIABLE _res)
        else()
            execute_process(
                COMMAND git clone --quiet "${repo}" "${_src}"
                RESULT_VARIABLE _res)
        endif()
        if(NOT _res EQUAL 0)
            message(WARNING "epsdelta: failed to clone ${repo}; "
                            "${name} will be unavailable (stub). "
                            "Re-run configure to retry.")
            return()
        endif()
    endif()
    execute_process(
        COMMAND git -C "${_src}" checkout --quiet "${tag}"
        RESULT_VARIABLE _res)
    if(NOT _res EQUAL 0)
        message(WARNING "epsdelta: failed to checkout ${tag} for ${name}; stub fallback.")
        return()
    endif()
    execute_process(
        COMMAND git -C "${_src}" rev-parse HEAD
        OUTPUT_VARIABLE _head
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _head STREQUAL "${tag}")
        message(WARNING "epsdelta: ${name} HEAD ${_head} != pinned ${tag}; stub fallback.")
        return()
    endif()
    set(${out_ok} ON PARENT_SCOPE)
endfunction()

set(EPSDELTA_HAVE_PGM OFF)
set(EPSDELTA_HAVE_TLX OFF)

if(EPSDELTA_WITH_PGM)
    epsdelta_try_seed_fetch(pgm_index "${EPSDELTA_PGM_REPO}" "${EPSDELTA_PGM_TAG}" _pgm_ok)
    if(_pgm_ok)
        set(FETCHCONTENT_SOURCE_DIR_PGM_INDEX "${CMAKE_BINARY_DIR}/_deps/pgm_index-src")
        FetchContent_Declare(pgm_index
            GIT_REPOSITORY "${EPSDELTA_PGM_REPO}"
            GIT_TAG "${EPSDELTA_PGM_TAG}")
        FetchContent_GetProperties(pgm_index)
        if(NOT pgm_index_POPULATED)
            if(POLICY CMP0169)
                cmake_policy(SET CMP0169 OLD) # we use Populate + add_subdirectory below
            endif()
            FetchContent_Populate(pgm_index)
        endif()
        set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(BUILD_PGM_TUNER OFF CACHE BOOL "" FORCE)
        set(BUILD_PGM_BENCHMARK OFF CACHE BOOL "" FORCE)
        add_subdirectory("${pgm_index_SOURCE_DIR}" "${pgm_index_BINARY_DIR}" EXCLUDE_FROM_ALL)
        set(EPSDELTA_HAVE_PGM ON)
    endif()
endif()

if(EPSDELTA_WITH_TLX)
    epsdelta_try_seed_fetch(tlx "${EPSDELTA_TLX_REPO}" "${EPSDELTA_TLX_TAG}" _tlx_ok)
    if(_tlx_ok)
        set(FETCHCONTENT_SOURCE_DIR_TLX "${CMAKE_BINARY_DIR}/_deps/tlx-src")
        FetchContent_Declare(tlx
            GIT_REPOSITORY "${EPSDELTA_TLX_REPO}"
            GIT_TAG "${EPSDELTA_TLX_TAG}")
        FetchContent_GetProperties(tlx)
        if(NOT tlx_POPULATED)
            if(POLICY CMP0169)
                cmake_policy(SET CMP0169 OLD)
            endif()
            FetchContent_Populate(tlx)
        endif()
        set(TLX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(TLX_TRY_COMPILE_HEADERS OFF CACHE BOOL "" FORCE)
        # TLX v0.6.1 declares cmake_minimum_required(VERSION 2.8.12), which
        # CMake >= 4 rejects without this compatibility floor.
        set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
        add_subdirectory("${tlx_SOURCE_DIR}" "${tlx_BINARY_DIR}" EXCLUDE_FROM_ALL)
        set(EPSDELTA_HAVE_TLX ON)
    endif()
endif()

message(STATUS "epsdelta: EPSDELTA_HAVE_PGM=${EPSDELTA_HAVE_PGM} EPSDELTA_HAVE_TLX=${EPSDELTA_HAVE_TLX}")

# ---------------------------------------------------------------------------
# Core library + executables
# ---------------------------------------------------------------------------
add_library(epsdelta_core STATIC
    src/index_factory.cpp
    src/dataset.cpp)
add_library(epsdelta::core ALIAS epsdelta_core)
target_include_directories(epsdelta_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(epsdelta_core PUBLIC cxx_std_20)
target_compile_definitions(epsdelta_core PUBLIC
    EPSDELTA_HAVE_PGM=$<BOOL:${EPSDELTA_HAVE_PGM}>
    EPSDELTA_HAVE_TLX=$<BOOL:${EPSDELTA_HAVE_TLX}>)

if(EPSDELTA_HAVE_PGM AND TARGET pgmindexlib)
    target_link_libraries(epsdelta_core PUBLIC pgmindexlib)
endif()
if(EPSDELTA_HAVE_TLX AND TARGET tlx)
    target_link_libraries(epsdelta_core PUBLIC tlx)
endif()

add_executable(epsdelta_benchmark src/benchmark.cpp)
target_link_libraries(epsdelta_benchmark PRIVATE epsdelta_core)

add_executable(epsdelta_correctness tests/correctness_test.cpp)
target_link_libraries(epsdelta_correctness PRIVATE epsdelta_core)

add_executable(epsdelta_tail_verify src/tail_verify.cpp)
target_link_libraries(epsdelta_tail_verify PRIVATE epsdelta_core)

# Frontier (MLP) harness and its self-test. New targets only: the benchmark,
# correctness and tail-verify targets above are unchanged.
add_executable(epsdelta_frontier src/frontier_benchmark.cpp)
target_link_libraries(epsdelta_frontier PRIVATE epsdelta_core)

add_executable(epsdelta_frontier_selftest tests/frontier_selftest.cpp)
target_link_libraries(epsdelta_frontier_selftest PRIVATE epsdelta_core)

# Track B (execution-layer co-design: SIMD last mile, group prefetch,
# cache-line-aware epsilon). New targets only, same rule: nothing above moves.
#
# The B1 last mile is AVX2 code. -mavx2 is applied to these two targets alone
# so the rest of the project keeps building for the generic x86-64 baseline;
# the kernel headers guard every intrinsic behind __AVX2__ and fall back to a
# scalar scan, so a build without the flag still produces the same answers
# (just slower). The host probe of this machine reported AVX2 and no AVX-512.
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("-mavx2" EPSDELTA_HAS_MAVX2)
add_executable(epsdelta_frontier_kernels src/frontier_kernels.cpp)
target_link_libraries(epsdelta_frontier_kernels PRIVATE epsdelta_core)
add_executable(epsdelta_frontier_kernel_selftest tests/frontier_kernel_selftest.cpp)
target_link_libraries(epsdelta_frontier_kernel_selftest PRIVATE epsdelta_core)
if(EPSDELTA_HAS_MAVX2)
    message(STATUS "epsdelta: Track B kernels built with -mavx2")
    target_compile_options(epsdelta_frontier_kernels PRIVATE -mavx2)
    target_compile_options(epsdelta_frontier_kernel_selftest PRIVATE -mavx2)
else()
    message(STATUS "epsdelta: -mavx2 unavailable, Track B kernels use the scalar fallback")
endif()

# Our targets only: strict warnings, optimised Release (no -march=native, so
# results stay portable/reproducible across the machines that matter here).
foreach(_tgt epsdelta_core epsdelta_benchmark epsdelta_correctness epsdelta_tail_verify)
    target_compile_options(${_tgt} PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra>
        $<$<CONFIG:Release>:$<$<CXX_COMPILER_ID:GNU,Clang>:-O3 -DNDEBUG>>)
endforeach()

foreach(_tgt epsdelta_frontier epsdelta_frontier_selftest epsdelta_frontier_kernels
        epsdelta_frontier_kernel_selftest)
    target_compile_options(${_tgt} PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra>
        $<$<CONFIG:Release>:$<$<CXX_COMPILER_ID:GNU,Clang>:-O3 -DNDEBUG>>)
endforeach()

enable_testing()
add_test(NAME correctness COMMAND epsdelta_correctness)
set_tests_properties(correctness PROPERTIES TIMEOUT 1200)
add_test(NAME frontier_selftest COMMAND epsdelta_frontier_selftest)
set_tests_properties(frontier_selftest PROPERTIES TIMEOUT 600)
add_test(NAME frontier_kernel_selftest COMMAND epsdelta_frontier_kernel_selftest)
set_tests_properties(frontier_kernel_selftest PROPERTIES TIMEOUT 900)
