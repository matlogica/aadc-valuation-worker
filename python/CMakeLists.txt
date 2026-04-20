# Python bindings for AADC Valuation Worker (mock backend)

# AVX2 flag: platform-aware
if(MSVC)
    set(AADC_AVX2_FLAG /arch:AVX2)
else()
    set(AADC_AVX2_FLAG -mavx2)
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
