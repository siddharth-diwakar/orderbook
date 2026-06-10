include(FetchContent)

# --- GoogleTest --------------------------------------------------------------
set(googletest_TAG v1.15.2)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        ${googletest_TAG}
    GIT_SHALLOW    TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# --- rapidcheck (property-based testing, PRD §8.2) ---------------------------
set(RC_ENABLE_GTEST ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    rapidcheck
    GIT_REPOSITORY https://github.com/emil-e/rapidcheck.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(rapidcheck)

# rapidcheck's templates trigger our strict warnings (sign-conversion etc.)
# when instantiated by user code. They're not bugs in our project — mark
# rapidcheck's interface include dirs as SYSTEM so the compiler suppresses
# warnings originating in those headers only. Our own test code keeps the
# full warning set.
foreach(_rc_target rapidcheck rapidcheck_gtest)
    if(TARGET ${_rc_target})
        get_target_property(_rc_inc ${_rc_target} INTERFACE_INCLUDE_DIRECTORIES)
        if(_rc_inc)
            set_target_properties(${_rc_target} PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "")
            target_include_directories(${_rc_target} SYSTEM INTERFACE ${_rc_inc})
        endif()
    endif()
endforeach()

add_executable(orderbook_tests
    smoke_test.cpp
    sequence_test.cpp
    order_test.cpp
    validation_test.cpp
    engine_behavior_tests.cpp
    snapshot_test.cpp
    io_test.cpp
    workload_test.cpp
    replay_test.cpp
    pool_test.cpp
    pool_integration_test.cpp
    flat_id_map_test.cpp
    latency_histogram_test.cpp
    itch_parser_test.cpp
    alloc_counter.cpp
    property_tests.cpp
    differential_test.cpp
)

target_include_directories(orderbook_tests
    PRIVATE
        ${CMAKE_SOURCE_DIR}/src  # access to internal/* headers
)

target_link_libraries(orderbook_tests
    PRIVATE
        orderbook::orderbook
        orderbook_warnings
        GTest::gtest_main
        rapidcheck
        rapidcheck_gtest
)

include(GoogleTest)
gtest_discover_tests(orderbook_tests)
