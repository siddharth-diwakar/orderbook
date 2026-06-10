include(FetchContent)

# --- Google Benchmark -------------------------------------------------------
set(benchmark_TAG v1.8.3)
set(BENCHMARK_ENABLE_TESTING     OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL     OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    benchmark
    GIT_REPOSITORY https://github.com/google/benchmark.git
    GIT_TAG        ${benchmark_TAG}
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(benchmark)

# Google Benchmark's own headers trigger our project-wide strict warnings.
# Wrap its INTERFACE_INCLUDE_DIRECTORIES as SYSTEM so we keep the strict
# warnings on our own code without false positives from the dependency.
foreach(_b_target benchmark benchmark_main)
    if(TARGET ${_b_target})
        get_target_property(_b_inc ${_b_target} INTERFACE_INCLUDE_DIRECTORIES)
        if(_b_inc)
            set_target_properties(${_b_target} PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "")
            target_include_directories(${_b_target} SYSTEM INTERFACE ${_b_inc})
        endif()
    endif()
endforeach()

add_executable(orderbook_microbench microbenches.cpp)
target_include_directories(orderbook_microbench
    PRIVATE
        ${CMAKE_SOURCE_DIR}/src  # access to internal/ headers
)
target_link_libraries(orderbook_microbench
    PRIVATE
        orderbook::orderbook
        orderbook_warnings
        benchmark::benchmark_main
)
