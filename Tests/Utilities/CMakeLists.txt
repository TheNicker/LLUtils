if(WIN32)
    add_compile_definitions(NOMINMAX)
endif()

add_executable(tests_utilities TestUtilities.cpp TestUnicode.cpp TestOperationContext.cpp TestEvent.cpp TestUtf8.cpp TestPlatformUtility.cpp ../Support/AllocFailure.cpp)
target_link_libraries(tests_utilities PRIVATE Catch2::Catch2WithMain LLUtils::LLUtils Threads::Threads)
add_dependencies(tests_utilities tests_logging_process)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LLUTILS_ENABLE_DEBUG_SYMBOLS AND LLUTILS_ENABLE_LINUX_SOURCE_INFO)
    target_compile_options(tests_utilities PRIVATE -g)
endif()
target_compile_definitions(tests_utilities PRIVATE LLUTILS_TEST_PROCESS="$<TARGET_FILE:tests_logging_process>")
option(LLUTILS_TESTS_UNICODE "Build LLUtils utility tests with Unicode native strings" OFF)
if(WIN32)
    if(LLUTILS_TESTS_UNICODE)
        target_compile_definitions(tests_utilities PRIVATE UNICODE _UNICODE)
    endif()
endif()
set_target_properties(tests_utilities PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
add_test(NAME llutils.utilities COMMAND tests_utilities --reporter compact)
set_tests_properties(llutils.utilities PROPERTIES LABELS "LLUtils;Utilities")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LLUTILS_ENABLE_DEBUG_SYMBOLS AND LLUTILS_ENABLE_LINUX_SOURCE_INFO AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64|aarch64|arm64|ARM64)$")
    foreach(benchmarkTarget IN ITEMS utilities_stack_usage_benchmark utilities_stack_usage_baseline)
        add_executable(${benchmarkTarget} EXCLUDE_FROM_ALL BenchmarkStackUsage.cpp)
        target_link_libraries(${benchmarkTarget} PRIVATE LLUtils::LLUtils Threads::Threads)
        # Coverage instrumentation distorts stack-watermark measurements and writes stale gcda data.
        target_compile_options(${benchmarkTarget} PRIVATE -g -fno-profile-arcs -fno-test-coverage)
        set_target_properties(${benchmarkTarget} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
    endforeach()
    target_compile_definitions(utilities_stack_usage_baseline PRIVATE LLUTILS_STACK_USAGE_BENCHMARK_BASELINE=1)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(tests_utilities PRIVATE
        -Wl,--wrap=popen -Wl,--wrap=dladdr -Wl,--wrap=fdopen -Wl,--wrap=pthread_attr_init
        -Wl,--wrap=pthread_attr_setstacksize -Wl,--wrap=pthread_create -Wl,--wrap=pthread_join
        -Wl,--wrap=gettimeofday -Wl,--wrap=localtime_r)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_FLAGS MATCHES "--coverage")
        target_compile_definitions(tests_utilities PRIVATE LLUTILS_TEST_GCOV=1)
    endif()
endif()

# Compile-gate: every public header must compile in the test suite.
add_executable(tests_all_headers TestAllHeaders.cpp)
target_link_libraries(tests_all_headers PRIVATE Catch2::Catch2WithMain LLUtils::LLUtils)
set_target_properties(tests_all_headers PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
add_test(NAME llutils.all_headers COMMAND tests_all_headers --reporter compact)
set_tests_properties(llutils.all_headers PROPERTIES LABELS "LLUtils;Utilities")
