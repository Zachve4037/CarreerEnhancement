cmake_minimum_required(VERSION 3.20)

project(MatchingEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

# Reusable order-book and command-parsing implementation.
add_library(matching_engine_orderbook STATIC
    src/orderbook/command_parser.cpp
    src/orderbook/command_parser.h
    src/orderbook/order.h
    src/orderbook/order_book.h
    src/orderbook/request_processor.h
    src/orderbook/replay_log.h
    src/orderbook/order_book_publisher.h
    src/orderbook/order_book_subscriber.h
    src/orderbook/message_channel_simulator.h
)

target_include_directories(matching_engine_orderbook
    PUBLIC src
)

# Binary protocol implementation.
add_library(matching_engine_protocol STATIC
    src/orderbook/binary_protocol.cpp
    src/orderbook/binary_protocol.h
)

target_include_directories(matching_engine_protocol
    PUBLIC src/orderbook
)

# Original command-line parser demonstration.
add_executable(matching_engine_demo
    src/main.cpp
)

target_link_libraries(matching_engine_demo
    PRIVATE matching_engine_orderbook
)

# TCP gateway server. Its main() is separate from the demo's main().
add_executable(matching_engine_network
    src/tcp_gateway_main.cpp
    src/network/tcp_gateway.cpp
    src/network/tcp_gateway.h
    src/network/token_bucket.h
    src/network/bounded_queue.h
)

target_link_libraries(matching_engine_network
    PRIVATE matching_engine_orderbook
)

add_subdirectory(test)