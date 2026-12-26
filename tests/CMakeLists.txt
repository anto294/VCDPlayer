# Unit tests for vcdcore (disc-image parsing + PBC engine), plus vcddrive
# when it's built. Self-contained: no test framework and no Qt/mpv.
# The CI runs them under AddressSanitizer/UBSan (see .github/workflows/test.yml).
add_executable(vcdcore_tests
    test_main.cpp
    test_disc.cpp
    test_parsers.cpp
    test_pbc.cpp
    test_place.cpp
    test_stream.cpp
)
find_package(Threads REQUIRED)
target_link_libraries(vcdcore_tests PRIVATE vcdcore Threads::Threads)
if(TARGET vcddrive)
    target_sources(vcdcore_tests PRIVATE test_drive.cpp)
    target_link_libraries(vcdcore_tests PRIVATE vcddrive)
endif()
# Designated initializers keep the synthetic PSD descriptors in test_pbc.cpp
# readable; the app and vcdcore themselves stay C++17.
target_compile_features(vcdcore_tests PRIVATE cxx_std_20)
add_test(NAME vcdcore_tests COMMAND vcdcore_tests)

# Leaks inside libcdio itself, under ASan (see lsan.supp).
if(TARGET vcddrive)
    set_tests_properties(vcdcore_tests PROPERTIES
        ENVIRONMENT "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp")
endif()
# Leaving fields out of a designated initializer is the point (they keep
# their defaults); GCC's -Wextra would flag every one of them.
target_compile_options(vcdcore_tests PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wno-missing-field-initializers>)
