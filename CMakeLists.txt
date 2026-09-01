# AADC Valuation Worker
#
# Core pricing engine with mock backend for testing.
#
# Build:
#   ./get_dependencies.sh        # download AADC SDK
#   mkdir build && cd build
#   cmake ..
#   make
#
# Run tests:
#   LD_LIBRARY_PATH=../3rdparty/aadc/lib ./mock/aadc-valuation-aadc-mock-test-suite
#   LD_LIBRARY_PATH=../3rdparty/aadc/lib PYTHONPATH=python python3 -m pytest ../python/ -v

cmake_minimum_required(VERSION 3.16)
project(AADCValuationWorker VERSION 1.0.0 LANGUAGES CXX)

# C++17 required for std::optional, structured bindings, etc.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Compiler warnings
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# Option to build tests (on by default for standalone, off when used as subdirectory)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    option(BUILD_VALUATION_TESTS "Build test executables" ON)
    option(BUILD_VALUATION_PYTHON "Build Python bindings" ON)
else()
    option(BUILD_VALUATION_TESTS "Build test executables" OFF)
    option(BUILD_VALUATION_PYTHON "Build Python bindings" OFF)
endif()

# ─── AADC-NG ─────────────────────────────────────────────────────────────────
# NG port: this project used the AADC 1.x SDK (a downloaded binary drop, see
# get_dependencies.sh). It now builds against aadc-ng, a C++20 SOURCE tree.
#
# Two discovery paths, in priority order (approach taken from the
# port-to-aadc-ng branch, which handled the customer case this branch missed):
#
#   1. find_package(aadcNG CONFIG) -- picks up the aadcNG::aadc-ng IMPORTED
#      target from a release tarball. Customer recipe:
#          cmake .. -DCMAKE_PREFIX_PATH=/path/to/aadc-ng-release
#
#   2. Dev-tree probe via AADCNG_ROOT / AADCNG_LIB_DIR -- the in-place
#      developer workflow, aadc-ng built at <root>/build-shared-cxx20/.
#
# The guard below tests BOTH aadcNG_FOUND and the imported target, and that is
# load-bearing: a dev BUILD TREE does export an aadcNGConfig.cmake but does NOT
# export aadcNG::aadc-ng, so a naive aadcNG_FOUND check would skip the fallback
# and then fail to link. Measured, not assumed.

find_package(aadcNG CONFIG QUIET)

if(aadcNG_FOUND AND TARGET aadcNG::aadc-ng)
    message(STATUS "aadc-ng: via find_package (aadcNG_DIR=${aadcNG_DIR})")
    if(NOT TARGET aadc)
        # Target still named `aadc` so downstream target_link_libraries(... aadc)
        # keeps working unedited.
        add_library(aadc INTERFACE)
        target_link_libraries(aadc INTERFACE aadcNG::aadc-ng)
        target_compile_features(aadc INTERFACE cxx_std_20)
    endif()
else()
    # ── Dev-tree fallback ────────────────────────────────────────────────────
    if(NOT AADCNG_ROOT)
        if(DEFINED ENV{AADCNG_ROOT})
            set(AADCNG_ROOT "$ENV{AADCNG_ROOT}" CACHE PATH "aadc-ng source root")
        else()
            set(AADCNG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../aadc-ng" CACHE PATH "aadc-ng source root")
        endif()
    endif()

    if(NOT EXISTS "${AADCNG_ROOT}/include/aadcNG/aadcNG.h")
        message(FATAL_ERROR
            "aadc-ng not found.\n"
            "  Release:   cmake .. -DCMAKE_PREFIX_PATH=/path/to/aadc-ng-release\n"
            "  Dev tree:  cmake .. -DAADCNG_ROOT=/path/to/aadc-ng\n"
            "  Looked for: ${AADCNG_ROOT}/include/aadcNG/aadcNG.h")
    endif()

    if(NOT AADCNG_LIB_DIR)
        set(AADCNG_LIB_DIR "${AADCNG_ROOT}/build-shared-cxx20" CACHE PATH "aadc-ng build dir")
    endif()

    find_library(AADCNG_LIB NAMES aadc-ng
        PATHS ${AADCNG_LIB_DIR} ${AADCNG_ROOT}/build ${AADCNG_ROOT}/lib NO_DEFAULT_PATH)
    if(NOT AADCNG_LIB)
        message(FATAL_ERROR
            "libaadc-ng not found. Build aadc-ng first, or set -DAADCNG_LIB_DIR.\n"
            "  Searched: ${AADCNG_LIB_DIR}")
    endif()

    message(STATUS "aadc-ng: dev tree ${AADCNG_ROOT}")
    message(STATUS "aadc-ng lib: ${AADCNG_LIB}")

    if(NOT TARGET aadc)
        add_library(aadc INTERFACE)
        target_include_directories(aadc INTERFACE ${AADCNG_ROOT}/include)
        target_link_libraries(aadc INTERFACE ${AADCNG_LIB})
        target_compile_features(aadc INTERFACE cxx_std_20)
    endif()
endif()

# ─── Core library (header-only, depends on AADC) ────────────────────────────
add_library(aadc_valuation_core INTERFACE)
target_include_directories(aadc_valuation_core INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/core
)
target_link_libraries(aadc_valuation_core INTERFACE aadc)

# ─── Mock library (header-only, depends on core) ────────────────────────────
add_library(aadc_valuation_mock INTERFACE)
target_include_directories(aadc_valuation_mock INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/mock
    ${CMAKE_CURRENT_SOURCE_DIR}/core
)
target_link_libraries(aadc_valuation_mock INTERFACE aadc_valuation_core)

# ─── Optional Hazelcast backend ─────────────────────────────────────────────
option(BUILD_HAZELCAST "Build Hazelcast storage backend" OFF)
if(BUILD_HAZELCAST)
    if(Boost_INCLUDE_DIR)
        set(BOOST_ROOT "${Boost_INCLUDE_DIR}" CACHE PATH "Boost root" FORCE)
    endif()
    set(Boost_USE_STATIC_LIBS ON)
    if(WIN32)
        add_compile_definitions(_WIN32_WINNT=0x0A00)
    endif()
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON CACHE BOOL "" FORCE)
    set(BUILD_VALUATION_TESTS_SAVED ${BUILD_VALUATION_TESTS})
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(WITH_OPENSSL OFF CACHE BOOL "" FORCE)
    add_subdirectory(3rdparty/hazelcast-cpp-client)
    set(BUILD_TESTS ${BUILD_VALUATION_TESTS_SAVED} CACHE BOOL "" FORCE)
