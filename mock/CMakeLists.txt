# AADC Valuation Worker - Mock Tests

include(GoogleTest)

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

# On Windows, copy the AADC DLL next to test executables
if(WIN32)
    file(GLOB AADC_DLLS "${AADC_ROOT}/lib/aadc-avx2-mt-vc142-x64-MD.dll")
endif()

# Helper: configure an AADC test target
function(aadc_test_target TARGET)
    target_include_directories(${TARGET} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../core
    )
    target_compile_options(${TARGET} PRIVATE ${AADC_AVX2_FLAG})
    if(WIN32 AND AADC_DLLS)
        foreach(DLL ${AADC_DLLS})
            add_custom_command(TARGET ${TARGET} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DLL}" "$<TARGET_FILE_DIR:${TARGET}>")
        endforeach()
    endif()
    gtest_discover_tests(${TARGET})
endfunction()

# AADC mock pricing tests (real AADC recording with analytical pricing)
add_executable(aadc-valuation-aadc-mock-test-suite
    test_aadc_mock_pricing.cpp
)
target_link_libraries(aadc-valuation-aadc-mock-test-suite PRIVATE
    aadc_valuation_mock
    aadc
    gtest_main
)
aadc_test_target(aadc-valuation-aadc-mock-test-suite)

# ResultStorage tests
add_executable(aadc-valuation-result-storage-test-suite
    test_result_storage.cpp
)
target_link_libraries(aadc-valuation-result-storage-test-suite PRIVATE
    aadc_valuation_mock
    aadc
    gtest_main
)
aadc_test_target(aadc-valuation-result-storage-test-suite)

# Hazelcast integration tests (requires running Hazelcast server)
if(BUILD_HAZELCAST)
    add_executable(aadc-valuation-hazelcast-test
        test_hazelcast_storage.cpp
    )
    target_link_libraries(aadc-valuation-hazelcast-test PRIVATE
        aadc_valuation_mock
        aadc
        hazelcast-cpp-client
        gtest_main
    )
    aadc_test_target(aadc-valuation-hazelcast-test)
endif()
