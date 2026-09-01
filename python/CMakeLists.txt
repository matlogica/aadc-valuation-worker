# Python bindings for AADC Valuation Worker (mock backend)

# AVX2 flag: platform-aware, and X86-ONLY.
# It was set unconditionally for every non-MSVC compiler, so on Apple Silicon
# NOTHING in this directory built -- clang rejects the flag outright:
#   error: unsupported option '-mavx2' for target 'arm64-apple-darwin'
# aadc-ng itself is architecture-aware (the scalar JIT resolves to
# BinArm64ScalarF64 there); only this flag was not.
if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|i.86)$")
    set(AADC_AVX2_FLAG -mavx2)
else()
    set(AADC_AVX2_FLAG "")
endif()

pybind11_add_module(aadc_valuation_worker pyaadc_mock.cpp)

target_link_libraries(aadc_valuation_worker PRIVATE
    aadc_valuation_mock
    aadc
)

target_compile_options(aadc_valuation_worker PRIVATE ${AADC_AVX2_FLAG})

if(BUILD_HAZELCAST)
    target_link_libraries(aadc_valuation_worker PRIVATE hazelcast-cpp-client)
    target_compile_definitions(aadc_valuation_worker PRIVATE BUILD_HAZELCAST=1)
endif()
