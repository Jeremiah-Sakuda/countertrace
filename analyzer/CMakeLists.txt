cmake_minimum_required(VERSION 3.20)
project(ctnet VERSION 0.1.0 DESCRIPTION "Netlist analyzer over Yosys JSON" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CTNET_BUILD_TESTS "Build the GoogleTest suite" ON)
option(CTNET_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(CTNET_TIDY "Run clang-tidy on the analyzer sources while compiling" OFF)
option(CTNET_WERROR "Treat compiler warnings as errors" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Sanitizer flags apply to everything, GoogleTest included, so that all
# translation units agree on the instrumented runtime.
if(CTNET_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

add_library(ctnet STATIC src/json.cpp src/netlist.cpp src/analysis.cpp)
target_include_directories(ctnet PUBLIC include)

add_executable(ct-netlist src/main.cpp)
target_link_libraries(ct-netlist PRIVATE ctnet)

foreach(target ctnet ct-netlist)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 $<$<BOOL:${CTNET_WERROR}>:/WX>)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion
                                                 $<$<BOOL:${CTNET_WERROR}>:-Werror>)
    endif()
endforeach()

if(CTNET_TIDY)
    find_program(CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
    set_target_properties(ctnet ct-netlist PROPERTIES
        CXX_CLANG_TIDY "${CLANG_TIDY_EXE};--warnings-as-errors=*")
endif()

if(CTNET_BUILD_TESTS)
    enable_testing()
    include(FetchContent)
    # GoogleTest v1.17.0, pinned by commit.
    FetchContent_Declare(googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG 52eb8108c5bdec04579160ae17225d66034bd723)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    add_executable(ctnet_tests
        tests/test_json.cpp
        tests/test_netlist.cpp
        tests/test_analysis.cpp
        tests/test_designs.cpp)
    target_link_libraries(ctnet_tests PRIVATE ctnet GTest::gtest_main)
    target_compile_definitions(ctnet_tests PRIVATE
        CTNET_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

    include(GoogleTest)
    # PRE_TEST: list the tests when ctest runs, not as a build step.
    gtest_discover_tests(ctnet_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 60)

    # The command-line contract: exit 1 on a finding, 0 on a clean design.
    add_test(NAME cli_clean_design
        COMMAND ct-netlist report ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/sync_fifo.json)
    add_test(NAME cli_flags_loop
        COMMAND ct-netlist loops ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/bad_loop.json)
    add_test(NAME cli_flags_deep_path
        COMMAND ct-netlist depth ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/bad_deep_path.json --max-depth 16)
    set_tests_properties(cli_flags_loop cli_flags_deep_path PROPERTIES WILL_FAIL TRUE)
endif()
