cmake_minimum_required(VERSION 3.25)
project(orderbook
    VERSION 0.1.0
    DESCRIPTION "Low-latency limit order book and matching engine"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ORDERBOOK_BUILD_TESTS "Build unit & property tests" ON)
option(ORDERBOOK_BUILD_BENCHMARKS "Build microbenchmarks" OFF)
option(ORDERBOOK_BUILD_TOOLS "Build CLI driver and helper tools" OFF)
option(ORDERBOOK_WARNINGS_AS_ERRORS "Treat warnings as errors" ON)

add_library(orderbook_warnings INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(orderbook_warnings INTERFACE
        -Wall -Wextra -Wpedantic
        -Wshadow -Wconversion -Wsign-conversion
        -Wnon-virtual-dtor -Wold-style-cast
        -Wcast-align -Woverloaded-virtual
        -Wnull-dereference -Wdouble-promotion
        -Wformat=2)
    if(ORDERBOOK_WARNINGS_AS_ERRORS)
        target_compile_options(orderbook_warnings INTERFACE -Werror)
    endif()
endif()

add_subdirectory(src)

if(ORDERBOOK_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(ORDERBOOK_BUILD_BENCHMARKS)
    add_subdirectory(bench)
endif()

if(ORDERBOOK_BUILD_TOOLS)
    add_subdirectory(tools)
endif()