endif()

# ─── SDK feature detection: host-native scalar JIT selector (aadc-ng #659) ────
# hostScalarJitBackend() / CAADNG_Ctl_HostScalarJitBackend() arrived with #659.
# Older SDKs (including the issue-654 partial-replay branch build) do not have
# it. Without this detection the tree builds against 2.8.0 and FAILS against the
# 654 branch -- found by building on a second host against both.
#
# When absent we fall back to CAADNG_Backend_CScalarF64, which is always
# present, always correct, and merely slower to install than a JIT. Never fall
# back to a hardcoded JIT id: they are arch-paired and the wrong one installs
# zero segments silently (#659).
#
# THIS MUST SIT OUTSIDE if(BUILD_VALUATION_TESTS). It used to live inside it,
# while add_subdirectory(python) is outside -- so a python-only build
# (-DBUILD_VALUATION_TESTS=OFF) never got the define and silently fell back to
# the C backend. Measured: AADCNG_HAS_HOST_JIT_BACKEND appeared 0 times in
# compile_commands.json for a python-only configure against 3 with tests on.
# That is exactly the silent slow path the comment above warns about.
# UNSET THE CACHE FIRST. find_file writes a cached FILEPATH and skips the search
# when it is already set, so reconfiguring an existing build dir against a
# DIFFERENT SDK keeps the old header and the old answer. A stale TRUE against an
# SDK without the symbol is a hard compile error; a stale FALSE against one that
# has it silently selects the C backend.
get_target_property(_aadc_inc_hj aadc INTERFACE_INCLUDE_DIRECTORIES)
unset(_aadc_api_hdr CACHE)
set(AADCNG_HAS_HOST_JIT FALSE)
find_file(_aadc_api_hdr aadcNG/apiNG.h
          HINTS ${_aadc_inc_hj} ${CMAKE_PREFIX_PATH} ${AADCNG_ROOT}
          PATH_SUFFIXES include NO_DEFAULT_PATH)
if(_aadc_api_hdr)
    file(READ "${_aadc_api_hdr}" _aadc_api_src)
    if(_aadc_api_src MATCHES "CAADNG_Ctl_HostScalarJitBackend")
        set(AADCNG_HAS_HOST_JIT TRUE)
        target_compile_definitions(aadc INTERFACE AADCNG_HAS_HOST_JIT_BACKEND=1)
    endif()
endif()
message(STATUS "aadc-ng #659 host-native scalar JIT selector: ${AADCNG_HAS_HOST_JIT}")

# ─── Tests ───────────────────────────────────────────────────────────────────
if(BUILD_VALUATION_TESTS)
    if(NOT TARGET gtest)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        add_subdirectory(3rdparty/googletest)
    endif()

    add_subdirectory(mock)
endif()

# ─── Python bindings ────────────────────────────────────────────────────────
if(BUILD_VALUATION_PYTHON)
    if(NOT TARGET pybind11::module)
        add_subdirectory(3rdparty/pybind11)
    endif()
    add_subdirectory(python)
endif()

# ─── Install ────────────────────────────────────────────────────────────────
install(DIRECTORY core/ DESTINATION include/aadc_valuation/core FILES_MATCHING PATTERN "*.hpp")
install(DIRECTORY mock/ DESTINATION include/aadc_valuation/mock FILES_MATCHING PATTERN "*.hpp")

# ─── Summary ────────────────────────────────────────────────────────────────
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    message(STATUS "")
    message(STATUS "AADC Valuation Worker Configuration:")
    message(STATUS "  Version:      ${PROJECT_VERSION}")
    message(STATUS "  C++ Standard: ${CMAKE_CXX_STANDARD}")
    message(STATUS "  AADC Root:    ${AADC_ROOT}")
    message(STATUS "  Build Tests:  ${BUILD_VALUATION_TESTS}")
    message(STATUS "  Build Python: ${BUILD_VALUATION_PYTHON}")
    message(STATUS "  Hazelcast:    ${BUILD_HAZELCAST}")
    message(STATUS "")
endif()
