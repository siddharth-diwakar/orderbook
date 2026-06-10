add_executable(orderbook_cli orderbook_cli.cpp)
set_target_properties(orderbook_cli PROPERTIES OUTPUT_NAME orderbook)
target_link_libraries(orderbook_cli
    PRIVATE
        orderbook::orderbook
        orderbook_warnings
)

add_executable(orderbook_gen orderbook_gen.cpp)
set_target_properties(orderbook_gen PROPERTIES OUTPUT_NAME orderbook-gen)
target_link_libraries(orderbook_gen
    PRIVATE
        orderbook::orderbook
        orderbook_warnings
)

add_executable(orderbook_bench orderbook_bench.cpp)
set_target_properties(orderbook_bench PROPERTIES OUTPUT_NAME orderbook-bench)
target_include_directories(orderbook_bench
    PRIVATE
        ${CMAKE_SOURCE_DIR}/src  # latency_histogram lives under internal/
)
target_link_libraries(orderbook_bench
    PRIVATE
        orderbook::orderbook
        orderbook_warnings
)

add_executable(itch_to_orderbook itch_to_orderbook.cpp)
set_target_properties(itch_to_orderbook PROPERTIES OUTPUT_NAME itch-to-orderbook)
target_include_directories(itch_to_orderbook
    PRIVATE
        ${CMAKE_SOURCE_DIR}/src  # itch_parser lives under internal/
)
target_link_libraries(itch_to_orderbook
    PRIVATE
        orderbook::orderbook
        orderbook_warnings
)
