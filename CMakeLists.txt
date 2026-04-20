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
set(CMAKE_CXX_STANDARD 17)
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

# ─── AADC SDK ────────────────────────────────────────────────────────────────
# Discovery order:
#   1. 3rdparty/aadc/ (populated by get_dependencies.sh)
#   2. AADC_ROOT environment variable / cache variable
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/aadc/include")
    set(AADC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/aadc" CACHE PATH "AADC SDK root")
elseif(NOT AADC_ROOT)
    set(AADC_ROOT "$ENV{AADC_ROOT}" CACHE PATH "AADC SDK root")
endif()

if(NOT EXISTS "${AADC_ROOT}/include")
    message(FATAL_ERROR
        "AADC SDK not found. Run ./get_dependencies.sh or set AADC_ROOT.\n"
        "  Checked: ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/aadc/include\n"
        "  AADC_ROOT: ${AADC_ROOT}")
endif()

if(NOT TARGET aadc)
    add_library(aadc INTERFACE)
    target_include_directories(aadc INTERFACE ${AADC_ROOT}/include)
    if(WIN32)
        find_library(AADC_LIB NAMES
            aadc-avx2-mt-vc143-x64-MD
            aadc-avx2-mt-vc142-x64-MD
            aadc-avx2-mt-vc143-x64-MT
            aadc-avx2-mt-vc142-x64-MT
            PATHS ${AADC_ROOT}/lib NO_DEFAULT_PATH)
    else()
        find_library(AADC_LIB NAMES aadc-avx2 PATHS ${AADC_ROOT}/lib NO_DEFAULT_PATH)
    endif()
    if(NOT AADC_LIB)
        message(FATAL_ERROR "AADC library not found in ${AADC_ROOT}/lib")
    endif()
    target_link_libraries(aadc INTERFACE ${AADC_LIB})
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
