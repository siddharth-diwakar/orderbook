add_library(orderbook STATIC
    version.cpp
    engine.cpp
    reference_engine.cpp
    io.cpp
    workload.cpp
)

target_include_directories(orderbook
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(orderbook PRIVATE orderbook_warnings)

add_library(orderbook::orderbook ALIAS orderbook)
