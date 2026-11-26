cmake_minimum_required(VERSION 3.20)

project(MatchingEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_library(matching_engine_protocol src/orderbook/binary_protocol.cpp)
target_include_directories(matching_engine_protocol PUBLIC src/orderbook)

add_executable(matching_engine_demo
        src/main.cpp
        src/tcp_gateway_main.cpp
)

add_executable(matching_engine_orderbook
        src/orderbook/command_parser.cpp
        src/orderbook/replay_log.h
        src/orderbook/order_book_publisher.h
        src/orderbook/order_book_subscriber.h
        src/orderbook/message_channel_simulator.h
)

add_executable(matching_engine_network
        src/network/tcp_gateway.cpp
        src/network/tcp_gateway.h
        src/tcp_gateway_main.cpp
        src/orderbook/command_parser.cpp
)

target_include_directories(matching_engine_network PRIVATE
        src
)

add_subdirectory(test)
